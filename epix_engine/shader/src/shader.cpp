#include <slang-com-ptr.h>
#include <slang.h>
#include <spdlog/spdlog.h>

#include "slang_directives.hpp"

#include <algorithm>
#include <array>
#include <asio/awaitable.hpp>
#include <cstdint>
#include <cctype>
#include <epix/shader.hpp>
#include <exception>
#include <expected>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

using namespace epix::shader;

namespace {

struct ProcessorCustomShaderRegistry {
    mutable std::mutex mutex;
    std::unordered_map<ShaderImport, Shader> shaders_by_import;
    std::unordered_map<epix::assets::AssetId<Shader>, std::vector<ShaderImport>> provided_imports_by_id;
    std::unordered_map<epix::assets::AssetId<Shader>, std::vector<ShaderImport>> required_imports_by_id;
    std::unordered_map<ShaderImport, std::unordered_set<epix::assets::AssetId<Shader>>> dependents_by_import;

    std::unordered_set<epix::assets::AssetId<Shader>> remove_id_unlocked(epix::assets::AssetId<Shader> id) {
        std::unordered_set<epix::assets::AssetId<Shader>> affected;

        if (auto pit = provided_imports_by_id.find(id); pit != provided_imports_by_id.end()) {
            for (const auto& import_ref : pit->second) {
                if (auto dit = dependents_by_import.find(import_ref); dit != dependents_by_import.end()) {
                    affected.insert(dit->second.begin(), dit->second.end());
                }
                shaders_by_import.erase(import_ref);
            }
            provided_imports_by_id.erase(pit);
        }

        if (auto rit = required_imports_by_id.find(id); rit != required_imports_by_id.end()) {
            for (const auto& import_ref : rit->second) {
                auto dit = dependents_by_import.find(import_ref);
                if (dit == dependents_by_import.end()) continue;
                dit->second.erase(id);
                if (dit->second.empty()) dependents_by_import.erase(dit);
            }
            required_imports_by_id.erase(rit);
        }

        affected.erase(id);
        return affected;
    }

    std::unordered_set<epix::assets::AssetId<Shader>> remove_id(epix::assets::AssetId<Shader> id) {
        std::scoped_lock lock(mutex);
        return remove_id_unlocked(id);
    }

    std::unordered_set<epix::assets::AssetId<Shader>> upsert(epix::assets::AssetId<Shader> id, const Shader& shader) {
        std::scoped_lock lock(mutex);
        auto affected = remove_id_unlocked(id);

        std::vector<ShaderImport> provided_imports;
        if (shader.import_path.is_custom()) {
            provided_imports.push_back(shader.import_path);
            shaders_by_import.insert_or_assign(shader.import_path, shader);
            if (auto dit = dependents_by_import.find(shader.import_path); dit != dependents_by_import.end()) {
                affected.insert(dit->second.begin(), dit->second.end());
            }
        }
        provided_imports_by_id.insert_or_assign(id, std::move(provided_imports));

        std::vector<ShaderImport> required_imports;
        required_imports.reserve(shader.imports.size());
        for (const auto& import_ref : shader.imports) {
            if (!import_ref.is_custom()) continue;
            required_imports.push_back(import_ref);
            dependents_by_import[import_ref].insert(id);
        }
        required_imports_by_id.insert_or_assign(id, std::move(required_imports));

        affected.erase(id);
        return affected;
    }

    std::optional<Shader> find_custom(const ShaderImport& import_ref) const {
        std::scoped_lock lock(mutex);
        auto it = shaders_by_import.find(import_ref);
        if (it == shaders_by_import.end()) return std::nullopt;
        return it->second;
    }
};

constexpr std::array<std::uint8_t, 8> k_processed_shader_magic = {'E', 'P', 'S', 'H', 'P', 'R', '0', '1'};
constexpr std::uint32_t k_processed_shader_version             = 2;

enum class ProcessedSourceKind : std::uint8_t {
    Wgsl    = 1,
    SpirV   = 2,
    Slang   = 3,
    SlangIr = 4,
};

enum class ProcessedImportKind : std::uint8_t {
    AssetPath = 1,
    Custom    = 2,
};

struct ProcessedDecodedShader {
    Source source;
    ShaderImport import_path;
    std::vector<ShaderImport> imports;
};

bool validate_utf8_bytes(const std::vector<uint8_t>& bytes, std::size_t& invalid_offset) {
    for (std::size_t i = 0; i < bytes.size();) {
        unsigned char c = static_cast<unsigned char>(bytes[i]);
        int seq         = 0;
        if (c <= 0x7F) {
            seq = 1;
        } else if ((c & 0xE0) == 0xC0) {
            seq = 2;
        } else if ((c & 0xF0) == 0xE0) {
            seq = 3;
        } else if ((c & 0xF8) == 0xF0) {
            seq = 4;
        } else {
            invalid_offset = i;
            return false;
        }
        for (int j = 1; j < seq; ++j) {
            if (i + j >= bytes.size() || (static_cast<unsigned char>(bytes[i + j]) & 0xC0) != 0x80) {
                invalid_offset = i;
                return false;
            }
        }
        i += seq;
    }
    return true;
}

std::expected<std::optional<epix::assets::AssetPath>, std::errc> resolve_owner_path(
    const std::optional<epix::assets::UntypedAssetId>& owner, const epix::assets::AssetServer& asset_server) {
    if (!owner.has_value()) return std::optional<epix::assets::AssetPath>{};
    auto resolved = asset_server.get_path(*owner);
    if (!resolved.has_value() || resolved->path.empty()) return std::unexpected(std::errc::invalid_argument);
    return resolved;
}

zpp::bits::errc write_parameters(epix::assets::MetaArchiveOut& archive, const ShaderSpecializations::Parameters& params) {
    std::vector<std::pair<std::string_view, const ShaderSpecialization*>> sorted;
    sorted.reserve(params.size());
    for (const auto& [name, value] : params) sorted.emplace_back(name, &value);
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.first < b.first; });

    const auto count = static_cast<std::uint32_t>(sorted.size());
    if (auto err = archive(count); zpp::bits::failure(err)) return err;
    for (const auto& [name, value] : sorted) {
        if (auto err = archive(std::string(name), *value); zpp::bits::failure(err)) return err;
    }
    return {};
}

zpp::bits::errc read_parameters(epix::assets::MetaArchiveIn& archive, ShaderSpecializations::Parameters& out_params) {
    std::uint32_t count = 0;
    if (auto err = archive(count); zpp::bits::failure(err)) return err;
    for (std::uint32_t i = 0; i < count; ++i) {
        std::string name;
        ShaderSpecialization value;
        if (auto err = archive(name, value); zpp::bits::failure(err)) return err;
        if (!out_params.try_emplace(std::move(name), std::move(value)).second) return std::errc::invalid_argument;
    }
    return {};
}

std::string normalize_path_string(std::string path);

zpp::bits::errc write_owner_path(epix::assets::MetaArchiveOut& archive,
                                 const std::optional<epix::assets::AssetPath>& owner) {
    const bool has_owner = owner.has_value();
    if (auto err = archive(has_owner); zpp::bits::failure(err)) return err;
    if (!has_owner) return {};
    std::optional<std::string> source;
    if (!owner->source.is_default()) source = std::string(*owner->source.as_str());
    return archive(source, normalize_path_string(owner->path.generic_string()), owner->label);
}

zpp::bits::errc read_owner_shader_id(epix::assets::MetaArchiveIn& archive,
                                     const epix::assets::AssetServer& asset_server,
                                     std::optional<epix::assets::UntypedAssetId>& out_owner) {
    bool has_owner = false;
    if (auto err = archive(has_owner); zpp::bits::failure(err)) return err;
    if (!has_owner) {
        out_owner = std::nullopt;
        return {};
    }
    std::optional<std::string> source;
    std::string path_str;
    std::optional<std::string> label;
    if (auto err = archive(source, path_str, label); zpp::bits::failure(err)) return err;
    if (path_str.empty()) return std::errc::invalid_argument;
    epix::assets::AssetSourceId source_id;
    if (source.has_value()) source_id = epix::assets::AssetSourceId(std::move(*source));
    epix::assets::AssetPath asset_path(std::move(source_id), std::filesystem::path(std::move(path_str)),
                                       std::move(label));
    if (asset_path.path.empty()) return std::errc::invalid_argument;
    try {
        auto handle = asset_server.get_or_create_path_handle<Shader>(asset_path, std::nullopt);
        out_owner   = epix::assets::UntypedAssetId(handle.id());
        return {};
    } catch (...) {
        return std::errc::invalid_argument;
    }
}

std::string normalize_path_string(std::string path) {
    std::ranges::replace(path, '\\', '/');
    return path;
}

std::string normalize_asset_path_string(const epix::assets::AssetPath& path) {
    std::string normalized;
    if (!path.source.is_default()) {
        normalized += *path.source.as_str();
        normalized += "://";
    }

    auto path_string = normalize_path_string(path.path.generic_string());
    if (path.path.has_root_directory()) {
        normalized += '/';
        normalized += path.path.relative_path().generic_string();
    } else {
        normalized += path_string;
    }

    if (path.label) {
        normalized += '#';
        normalized += *path.label;
    }
    return normalized;
}

std::filesystem::path normalize_custom_shader_path(std::string_view name) {
    if (name.size() >= 2 && name.front() == '"') {
        auto end_q = name.find('"', 1);
        name       = end_q == std::string_view::npos ? name.substr(1) : name.substr(1, end_q - 1);
    }

    if (auto scheme = name.find("://"); scheme != std::string_view::npos) {
        name = name.substr(scheme + 3);
    }

    std::string compact;
    compact.reserve(name.size());
    for (const char character : name)
        if (!std::isspace(static_cast<unsigned char>(character))) compact.push_back(character);
    name = compact;

    std::string normalized;
    normalized.reserve(name.size());
    for (std::size_t i = 0; i < name.size(); ++i) {
        const char current = name[i];
        if (current == ':' && i + 1 < name.size() && name[i + 1] == ':') {
            if (normalized.empty() || normalized.back() != '/') normalized.push_back('/');
            ++i;
            continue;
        }
        if (current == '.' || current == '/' || current == '\\') {
            if (normalized.empty() || normalized.back() != '/') normalized.push_back('/');
            continue;
        }
        normalized.push_back(current);
    }

    auto path = std::filesystem::path(normalized).lexically_normal();
    if (path.extension() == ".slang") {
        path.replace_extension();
    }
    return path;
}

epix::assets::AssetPath resolve_dependency_path(const epix::assets::AssetPath& parent_path,
                                                const ShaderImport& import_path) {
    auto resolved = import_path.as_asset_path();
    if (!resolved.source.is_default()) {
        return resolved;
    }
    if (resolved.path.has_root_directory()) {
        return epix::assets::AssetPath(parent_path.source, resolved.path.relative_path(), resolved.label);
    }
    return parent_path.resolve(resolved);
}

epix::assets::AssetPath resolve_asset_path_literal(const epix::assets::AssetPath& parent_path,
                                                   epix::assets::AssetPath import_path) {
    if (!import_path.source.is_default()) {
        return import_path;
    }
    if (import_path.path.has_root_directory()) {
        return epix::assets::AssetPath(parent_path.source, import_path.path.relative_path(), import_path.label);
    }
    return parent_path.resolve(import_path);
}

void ensure_slang_extension(std::string& path) {
    std::string_view path_part = path;
    if (auto scheme = path.find("://"); scheme != std::string::npos) {
        path_part = std::string_view(path).substr(scheme + 3);
    }
    if (std::filesystem::path(path_part).extension().empty()) {
        path += ".slang";
    }
}

epix::assets::AssetPath parse_slang_asset_path_literal(std::string_view name,
                                                       const epix::assets::AssetPath& importer_path) {
    auto end_q   = name.find('"', 1);
    auto literal = end_q == std::string_view::npos ? name.substr(1) : name.substr(1, end_q - 1);
    auto path    = normalize_path_string(std::string(literal));
    ensure_slang_extension(path);
    return resolve_asset_path_literal(importer_path, epix::assets::AssetPath(std::move(path)));
}

void write_u8(std::vector<std::uint8_t>& out, std::uint8_t v) { out.push_back(v); }

void write_u32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>((v >> 0) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
}

void write_string(std::vector<std::uint8_t>& out, std::string_view s) {
    write_u32(out, static_cast<std::uint32_t>(s.size()));
    out.insert(out.end(), s.begin(), s.end());
}

void write_import(std::vector<std::uint8_t>& out, const ShaderImport& imp) {
    if (imp.is_asset_path()) {
        write_u8(out, static_cast<std::uint8_t>(ProcessedImportKind::AssetPath));
        write_string(out, normalize_asset_path_string(imp.as_asset_path()));
    } else {
        write_u8(out, static_cast<std::uint8_t>(ProcessedImportKind::Custom));
        write_string(out, imp.as_custom());
    }
}

std::vector<std::uint8_t> serialize_processed_shader(const Shader& shader) {
    std::vector<std::uint8_t> out;
    out.reserve(64 + shader.imports.size() * 24);

    out.insert(out.end(), k_processed_shader_magic.begin(), k_processed_shader_magic.end());
    write_u32(out, k_processed_shader_version);

    if (shader.source.is_wgsl()) {
        write_u8(out, static_cast<std::uint8_t>(ProcessedSourceKind::Wgsl));
        write_string(out, shader.source.as_str());
    } else if (shader.source.is_slang()) {
        write_u8(out, static_cast<std::uint8_t>(ProcessedSourceKind::Slang));
        write_string(out, shader.source.as_str());
    } else if (shader.source.is_slang_ir()) {
        const auto& slang_ir = std::get<Source::SlangIr>(shader.source.data);
        write_u8(out, static_cast<std::uint8_t>(ProcessedSourceKind::SlangIr));
        write_u32(out, static_cast<std::uint32_t>(slang_ir.bytes.size()));
        out.insert(out.end(), slang_ir.bytes.begin(), slang_ir.bytes.end());
        write_u32(out, static_cast<std::uint32_t>(slang_ir.baked_defines.size()));
        for (const auto& [name, val] : slang_ir.baked_defines) {
            write_string(out, name);
            write_string(out, val);
        }
    } else {
        write_u8(out, static_cast<std::uint8_t>(ProcessedSourceKind::SpirV));
        const auto& bytes = std::get<Source::SpirV>(shader.source.data).bytes;
        write_u32(out, static_cast<std::uint32_t>(bytes.size()));
        out.insert(out.end(), bytes.begin(), bytes.end());
    }

    write_import(out, shader.import_path);
    write_u32(out, static_cast<std::uint32_t>(shader.imports.size()));
    for (const auto& imp : shader.imports) {
        write_import(out, imp);
    }
    return out;
}

bool has_processed_magic(const std::vector<uint8_t>& bytes) {
    if (bytes.size() < k_processed_shader_magic.size()) return false;
    return std::equal(k_processed_shader_magic.begin(), k_processed_shader_magic.end(), bytes.data());
}

bool read_u8(const std::vector<uint8_t>& bytes, std::size_t& pos, std::uint8_t& out) {
    if (pos + 1 > bytes.size()) return false;
    out = static_cast<std::uint8_t>(bytes[pos]);
    ++pos;
    return true;
}

bool read_u32(const std::vector<uint8_t>& bytes, std::size_t& pos, std::uint32_t& out) {
    if (pos + 4 > bytes.size()) return false;
    const auto b0 = static_cast<std::uint8_t>(bytes[pos + 0]);
    const auto b1 = static_cast<std::uint8_t>(bytes[pos + 1]);
    const auto b2 = static_cast<std::uint8_t>(bytes[pos + 2]);
    const auto b3 = static_cast<std::uint8_t>(bytes[pos + 3]);
    out           = static_cast<std::uint32_t>(b0) | (static_cast<std::uint32_t>(b1) << 8) |
                    (static_cast<std::uint32_t>(b2) << 16) | (static_cast<std::uint32_t>(b3) << 24);
    pos += 4;
    return true;
}

bool read_string(const std::vector<uint8_t>& bytes, std::size_t& pos, std::string& out) {
    std::uint32_t len = 0;
    if (!read_u32(bytes, pos, len)) return false;
    if (pos + len > bytes.size()) return false;
    out.assign(bytes.data() + pos, bytes.data() + pos + len);
    pos += len;
    return true;
}

bool read_import(const std::vector<uint8_t>& bytes, std::size_t& pos, ShaderImport& out) {
    std::uint8_t kind_raw = 0;
    if (!read_u8(bytes, pos, kind_raw)) return false;

    std::string payload;
    if (!read_string(bytes, pos, payload)) return false;

    auto kind = static_cast<ProcessedImportKind>(kind_raw);
    if (kind == ProcessedImportKind::AssetPath) {
        out = ShaderImport::asset_path(epix::assets::AssetPath(std::move(payload)));
        return true;
    }
    if (kind == ProcessedImportKind::Custom) {
        out = ShaderImport::custom(std::filesystem::path(std::move(payload)));
        return true;
    }
    return false;
}

std::optional<ProcessedDecodedShader> deserialize_processed_shader(const std::vector<uint8_t>& bytes) {
    if (!has_processed_magic(bytes)) return std::nullopt;
    std::size_t pos = k_processed_shader_magic.size();

    std::uint32_t version = 0;
    if (!read_u32(bytes, pos, version) || version != k_processed_shader_version) return std::nullopt;

    std::uint8_t source_kind_raw = 0;
    if (!read_u8(bytes, pos, source_kind_raw)) return std::nullopt;
    auto source_kind = static_cast<ProcessedSourceKind>(source_kind_raw);

    Source source;
    if (source_kind == ProcessedSourceKind::Wgsl || source_kind == ProcessedSourceKind::Slang) {
        std::string text;
        if (!read_string(bytes, pos, text)) return std::nullopt;
        if (source_kind == ProcessedSourceKind::Wgsl) {
            source = Source::wgsl(std::move(text));
        } else {
            source = Source::slang(std::move(text));
        }
    } else if (source_kind == ProcessedSourceKind::SlangIr) {
        std::uint32_t len = 0;
        if (!read_u32(bytes, pos, len) || pos + len > bytes.size()) return std::nullopt;
        std::vector<std::uint8_t> ir_bytes;
        ir_bytes.reserve(len);
        for (std::uint32_t i = 0; i < len; ++i) ir_bytes.push_back(static_cast<std::uint8_t>(bytes[pos + i]));
        pos += len;

        std::uint32_t baked_count = 0;
        if (!read_u32(bytes, pos, baked_count)) return std::nullopt;
        std::vector<std::pair<std::string, std::string>> baked_defines;
        baked_defines.reserve(baked_count);
        for (std::uint32_t i = 0; i < baked_count; ++i) {
            std::string key;
            std::string val;
            if (!read_string(bytes, pos, key) || !read_string(bytes, pos, val)) return std::nullopt;
            baked_defines.emplace_back(std::move(key), std::move(val));
        }

        source = Source::slang_ir(std::move(ir_bytes), std::move(baked_defines));
    } else if (source_kind == ProcessedSourceKind::SpirV) {
        std::uint32_t len = 0;
        if (!read_u32(bytes, pos, len) || pos + len > bytes.size()) return std::nullopt;
        std::vector<std::uint8_t> spirv;
        spirv.reserve(len);
        for (std::uint32_t i = 0; i < len; ++i) {
            spirv.push_back(static_cast<std::uint8_t>(bytes[pos + i]));
        }
        pos += len;
        source = Source::spirv(std::move(spirv));
    } else {
        return std::nullopt;
    }

    ShaderImport import_path;
    if (!read_import(bytes, pos, import_path)) return std::nullopt;

    std::uint32_t import_count = 0;
    if (!read_u32(bytes, pos, import_count)) return std::nullopt;
    std::vector<ShaderImport> imports;
    imports.reserve(import_count);
    for (std::uint32_t i = 0; i < import_count; ++i) {
        ShaderImport imp;
        if (!read_import(bytes, pos, imp)) return std::nullopt;
        imports.push_back(std::move(imp));
    }

    if (pos != bytes.size()) return std::nullopt;
    return ProcessedDecodedShader{std::move(source), std::move(import_path), std::move(imports)};
}

// ── Minimal Slang VFS used by the processor's IR compilation helper ─────────
// This replicates just enough of `SlangVFS` from shader_cache.cpp to allow the
// processor to compile a module without depending on the cache internals.
class ProcessorSlangVFS : public ISlangFileSystemExt {
    struct Entry {
        std::string source;
        std::string identity;
    };
    std::unordered_map<std::string, Entry> files_;

    const Entry* find_entry(const char* path) const {
        if (auto it = files_.find(path); it != files_.end()) return &it->second;
        std::string_view sv(path);
        if (sv.ends_with(".slang")) {
            if (auto it = files_.find(std::string(sv.substr(0, sv.size() - 6))); it != files_.end()) return &it->second;
        }
        return nullptr;
    }

   public:
    void add(std::string key, std::string source, std::string identity) {
        files_.try_emplace(std::move(key), Entry{std::move(source), std::move(identity)});
    }
    bool contains(const std::string& key) const { return files_.contains(key); }

    SLANG_NO_THROW SlangResult SLANG_MCALL queryInterface(SlangUUID const& uuid, void** outObject) override {
        if (uuid == ISlangUnknown::getTypeGuid() || uuid == ISlangCastable::getTypeGuid() ||
            uuid == ISlangFileSystem::getTypeGuid() || uuid == ISlangFileSystemExt::getTypeGuid()) {
            *outObject = static_cast<ISlangFileSystemExt*>(this);
            return SLANG_OK;
        }
        *outObject = nullptr;
        return SLANG_E_NO_INTERFACE;
    }
    SLANG_NO_THROW uint32_t SLANG_MCALL addRef() override { return 1; }
    SLANG_NO_THROW uint32_t SLANG_MCALL release() override { return 1; }
    SLANG_NO_THROW void* SLANG_MCALL castAs(const SlangUUID& guid) override {
        if (guid == ISlangUnknown::getTypeGuid() || guid == ISlangCastable::getTypeGuid())
            return static_cast<ISlangCastable*>(this);
        if (guid == ISlangFileSystem::getTypeGuid()) return static_cast<ISlangFileSystem*>(this);
        if (guid == ISlangFileSystemExt::getTypeGuid()) return static_cast<ISlangFileSystemExt*>(this);
        return nullptr;
    }
    SLANG_NO_THROW SlangResult SLANG_MCALL loadFile(const char* path, ISlangBlob** outBlob) override {
        auto* e = find_entry(path);
        if (!e) {
            *outBlob = nullptr;
            return SLANG_E_NOT_FOUND;
        }
        *outBlob = slang_createBlob(e->source.data(), e->source.size());
        return SLANG_OK;
    }
    SLANG_NO_THROW SlangResult SLANG_MCALL getFileUniqueIdentity(const char* path, ISlangBlob** outId) override {
        auto* e = find_entry(path);
        if (!e) {
            *outId = nullptr;
            return SLANG_E_NOT_FOUND;
        }
        std::string id = e->identity;
        id.push_back('\0');
        Slang::ComPtr<ISlangBlob> blob;
        blob.attach(slang_createBlob(id.data(), id.size()));
        *outId = blob.detach();
        return SLANG_OK;
    }
    SLANG_NO_THROW SlangResult SLANG_MCALL calcCombinedPath(SlangPathType,
                                                            const char*,
                                                            const char* path,
                                                            ISlangBlob** out) override {
        std::string p(path);
        p.push_back('\0');
        Slang::ComPtr<ISlangBlob> blob;
        blob.attach(slang_createBlob(p.data(), p.size()));
        *out = blob.detach();
        return SLANG_OK;
    }
    SLANG_NO_THROW SlangResult SLANG_MCALL getPathType(const char* path, SlangPathType* t) override {
        if (find_entry(path)) {
            *t = SLANG_PATH_TYPE_FILE;
            return SLANG_OK;
        }
        return SLANG_E_NOT_FOUND;
    }
    SLANG_NO_THROW SlangResult SLANG_MCALL getPath(PathKind, const char* path, ISlangBlob** out) override {
        std::string p(path);
        p.push_back('\0');
        Slang::ComPtr<ISlangBlob> blob;
        blob.attach(slang_createBlob(p.data(), p.size()));
        *out = blob.detach();
        return SLANG_OK;
    }
    SLANG_NO_THROW void SLANG_MCALL clearCache() override {}
    SLANG_NO_THROW SlangResult SLANG_MCALL enumeratePathContents(const char*,
                                                                 FileSystemContentsCallBack,
                                                                 void*) override {
        return SLANG_E_NOT_IMPLEMENTED;
    }
    SLANG_NO_THROW OSPathKind SLANG_MCALL getOSPathKind() override { return OSPathKind::None; }
};

// Rewrite import/module path tokens to canonical form so the VFS keys match.
// This is a simplified version of preprocess_slang_compile_source from shader_cache.cpp.
static std::string processor_preprocess_slang_source(std::string_view source,
                                                     const epix::assets::AssetPath& importer_path) {
    auto rewrite_path = [&](std::string_view name, bool force_custom) -> std::string {
        if (force_custom || name.empty() || name.front() != '"') {
            // Custom name: normalize to canonical asset path string
            auto custom_path = normalize_custom_shader_path(name);
            auto ap = epix::assets::AssetPath(epix::assets::AssetSourceId(std::string("shader_custom")), custom_path);
            return '"' + normalize_asset_path_string(ap) + '"';
        }
        auto end_q                 = name.find('"', 1);
        auto literal               = end_q == std::string_view::npos ? name.substr(1) : name.substr(1, end_q - 1);
        auto path_text             = normalize_path_string(std::string(literal));
        std::string_view path_part = path_text;
        if (auto scheme = path_text.find("://"); scheme != std::string::npos)
            path_part = std::string_view(path_text).substr(scheme + 3);
        if (std::filesystem::path(path_part).extension().empty()) path_text += ".slang";
        auto resolved = epix::assets::AssetPath(path_text);
        if (!resolved.source.is_default()) return '"' + normalize_asset_path_string(resolved) + '"';
        if (resolved.path.has_root_directory())
            resolved = epix::assets::AssetPath(importer_path.source, resolved.path.relative_path(), resolved.label);
        else
            resolved = importer_path.resolve(resolved);
        return '"' + normalize_asset_path_string(resolved) + '"';
    };

    return internal::rewrite_slang_directives(source, [&](const auto& directive) {
        return rewrite_path(directive.name, directive.keyword == "module");
    });
}

// Recursively populate the VFS with all transitive source deps of `current_path`.
// Reads directly from the asset source (not processed) so this works during processing.
static STDEXEC::task<void> populate_processor_vfs(ProcessorSlangVFS& vfs,
                                                  const epix::assets::AssetPath& current_path,
                                                  std::string_view source_text,
                                                  const epix::assets::AssetProcessor& processor,
                                                  const std::shared_ptr<ProcessorCustomShaderRegistry>& registry,
                                                  std::unordered_set<std::string>& visited) {
    auto identity = normalize_asset_path_string(current_path);
    if (!visited.insert(identity).second) co_return;

    auto preprocessed = processor_preprocess_slang_source(source_text, current_path);
    vfs.add(identity, preprocessed, identity);

    // Derive import_key (canonical custom name) if the module declares one.
    auto [import_info, imports] = Shader::preprocess_slang(source_text, current_path);
    if (import_info.is_custom()) {
        auto& k_shader_custom_source = "shader_custom";
        auto custom_ap  = epix::assets::AssetPath(epix::assets::AssetSourceId(std::string(k_shader_custom_source)),
                                                  import_info.as_custom_path());
        auto import_key = normalize_asset_path_string(custom_ap);
        if (import_key != identity) vfs.add(import_key, preprocessed, identity);
    }

    // Recurse into imports.
    for (const auto& imp : imports) {
        if (imp.is_asset_path()) {
            auto dep_path     = resolve_dependency_path(current_path, imp);
            auto dep_identity = normalize_asset_path_string(dep_path);
            if (visited.contains(dep_identity)) continue;

            auto source_ref = processor.get_source(dep_path.source);
            if (!source_ref.has_value()) continue;

            auto reader_result = co_await source_ref->get().reader().read(dep_path.path);
            if (!reader_result.has_value()) continue;

            std::vector<uint8_t> dep_bytes;
            auto dep_read = co_await (*reader_result)->read_to_end(dep_bytes);
            if (!dep_read) continue;

            if (dep_bytes.empty()) continue;
            std::string dep_source(dep_bytes.begin(), dep_bytes.end());
            co_await populate_processor_vfs(vfs, dep_path, dep_source, processor, registry, visited);
            continue;
        }

        // recurse_cached_custom inline
        if (registry) {
            auto dep_shader = registry->find_custom(imp);
            if (dep_shader.has_value() && dep_shader->source.is_slang()) {
                co_await populate_processor_vfs(vfs, dep_shader->path, dep_shader->source.as_str(), processor, registry,
                                                visited);
            }
        }
    }
}

static std::optional<std::vector<std::pair<std::string, std::string>>> canonical_sorted_defines(
    const ShaderSpecializations::Parameters& defs) {
    std::vector<std::pair<std::string, std::string>> result;
    result.reserve(defs.size());
    for (const auto& [name, spec] : defs) {
        if (spec.kind() != ShaderSpecialization::Kind::Define) return std::nullopt;
        result.emplace_back(name, std::string(spec.text()));
    }
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    return result;
}

// Try to compile a Slang module to a serialized IR blob.
// Returns the blob bytes on success, nullopt on any failure.
static STDEXEC::task<std::optional<std::vector<std::uint8_t>>> try_compile_slang_to_ir(
    const std::string& source_text,
    const epix::assets::AssetPath& path,
    const epix::assets::AssetProcessor& processor,
    const std::shared_ptr<ProcessorCustomShaderRegistry>& registry,
    const std::vector<std::pair<std::string, std::string>>& baked_defines) {
    Slang::ComPtr<slang::IGlobalSession> global_session;
    if (SLANG_FAILED(slang::createGlobalSession(global_session.writeRef()))) co_return std::nullopt;

    ProcessorSlangVFS vfs;
    std::unordered_set<std::string> visited;
    co_await populate_processor_vfs(vfs, path, source_text, processor, registry, visited);

    std::vector<slang::PreprocessorMacroDesc> macros;
    macros.reserve(baked_defines.size());
    for (const auto& [name, value] : baked_defines) {
        macros.push_back({name.c_str(), value.c_str()});
    }

    const char* search_paths[]            = {""};
    slang::SessionDesc session_desc       = {};
    session_desc.searchPaths              = search_paths;
    session_desc.searchPathCount          = 1;
    session_desc.preprocessorMacros       = macros.empty() ? nullptr : macros.data();
    session_desc.preprocessorMacroCount   = static_cast<SlangInt>(macros.size());
    session_desc.fileSystem               = &vfs;

    Slang::ComPtr<slang::ISession> session;
    if (SLANG_FAILED(global_session->createSession(session_desc, session.writeRef()))) co_return std::nullopt;

    auto identity     = normalize_asset_path_string(path);
    auto preprocessed = processor_preprocess_slang_source(source_text, path);

    Slang::ComPtr<slang::IBlob> diag;
    slang::IModule* mod =
        session->loadModuleFromSourceString("module", identity.c_str(), preprocessed.c_str(), diag.writeRef());
    if (!mod) co_return std::nullopt;

    Slang::ComPtr<ISlangBlob> blob;
    if (SLANG_FAILED(mod->serialize(blob.writeRef())) || !blob) co_return std::nullopt;

    const auto* ptr = static_cast<const std::uint8_t*>(blob->getBufferPointer());
    co_return std::vector<std::uint8_t>(ptr, ptr + blob->getBufferSize());
}

}  // namespace

// ─── Shader::preprocess ────────────────────────────────────────────────────
// Scans WGSL source for:
//   #define_import_path <name>  → import_path = Custom(name)
//   #import "path"              → AssetPath import
//   #import name                → Custom import
std::pair<ShaderImport, std::vector<ShaderImport>> Shader::preprocess(std::string_view source,
                                                                      const epix::assets::AssetPath& path) {
    std::optional<ShaderImport> import_path;
    std::vector<ShaderImport> imports;

    std::size_t pos = 0;
    while (pos < source.size()) {
        std::size_t nl        = source.find('\n', pos);
        std::string_view line = (nl == std::string_view::npos) ? source.substr(pos) : source.substr(pos, nl - pos);
        pos                   = (nl == std::string_view::npos) ? source.size() : nl + 1;

        // Trim leading whitespace
        std::size_t ws = line.find_first_not_of(" \t\r");
        if (ws == std::string_view::npos) continue;
        std::string_view t = line.substr(ws);

        if (!t.starts_with('#')) continue;

        // Skip the '#'
        t                          = t.substr(1);
        std::size_t sp             = t.find_first_of(" \t");
        std::string_view directive = (sp == std::string_view::npos) ? t : t.substr(0, sp);
        std::string_view rest      = (sp == std::string_view::npos) ? std::string_view{} : t.substr(sp + 1);
        // trim rest
        std::size_t rs = rest.find_first_not_of(" \t");
        rest           = (rs == std::string_view::npos) ? std::string_view{} : rest.substr(rs);

        if (directive == "define_import_path" && !rest.empty()) {
            // e.g. #define_import_path some::module::name
            import_path = ShaderImport::custom(normalize_custom_shader_path(rest));
        } else if (directive == "import" && !rest.empty()) {
            if (rest.starts_with('"')) {
                // #import "asset/path.wgsl"  (optionally with source:// prefix)
                // Resolve immediately to the concrete asset path visible from this shader.
                auto end_q    = rest.find('"', 1);
                std::string p = end_q == std::string_view::npos ? std::string(rest.substr(1))
                                                                : std::string(rest.substr(1, end_q - 1));
                imports.emplace_back(
                    ShaderImport::asset_path(resolve_asset_path_literal(path, epix::assets::AssetPath(std::move(p)))));
            } else {
                // #import some::module::name  (possibly with "as alias")
                std::size_t as_pos = rest.find(" as ");
                std::string name   = std::string(as_pos == std::string_view::npos ? rest : rest.substr(0, as_pos));
                // trim trailing whitespace
                while (!name.empty() && (name.back() == ' ' || name.back() == '\t')) name.pop_back();
                imports.emplace_back(ShaderImport::custom(normalize_custom_shader_path(name)));
            }
        }
    }

    ShaderImport ip = import_path.value_or(ShaderImport::asset_path(path));
    return {std::move(ip), std::move(imports)};
}

// ─── Shader::preprocess_slang ──────────────────────────────────────────────
// Scans Slang source for:
//   module <name>;              → sets import_path as a custom module name
//   import <name>;              → inter-module dependency (custom import)
//   import "path";              → file dependency (AssetPath import)
//   __include <name>;           → intra-module dependency (custom import)
//   __include "path";           → intra-module file inclusion (AssetPath import)
// Unquoted names always become custom names. Quoted names keep asset-path semantics:
// `source://...` is a full asset path, `/...` is source-root-relative, and everything else
// stays relative to the importing asset until resolved against that asset path.
std::pair<ShaderImport, std::vector<ShaderImport>> Shader::preprocess_slang(std::string_view source,
                                                                            const epix::assets::AssetPath& path) {
    std::optional<ShaderImport> import_path;
    std::vector<ShaderImport> imports;

    for (const auto& directive : internal::slang_directives(source)) {
        if (directive.keyword == "module") {
            import_path = ShaderImport::custom(normalize_custom_shader_path(directive.name));
        } else if (directive.name.front() == '"') {
            imports.emplace_back(ShaderImport::asset_path(parse_slang_asset_path_literal(directive.name, path)));
        } else {
            imports.emplace_back(ShaderImport::custom(normalize_custom_shader_path(directive.name)));
        }
    }

    ShaderImport ip = import_path.value_or(ShaderImport::asset_path(path));
    return {std::move(ip), std::move(imports)};
}

// ─── ShaderSpecializations persistence ────────────────────────────────────
zpp::bits::errc ShaderSpecializations::serialize(assets::MetaArchiveOut& archive,
                                                 const ShaderSpecializations& self,
                                                 const assets::AssetServer& asset_server) {
    if (auto err = write_parameters(archive, self.defines_); zpp::bits::failure(err)) return err;
    if (auto err = write_parameters(archive, self.links_); zpp::bits::failure(err)) return err;

    struct ModuleEntry {
        std::optional<assets::AssetPath> owner;
        const Parameters* params = nullptr;
    };
    std::vector<ModuleEntry> sorted_modules;
    sorted_modules.reserve(self.modules_.size());
    for (const auto& [owner, params] : self.modules_) {
        auto path = resolve_owner_path(owner, asset_server);
        if (!path) return path.error();
        sorted_modules.push_back({std::move(*path), &params});
    }
    std::sort(sorted_modules.begin(), sorted_modules.end(),
              [](const ModuleEntry& a, const ModuleEntry& b) { return a.owner < b.owner; });
    for (std::size_t i = 1; i < sorted_modules.size(); ++i) {
        if (sorted_modules[i - 1].owner == sorted_modules[i].owner) return std::errc::invalid_argument;
    }
    if (auto err = archive(static_cast<std::uint32_t>(sorted_modules.size())); zpp::bits::failure(err)) return err;
    for (const auto& group : sorted_modules) {
        if (auto err = write_owner_path(archive, group.owner); zpp::bits::failure(err)) return err;
        if (auto err = write_parameters(archive, *group.params); zpp::bits::failure(err)) return err;
    }

    struct EntryGroup {
        std::optional<assets::AssetPath> owner;
        const std::optional<std::string>* name = nullptr;
        const Parameters* params               = nullptr;
    };
    std::vector<EntryGroup> sorted_entries;
    sorted_entries.reserve(self.entries_.size());
    for (const auto& [ctx, params] : self.entries_) {
        auto path = resolve_owner_path(ctx.owner, asset_server);
        if (!path) return path.error();
        sorted_entries.push_back({std::move(*path), &ctx.name, &params});
    }
    std::sort(sorted_entries.begin(), sorted_entries.end(), [](const EntryGroup& a, const EntryGroup& b) {
        return std::tie(a.owner, *a.name) < std::tie(b.owner, *b.name);
    });
    for (std::size_t i = 1; i < sorted_entries.size(); ++i) {
        if (sorted_entries[i - 1].owner == sorted_entries[i].owner &&
            *sorted_entries[i - 1].name == *sorted_entries[i].name) {
            return std::errc::invalid_argument;
        }
    }
    if (auto err = archive(static_cast<std::uint32_t>(sorted_entries.size())); zpp::bits::failure(err)) return err;
    for (const auto& group : sorted_entries) {
        if (auto err = write_owner_path(archive, group.owner); zpp::bits::failure(err)) return err;
        if (auto err = archive(*group.name); zpp::bits::failure(err)) return err;
        if (auto err = write_parameters(archive, *group.params); zpp::bits::failure(err)) return err;
    }
    return {};
}

zpp::bits::errc ShaderSpecializations::serialize(assets::MetaArchiveIn& archive,
                                                 ShaderSpecializations& self,
                                                 const assets::AssetServer& asset_server) {
    ShaderSpecializations next;
    if (auto err = read_parameters(archive, next.defines_); zpp::bits::failure(err)) return err;
    if (auto err = read_parameters(archive, next.links_); zpp::bits::failure(err)) return err;

    std::uint32_t module_count = 0;
    if (auto err = archive(module_count); zpp::bits::failure(err)) return err;
    for (std::uint32_t i = 0; i < module_count; ++i) {
        Owner owner;
        Parameters params;
        if (auto err = read_owner_shader_id(archive, asset_server, owner); zpp::bits::failure(err)) return err;
        if (auto err = read_parameters(archive, params); zpp::bits::failure(err)) return err;
        if (!next.modules_.try_emplace(std::move(owner), std::move(params)).second) {
            return std::errc::invalid_argument;
        }
    }

    std::uint32_t entry_count = 0;
    if (auto err = archive(entry_count); zpp::bits::failure(err)) return err;
    for (std::uint32_t i = 0; i < entry_count; ++i) {
        EntryContext ctx;
        Parameters params;
        if (auto err = read_owner_shader_id(archive, asset_server, ctx.owner); zpp::bits::failure(err)) return err;
        if (auto err = archive(ctx.name); zpp::bits::failure(err)) return err;
        if (auto err = read_parameters(archive, params); zpp::bits::failure(err)) return err;
        if (!next.entries_.try_emplace(std::move(ctx), std::move(params)).second) {
            return std::errc::invalid_argument;
        }
    }

    self = std::move(next);
    return {};
}

// ─── Shader constructors ───────────────────────────────────────────────────
Shader Shader::from_wgsl(std::string source, epix::assets::AssetPath path) {
    auto [ip, imps] = Shader::preprocess(source, path);
    Shader s;
    s.path        = std::move(path);
    s.source      = Source::wgsl(std::move(source));
    s.import_path = std::move(ip);
    s.imports     = std::move(imps);
    return s;
}

Shader Shader::from_wgsl_with_spec(std::string source,
                                   epix::assets::AssetPath path,
                                   ShaderSpecializations specialization) {
    auto s           = Shader::from_wgsl(std::move(source), std::move(path));
    s.specialization = std::move(specialization);
    return s;
}

Shader Shader::from_spirv(std::vector<std::uint8_t> source, epix::assets::AssetPath path) {
    Shader s;
    s.path        = path;
    s.source      = Source::spirv(std::move(source));
    s.import_path = ShaderImport::asset_path(s.path);
    // imports is empty (no text to parse)
    return s;
}

Shader Shader::from_slang(std::string source, epix::assets::AssetPath path) {
    auto [ip, imps] = Shader::preprocess_slang(source, path);
    Shader s;
    s.path        = std::move(path);
    s.source      = Source::slang(std::move(source));
    s.import_path = std::move(ip);
    s.imports     = std::move(imps);
    return s;
}

Shader Shader::from_slang_with_spec(std::string source,
                                    epix::assets::AssetPath path,
                                    ShaderSpecializations specialization) {
    auto s           = Shader::from_slang(std::move(source), std::move(path));
    s.specialization = std::move(specialization);
    return s;
}

Shader Shader::from_slang_ir(std::vector<std::uint8_t> bytes, epix::assets::AssetPath path) {
    Shader s;
    s.path        = path;
    s.source      = Source::slang_ir(std::move(bytes));
    s.import_path = ShaderImport::asset_path(s.path);
    // No imports — the module graph is embedded in the IR blob.
    return s;
}

// ─── ShaderLoader ──────────────────────────────────────────────────────────
std::span<std::string_view> ShaderLoader::extensions() {
    static std::array exts = {std::string_view{"wgsl"}, std::string_view{"spv"}, std::string_view{"slang"},
                              std::string_view{"slang-module"}};
    return exts;
}

STDEXEC::task<std::expected<Shader, ShaderLoaderError>> ShaderLoader::load(assets::Reader& reader,
                                                                           const Settings& settings,
                                                                           assets::LoadContext& context) {
    const auto& asset_path = context.path();
    const auto& raw_path   = asset_path.path;

    spdlog::trace("[shader] Loading shader from '{}'.", normalize_asset_path_string(asset_path));

    // Read all bytes
    std::vector<uint8_t> bytes;
    auto read_result = co_await reader.read_to_end(bytes);
    if (!read_result) {
        co_return std::unexpected(ShaderLoaderError::io(std::make_error_code(std::io_errc::stream), raw_path));
    }

    auto attach_dependencies = [&](Shader& shader) {
        std::unordered_set<std::string> seen_dep_paths;
        seen_dep_paths.insert(normalize_asset_path_string(context.path()));

        auto add_file_dep = [&](const assets::AssetPath& dep_path) {
            if (dep_path.path.empty()) return;
            if (!seen_dep_paths.insert(normalize_asset_path_string(dep_path)).second) return;
            auto handle = context.asset_server().template load<Shader>(dep_path);
            context.track_dependency(assets::UntypedAssetId(handle.id()));
            shader.file_dependencies.push_back(std::move(handle));
        };

        for (const auto& imp : shader.imports) {
            if (imp.is_asset_path()) {
                add_file_dep(resolve_dependency_path(context.path(), imp));
            }
        }

        std::vector<assets::AssetPath> owner_paths;
        auto collect_owner = [&](const std::optional<assets::UntypedAssetId>& owner) {
            if (!owner.has_value()) return;
            auto resolved = context.asset_server().get_path(*owner);
            if (resolved.has_value() && !resolved->path.empty()) {
                owner_paths.push_back(std::move(*resolved));
            }
        };
        for (const auto& [owner, _] : shader.specialization.modules()) {
            collect_owner(owner);
        }
        for (const auto& [ctx, _] : shader.specialization.entries()) {
            collect_owner(ctx.owner);
        }
        std::sort(owner_paths.begin(), owner_paths.end(), [](const auto& a, const auto& b) {
            return normalize_asset_path_string(a) < normalize_asset_path_string(b);
        });
        for (const auto& owner_path : owner_paths) {
            add_file_dep(owner_path);
        }
    };

    if (has_processed_magic(bytes)) {
        auto decoded = deserialize_processed_shader(bytes);
        if (!decoded.has_value()) {
            co_return std::unexpected(ShaderLoaderError::parse(raw_path, 0));
        }

        Shader shader;
        shader.path           = asset_path;
        shader.source         = std::move(decoded->source);
        shader.import_path    = std::move(decoded->import_path);
        shader.imports        = std::move(decoded->imports);
        shader.specialization = settings.specialization;
        attach_dependencies(shader);
        co_return shader;
    }

    auto ext = raw_path.extension().string();
    // strip leading dot
    if (!ext.empty() && ext.front() == '.') ext = ext.substr(1);

    if (ext == "spv") {
        if (bytes.size() % sizeof(std::uint8_t) != 0) {
            co_return std::unexpected(ShaderLoaderError::parse(raw_path, 0));
        }
        auto shader           = Shader::from_spirv(std::move(bytes), asset_path);
        shader.specialization = settings.specialization;
        attach_dependencies(shader);
        co_return shader;
    }

    if (ext == "wgsl") {
        if (!settings.specialization.defines().empty()) {
            spdlog::debug("[shader] Applying {} defines to '{}'.", settings.specialization.defines().size(),
                          normalize_asset_path_string(asset_path));
        }
        std::size_t bad_utf8 = 0;
        if (!validate_utf8_bytes(bytes, bad_utf8)) {
            co_return std::unexpected(ShaderLoaderError::parse(raw_path, bad_utf8));
        }
        std::string text(bytes.begin(), bytes.end());
        auto shader = Shader::from_wgsl_with_spec(std::move(text), asset_path, settings.specialization);
        attach_dependencies(shader);
        co_return shader;
    }

    if (ext == "slang") {
        std::size_t bad_utf8 = 0;
        if (!validate_utf8_bytes(bytes, bad_utf8)) {
            co_return std::unexpected(ShaderLoaderError::parse(raw_path, bad_utf8));
        }
        std::string text(bytes.begin(), bytes.end());
        auto shader = Shader::from_slang_with_spec(std::move(text), asset_path, settings.specialization);
        attach_dependencies(shader);
        co_return shader;
    }

    if (ext == "slang-module") {
        // Raw Slang IR blob — no text to parse, no imports to infer.
        auto shader           = Shader::from_slang_ir(std::move(bytes), asset_path);
        shader.specialization = settings.specialization;
        attach_dependencies(shader);
        co_return shader;
    }

    co_return std::unexpected(ShaderLoaderError::parse(raw_path, 0));
}

STDEXEC::task<std::expected<ShaderProcessor::OutputLoader::Settings, std::exception_ptr>> ShaderProcessor::process(
    assets::ProcessContext& context, const Settings& settings, assets::Writer& writer) const {
    try {
        const auto& raw_path = context.path().path;

        std::vector<uint8_t> bytes;
        auto read_result = co_await context.asset_reader().read_to_end(bytes);
        if (!read_result) {
            co_return std::unexpected(
                std::make_exception_ptr(std::runtime_error("Failed to read shader source for processing")));
        }

        std::string ext = raw_path.extension().string();
        if (!ext.empty() && ext.front() == '.') ext = ext.substr(1);

        auto register_process_deps = [&](const Shader& shader) {
            for (const auto& imp : shader.imports) {
                if (!imp.is_asset_path()) continue;
                auto dep = resolve_dependency_path(context.path(), imp);
                context.new_processed_info().process_dependencies.push_back(
                    epix::assets::ProcessDependencyInfo{.full_hash = 0, .path = normalize_asset_path_string(dep)});
            }
        };

        auto write_serialized = [&](const Shader& shader) -> STDEXEC::task<bool> {
            auto encoded = serialize_processed_shader(shader);
            auto result  = co_await writer.write(std::span<const uint8_t>(encoded.data(), encoded.size()));
            co_return result.has_value();
        };

        if (ext == "wgsl" && settings.preprocess_wgsl) {
            std::size_t bad_utf8 = 0;
            if (!validate_utf8_bytes(bytes, bad_utf8)) {
                co_return std::unexpected(std::make_exception_ptr(std::runtime_error("Invalid UTF-8 in WGSL")));
            }

            auto shader = Shader::from_wgsl_with_spec(std::string(bytes.begin(), bytes.end()), context.path(),
                                                      settings.loader_settings.specialization);
            register_process_deps(shader);
            if (!co_await write_serialized(shader)) {
                co_return std::unexpected(
                    std::make_exception_ptr(std::runtime_error("Failed to write processed WGSL")));
            }
            co_return settings.loader_settings;
        }

        if (ext == "slang" && settings.preprocess_slang) {
            std::size_t bad_utf8 = 0;
            if (!validate_utf8_bytes(bytes, bad_utf8)) {
                co_return std::unexpected(std::make_exception_ptr(std::runtime_error("Invalid UTF-8 in Slang")));
            }

            auto source_str = std::string(bytes.begin(), bytes.end());

            // When IR compilation is requested, attempt to compile the module to
            // a serialized Slang IR blob with any baked Define macros applied.
            // On any failure (or invalid Define kind) the code falls through to the
            // normal text-preprocessing path.
            if (settings.preprocess_slang_to_ir) {
                if (auto baked_defines = canonical_sorted_defines(settings.loader_settings.specialization.defines())) {
                    auto registry = std::static_pointer_cast<ProcessorCustomShaderRegistry>(custom_registry_);
                    auto ir_opt   = co_await try_compile_slang_to_ir(source_str, context.path(), context.processor(),
                                                                     registry, *baked_defines);
                    if (ir_opt.has_value()) {
                        Shader ir_shader;
                        ir_shader.path           = context.path();
                        ir_shader.source         = Source::slang_ir(std::move(*ir_opt), std::move(*baked_defines));
                        ir_shader.specialization = settings.loader_settings.specialization;
                        {
                            auto [ip, imps]       = Shader::preprocess_slang(source_str, context.path());
                            ir_shader.imports     = std::move(imps);
                            ir_shader.import_path = std::move(ip);
                        }
                        register_process_deps(ir_shader);
                        if (!co_await write_serialized(ir_shader)) {
                            co_return std::unexpected(
                                std::make_exception_ptr(std::runtime_error("Failed to write processed Slang IR")));
                        }
                        co_return settings.loader_settings;
                    }
                    // Compilation failed — fall through to text-processing path.
                    spdlog::debug("[shader] Slang IR compilation failed for '{}', falling back to text.",
                                  normalize_asset_path_string(context.path()));
                } else {
                    spdlog::debug("[shader] Non-Define specialization in defines for '{}', falling back to text.",
                                  normalize_asset_path_string(context.path()));
                }
            }

            auto shader = Shader::from_slang_with_spec(std::move(source_str), context.path(),
                                                       settings.loader_settings.specialization);
            register_process_deps(shader);
            if (!co_await write_serialized(shader)) {
                co_return std::unexpected(
                    std::make_exception_ptr(std::runtime_error("Failed to write processed Slang")));
            }
            co_return settings.loader_settings;
        }

        // slang-module: pass the raw bytes through unchanged.  The loader will
        // handle them as a raw Slang IR blob (identified by the extension).
        if (ext == "slang-module") {
            auto wr = co_await writer.write(std::span<const uint8_t>(bytes.data(), bytes.size()));
            if (!wr.has_value()) {
                co_return std::unexpected(
                    std::make_exception_ptr(std::runtime_error("Failed to write slang-module bytes")));
            }
            co_return settings.loader_settings;
        }

        // Copy-through for all other formats/extensions.
        auto wr = co_await writer.write(std::span<const uint8_t>(bytes.data(), bytes.size()));
        if (!wr.has_value()) {
            co_return std::unexpected(
                std::make_exception_ptr(std::runtime_error("Failed to write processed shader bytes")));
        }
        co_return settings.loader_settings;
    } catch (...) {
        co_return std::unexpected(std::current_exception());
    }
}

// ─── ShaderPlugin ──────────────────────────────────────────────────────────
void ShaderPlugin::attach(epix::app::App& app) {
    spdlog::debug("[shader] Attaching ShaderPlugin, registering shader asset loader.");
    assets::app_register_asset<Shader>(app);
    assets::app_register_loader<ShaderLoader>(app);

    // Sync shader asset insertion/modification/removal to ShaderCache (when present).
    app.add_systems(app::Last, ecs::into([](ecs::ResMut<ShaderCache> cache, ecs::ResMut<assets::Assets<Shader>> shaders,
                                            ecs::EventReader<assets::AssetEvent<Shader>> events) {
                                   cache->sync(events.read(), *shaders);
                               })
                                   .after(assets::AssetSystems::WriteEvents)
                                   .run_if([](std::optional<ecs::Res<ShaderCache>> opt) { return opt.has_value(); })
                                   .set_name("sync shader cache"));

    if (app.world_mut().get_resource<assets::AssetProcessor>().has_value()) {
        auto processor_registry = std::make_shared<ProcessorCustomShaderRegistry>();
        assets::app_register_asset_processor<ShaderProcessor>(app, ShaderProcessor{processor_registry});
        assets::app_set_default_asset_processor<ShaderProcessor>(app, "wgsl");
        assets::app_set_default_asset_processor<ShaderProcessor>(app, "slang");
        assets::app_set_default_asset_processor<ShaderProcessor>(app, "slang-module");

        // Keep a processor-visible registry of manually added shader modules so
        // preprocess_slang_to_ir can resolve custom imports that are not
        // discoverable via file-based dependency traversal.
        app.add_systems(app::Last, ecs::into([processor_registry](ecs::ResMut<assets::Assets<Shader>> shaders,
                                                                  ecs::Res<assets::AssetServer> server,
                                                                  ecs::EventReader<assets::AssetEvent<Shader>> events) {
                                       std::vector<assets::AssetPath> reload_paths;
                                       for (const auto& event : events.read()) {
                                           if (event.is_loaded_with_dependencies() || event.is_modified()) {
                                               auto shader = shaders->get(event.id);
                                               if (shader.has_value()) {
                                                   auto affected = processor_registry->upsert(event.id, shader->get());
                                                   for (auto dep_id : affected) {
                                                       auto dep_shader = shaders->get(dep_id);
                                                       if (dep_shader.has_value()) {
                                                           reload_paths.push_back(dep_shader->get().path);
                                                       }
                                                   }
                                               }
                                           } else if (event.is_unused()) {
                                               auto affected = processor_registry->remove_id(event.id);
                                               for (auto dep_id : affected) {
                                                   auto dep_shader = shaders->get(dep_id);
                                                   if (dep_shader.has_value()) {
                                                       reload_paths.push_back(dep_shader->get().path);
                                                   }
                                               }
                                           }
                                       }

                                       for (const auto& path : reload_paths) {
                                           (void)server->reload(path);
                                       }
                                   })
                                       .after(assets::AssetSystems::WriteEvents)
                                       .set_name("sync processor custom shader registry"));
    }
}
