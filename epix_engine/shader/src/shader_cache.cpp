#include <slang-com-ptr.h>
#include <slang-deprecated.h>
#include <slang.h>
#include <spdlog/spdlog.h>

#include "slang_directives.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <epix/shader.hpp>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <queue>
#include <ranges>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

using namespace epix::shader;

namespace epix::shader {

namespace {

constexpr std::string_view k_shader_custom_source = "shader_custom";

std::string normalize_path_string(std::string path) {
    std::ranges::replace(path, '\\', '/');
    return path;
}

std::filesystem::path normalize_custom_shader_path(std::string_view name) {
    if (name.size() >= 2 && name.front() == '"') {
        auto end_q = name.find('"', 1);
        name       = end_q == std::string_view::npos ? name.substr(1) : name.substr(1, end_q - 1);
    }

    if (auto scheme = name.find("://"); scheme != std::string_view::npos) {
        name = name.substr(scheme + 3);
    }

    // Module names are token sequences: `a . b` and `a.b` name the same
    // module. In particular, Slang's preprocessing output separates tokens.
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

assets::AssetPath shader_custom_path(std::filesystem::path path) {
    return assets::AssetPath(assets::AssetSourceId(std::string(k_shader_custom_source)),
                             std::move(path).lexically_normal());
}

assets::AssetPath resolve_slang_compile_path(std::string_view name,
                                             const assets::AssetPath& importer_path,
                                             bool force_custom) {
    if (force_custom || name.empty() || name.front() != '"') {
        return shader_custom_path(normalize_custom_shader_path(name));
    }

    auto end_q     = name.find('"', 1);
    auto literal   = end_q == std::string_view::npos ? name.substr(1) : name.substr(1, end_q - 1);
    auto path_text = normalize_path_string(std::string(literal));
    auto path_part = std::string_view(path_text);
    if (auto scheme = path_text.find("://"); scheme != std::string::npos) {
        path_part = std::string_view(path_text).substr(scheme + 3);
    }
    if (std::filesystem::path(path_part).extension().empty()) {
        path_text += ".slang";
    }

    auto resolved = assets::AssetPath(std::move(path_text));
    if (!resolved.source.is_default()) {
        return resolved;
    }
    if (resolved.path.has_root_directory()) {
        return assets::AssetPath(importer_path.source, resolved.path.relative_path(), resolved.label);
    }
    return importer_path.resolve(resolved);
}

std::string slang_literal(const assets::AssetPath& path) { return '"' + canonical_asset_path_string(path) + '"'; }

std::string preprocess_slang_compile_source(std::string_view source, const assets::AssetPath& importer_path) {
    return internal::rewrite_slang_directives(source, [&](const auto& directive) {
        return slang_literal(resolve_slang_compile_path(directive.name, importer_path, directive.keyword == "module"));
    });
}

// ─── ShaderCache helpers ───────────────────────────────────────────────────

std::vector<ShaderImport> visible_imports(const Shader& shader) {
    auto visible = std::vector<ShaderImport>{ShaderImport::asset_path(shader.path)};
    if (shader.import_path != visible.front()) visible.push_back(shader.import_path);
    return visible;
}

ShaderImport resolve_import_key(const Shader& importer, const ShaderImport& import_ref) {
    if (import_ref.is_custom()) return import_ref;
    auto resolved = import_ref.as_asset_path();
    if (!resolved.source.is_default()) return ShaderImport::asset_path(std::move(resolved));
    if (resolved.path.has_root_directory()) {
        return ShaderImport::asset_path(
            assets::AssetPath(importer.path.source, resolved.path.relative_path(), resolved.label));
    }
    return ShaderImport::asset_path(importer.path.resolve(resolved));
}

using ConfigError = ShaderCacheError::SpecializationConfigError;
using Stage       = ShaderCacheError::SlangCompileError::Stage;

ShaderCacheError make_config_error(const assets::AssetPath& root_path,
                                   std::string_view entry,
                                   ConfigError::Cause cause) {
    return ShaderCacheError{ConfigError{
        .shader = root_path,
        .entry  = entry.empty() ? std::nullopt : std::optional<std::string>(std::string(entry)),
        .cause  = std::move(cause),
    }};
}

std::optional<assets::Handle<Shader>> weak_owner_handle(const std::optional<assets::UntypedAssetId>& owner) {
    if (!owner.has_value()) return std::nullopt;
    if (const auto typed = owner->try_typed<Shader>()) {
        return assets::Handle<Shader>(*typed);
    }
    return std::nullopt;
}

struct ClosureDag {
    std::vector<assets::AssetId<Shader>> nodes;      // nodes[0] == root, discovery order
    std::vector<assets::AssetId<Shader>> postorder;  // leaves before parents
    std::unordered_map<assets::AssetId<Shader>, std::size_t> index_of;
    std::vector<std::unordered_set<std::size_t>> reachable;  // strict transitive descendants
};

std::expected<ClosureDag, ShaderCacheError> build_closure_dag(
    assets::AssetId<Shader> root,
    const std::vector<ShaderImport>& root_active_imports,
    const std::unordered_map<assets::AssetId<Shader>, Shader>& shaders,
    const std::unordered_map<assets::AssetId<Shader>, ShaderData>& data,
    bool wgsl_error_style) {
    ClosureDag dag;
    std::vector<std::uint8_t> visit_state;
    std::vector<std::vector<std::size_t>> edges;
    std::vector<assets::AssetId<Shader>> stack_ids;

    const auto ensure_node = [&](assets::AssetId<Shader> id) -> std::size_t {
        if (auto it = dag.index_of.find(id); it != dag.index_of.end()) return it->second;
        const std::size_t idx = dag.nodes.size();
        dag.index_of.emplace(id, idx);
        dag.nodes.push_back(id);
        visit_state.push_back(0);
        edges.emplace_back();
        return idx;
    };

    const auto make_cycle_error = [&](assets::AssetId<Shader> repeated_id) -> ShaderCacheError {
        if (wgsl_error_style) {
            std::vector<std::string> chain;
            const auto pos = std::ranges::find(stack_ids, repeated_id);
            for (auto it = pos; it != stack_ids.end(); ++it) {
                chain.push_back(shaders.at(*it).import_path.module_name());
            }
            chain.push_back(shaders.at(repeated_id).import_path.module_name());
            return ShaderCacheError::process_error(ComposeError{ComposeError::CircularImport{std::move(chain)}});
        }
        return ShaderCacheError::slang_error(ShaderCacheError::SlangCompileError::Stage::Compose,
                                             "Circular shader imports while collecting closure");
    };

    const auto provider = [&](assets::AssetId<Shader> id, const ShaderImport& import_ref)
        -> std::expected<assets::AssetId<Shader>, ShaderCacheError> {
        if (const auto dit = data.find(id); dit != data.end()) {
            if (const auto rit = dit->second.resolved_imports.find(import_ref);
                rit != dit->second.resolved_imports.end()) {
                if (shaders.contains(rit->second)) return rit->second;
            }
        }
        return std::unexpected(
            ShaderCacheError::import_not_available({resolve_import_key(shaders.at(id), import_ref)}));
    };

    std::function<std::expected<void, ShaderCacheError>(std::size_t)> dfs =
        [&](std::size_t u_idx) -> std::expected<void, ShaderCacheError> {
        const auto u_id = dag.nodes[u_idx];
        visit_state[u_idx] = 1;
        stack_ids.push_back(u_id);

        const auto& imps = (u_id == root) ? root_active_imports : shaders.at(u_id).imports;
        for (const auto& imp : imps) {
            const auto dep_id = provider(u_id, imp);
            if (!dep_id) return std::unexpected(dep_id.error());
            const std::size_t v_idx = ensure_node(*dep_id);
            edges[u_idx].push_back(v_idx);
            if (visit_state[v_idx] == 1) return std::unexpected(make_cycle_error(*dep_id));
            if (visit_state[v_idx] == 0) {
                if (auto res = dfs(v_idx); !res) return res;
            }
        }

        stack_ids.pop_back();
        visit_state[u_idx] = 2;
        dag.postorder.push_back(u_id);
        return {};
    };

    const std::size_t root_idx = ensure_node(root);
    if (auto res = dfs(root_idx); !res) return std::unexpected(res.error());

    dag.reachable.resize(dag.nodes.size());
    for (const auto u_id : dag.postorder) {
        const std::size_t u_idx = dag.index_of.at(u_id);
        for (const std::size_t v_idx : edges[u_idx]) {
            dag.reachable[u_idx].insert(v_idx);
            dag.reachable[u_idx].insert(dag.reachable[v_idx].begin(), dag.reachable[v_idx].end());
        }
    }
    return dag;
}

template <typename Fn>
void for_each_sorted_param(const ShaderSpecializations::Parameters& params, Fn&& fn) {
    std::vector<std::pair<std::string_view, const ShaderSpecialization*>> sorted;
    sorted.reserve(params.size());
    for (const auto& [name, val] : params) sorted.emplace_back(name, &val);
    std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& [name, val] : sorted) fn(name, *val);
}

struct SortedModuleGroup {
    std::optional<assets::UntypedAssetId> owner;
    const ShaderSpecializations::Parameters* params = nullptr;
};

std::vector<SortedModuleGroup> sorted_module_groups(const ShaderSpecializations& spec) {
    std::vector<SortedModuleGroup> groups;
    const auto& mods = spec.modules();
    groups.reserve(mods.size());
    for (const auto& [owner, params] : mods) {
        if (!params.empty()) groups.push_back({owner, &params});
    }
    std::sort(groups.begin(), groups.end(),
              [](const SortedModuleGroup& a, const SortedModuleGroup& b) { return a.owner < b.owner; });
    return groups;
}

struct SortedEntryGroup {
    std::optional<assets::UntypedAssetId> owner;
    std::optional<std::string_view> name;
    const ShaderSpecializations::Parameters* params = nullptr;
};

std::vector<SortedEntryGroup> sorted_entry_groups(const ShaderSpecializations& spec) {
    std::vector<SortedEntryGroup> groups;
    const auto& entries = spec.entries();
    groups.reserve(entries.size());
    for (const auto& [ctx, params] : entries) {
        if (!params.empty()) groups.push_back({ctx.owner, ctx.name, &params});
    }
    std::sort(groups.begin(), groups.end(), [](const SortedEntryGroup& a, const SortedEntryGroup& b) {
        return std::tie(a.owner, a.name) < std::tie(b.owner, b.name);
    });
    return groups;
}

std::expected<void, ShaderCacheError> validate_defines_only(
    const ShaderSpecializations::Parameters& defs,
    const assets::AssetPath& root_path,
    std::string_view entry,
    const ConfigError::Origin& origin) {
    std::expected<void, ShaderCacheError> res;
    for_each_sorted_param(defs, [&](std::string_view name, const ShaderSpecialization& val) {
        if (!res) return;
        if (val.kind() != ShaderSpecialization::Kind::Define) {
            res = std::unexpected(make_config_error(
                root_path, entry,
                ConfigError::WrongKind{
                    .target   = ConfigError::DefineAt{std::string(name)},
                    .origin   = origin,
                    .expected = ShaderSpecialization::Kind::Define,
                    .found    = val.kind(),
                }));
        }
    });
    return res;
}

template <typename Vec, typename Proj>
void sort_and_dedup_keep_last(Vec& vec, Proj proj) {
    if (vec.empty()) return;
    std::ranges::stable_sort(vec, {}, proj);
    std::size_t out = 0;
    for (std::size_t i = 0; i < vec.size(); ++i) {
        if (i + 1 < vec.size() && std::invoke(proj, vec[i]) == std::invoke(proj, vec[i + 1])) {
            continue;
        }
        if (out != i) vec[out] = std::move(vec[i]);
        ++out;
    }
    vec.erase(vec.begin() + static_cast<std::ptrdiff_t>(out), vec.end());
}

bool owner_in_closure(const std::optional<assets::UntypedAssetId>& owner,
                      assets::AssetId<Shader> root,
                      const ClosureDag* dag) {
    if (!owner.has_value()) return true;
    const auto typed = owner->try_typed<Shader>();
    if (!typed.has_value()) return false;
    if (dag) return dag->index_of.contains(*typed);
    return *typed == root;
}

std::expected<void, ShaderCacheError> validate_non_slang_specializations(
    const ShaderSpecializations& spec,
    const ConfigError::Origin& origin,
    assets::AssetId<Shader> root,
    const ClosureDag* dag,
    const assets::AssetPath& root_path,
    std::string_view entry,
    bool allow_defines,
    std::string_view backend_label) {
    const auto fail_unsupported = [&](std::optional<ConfigError::Target> target, std::string detail) {
        return std::unexpected(make_config_error(
            root_path, entry,
            ConfigError::UnsupportedConfiguration{
                .target = std::move(target),
                .origin = origin,
                .detail = std::move(detail),
            }));
    };

    std::expected<void, ShaderCacheError> result;
    for_each_sorted_param(spec.defines(), [&](std::string_view name, const ShaderSpecialization& val) {
        if (!result) return;
        if (!allow_defines) {
            result = fail_unsupported(ConfigError::DefineAt{std::string(name)},
                                      std::format("{} shaders do not support preprocessor defines", backend_label));
            return;
        }
        if (val.kind() != ShaderSpecialization::Kind::Define) {
            result = std::unexpected(make_config_error(
                root_path, entry,
                ConfigError::WrongKind{
                    .target   = ConfigError::DefineAt{std::string(name)},
                    .origin   = origin,
                    .expected = ShaderSpecialization::Kind::Define,
                    .found    = val.kind(),
                }));
        }
    });
    if (!result) return result;

    for_each_sorted_param(spec.links(), [&](std::string_view name, const ShaderSpecialization&) {
        if (!result) return;
        result = fail_unsupported(ConfigError::LinkAt{std::string(name)},
                                  std::format("{} shaders do not support link-time specialization", backend_label));
    });
    if (!result) return result;

    for (const auto& group : sorted_module_groups(spec)) {
        if (!owner_in_closure(group.owner, root, dag)) continue;
        for_each_sorted_param(*group.params, [&](std::string_view param, const ShaderSpecialization&) {
            if (!result) return;
            result = fail_unsupported(
                ConfigError::ModuleAt{.owner = weak_owner_handle(group.owner), .parameter = std::string(param)},
                std::format("{} shaders do not support module specialization", backend_label));
        });
        if (!result) return result;
    }

    const bool is_asset = std::holds_alternative<ConfigError::AssetOrigin>(origin);
    for (const auto& group : sorted_entry_groups(spec)) {
        if (!owner_in_closure(group.owner, root, dag)) continue;
        for_each_sorted_param(*group.params, [&](std::string_view param, const ShaderSpecialization&) {
            if (!result) return;
            ConfigError::EntryAt target{
                .owner     = weak_owner_handle(group.owner),
                .entry     = group.name ? std::optional<std::string>(std::string(*group.name)) : std::nullopt,
                .parameter = std::string(param),
            };
            if (!group.name.has_value() && (is_asset || entry.empty())) {
                result = std::unexpected(
                    make_config_error(root_path, entry, ConfigError::InvalidEntryContext{std::move(target), origin}));
                return;
            }
            result = fail_unsupported(
                std::move(target), std::format("{} shaders do not support entry specialization", backend_label));
        });
        if (!result) return result;
    }
    return {};
}

struct AssetContribution {
    std::size_t node_index = 0;
    const ShaderSpecialization* value = nullptr;
};

template <typename TargetFn>
std::expected<std::optional<ShaderSpecialization>, ShaderCacheError> merge_m2_parameter(
    const ClosureDag& dag,
    const std::unordered_map<assets::AssetId<Shader>, Shader>& shaders,
    const std::vector<AssetContribution>& contributions,
    const ShaderSpecialization* pipeline_override,
    const assets::AssetPath& root_path,
    std::string_view entry,
    TargetFn&& make_target) {
    if (pipeline_override) return *pipeline_override;
    if (contributions.empty()) return std::nullopt;

    std::vector<AssetContribution> maximals;
    maximals.reserve(contributions.size());
    for (std::size_t i = 0; i < contributions.size(); ++i) {
        const std::size_t v_idx = contributions[i].node_index;
        bool dominated          = false;
        for (std::size_t j = 0; j < contributions.size(); ++j) {
            const std::size_t u_idx = contributions[j].node_index;
            if (u_idx != v_idx && dag.reachable[u_idx].contains(v_idx)) {
                dominated = true;
                break;
            }
        }
        if (!dominated) maximals.push_back(contributions[i]);
    }

    const ShaderSpecialization& first = *maximals.front().value;
    bool all_equal                    = true;
    for (std::size_t i = 1; i < maximals.size(); ++i) {
        if (*maximals[i].value != first) {
            all_equal = false;
            break;
        }
    }
    if (all_equal) return first;

    std::sort(maximals.begin(), maximals.end(),
              [](const AssetContribution& a, const AssetContribution& b) { return a.node_index < b.node_index; });
    std::string detail;
    std::unordered_set<std::size_t> seen_nodes;
    for (const auto& item : maximals) {
        if (!seen_nodes.insert(item.node_index).second) continue;
        if (!detail.empty()) detail += " and ";
        const auto path = shaders.at(dag.nodes[item.node_index]).path.string();
        detail += path.empty() ? assets::UntypedAssetId(dag.nodes[item.node_index]).to_string_short() : path;
    }
    return std::unexpected(
        make_config_error(root_path, entry, ConfigError::ConflictingDefaults{make_target(), std::move(detail)}));
}

void reset_shader_links(
    std::unordered_map<assets::AssetId<Shader>, ShaderData>& data,
    std::unordered_map<ShaderImport, std::unordered_set<assets::AssetId<Shader>>>& waiting_on_import,
    assets::AssetId<Shader> shader_id) {
    for (auto it = waiting_on_import.begin(); it != waiting_on_import.end();) {
        it->second.erase(shader_id);
        it = it->second.empty() ? waiting_on_import.erase(it) : std::next(it);
    }
    if (auto data_it = data.find(shader_id); data_it != data.end()) {
        for (const auto& [_, provider_id] : data_it->second.resolved_imports) {
            if (auto pit = data.find(provider_id); pit != data.end()) pit->second.dependents.erase(shader_id);
        }
        data_it->second.resolved_imports.clear();
    }
    data[shader_id].dependents.clear();
}

void invalidate_dependents(
    const std::unordered_map<assets::AssetId<Shader>, Shader>& shaders,
    std::unordered_map<assets::AssetId<Shader>, ShaderData>& data,
    std::unordered_map<ShaderImport, std::unordered_set<assets::AssetId<Shader>>>& waiting_on_import,
    assets::AssetId<Shader> provider_id) {
    auto pit = data.find(provider_id);
    if (pit == data.end()) return;

    auto dependents = std::vector(pit->second.dependents.begin(), pit->second.dependents.end());
    pit->second.dependents.clear();

    for (auto dep_id : dependents) {
        auto sit = shaders.find(dep_id);
        auto dit = data.find(dep_id);
        if (sit == shaders.end() || dit == data.end()) continue;

        for (const auto& imp : sit->second.imports) {
            auto rit = dit->second.resolved_imports.find(imp);
            if (rit == dit->second.resolved_imports.end() || rit->second != provider_id) continue;
            dit->second.resolved_imports.erase(rit);
            waiting_on_import[resolve_import_key(sit->second, imp)].insert(dep_id);
        }
    }
}

std::vector<ShaderImport> missing_imports_for_shader(
    const std::unordered_map<assets::AssetId<Shader>, Shader>& shaders,
    const std::unordered_map<assets::AssetId<Shader>, ShaderData>& data,
    assets::AssetId<Shader> shader_id) {
    auto sit = shaders.find(shader_id);
    if (sit == shaders.end()) return {};

    auto dit = data.find(shader_id);
    std::vector<ShaderImport> missing;
    for (const auto& imp : sit->second.imports) {
        if (dit == data.end() || !dit->second.resolved_imports.contains(imp)) {
            missing.push_back(resolve_import_key(sit->second, imp));
        }
    }
    return missing;
}

// ─── Slang compilation helpers ─────────────────────────────────────────────

std::string format_diagnostics(std::string prefix, slang::IBlob* diagnostics) {
    if (diagnostics) {
        prefix += ": ";
        prefix += static_cast<const char*>(diagnostics->getBufferPointer());
    }
    return prefix;
}

Slang::ComPtr<ISlangBlob> make_string_blob(std::string_view text) {
    std::string terminated(text);
    terminated.push_back('\0');
    Slang::ComPtr<ISlangBlob> blob;
    blob.attach(slang_createBlob(terminated.data(), terminated.size()));
    return blob;
}

// Slang's preprocessing-only request writes to a stream rather than returning
// a module. Keep its output in memory; shader imports are still compiled by
// Slang as distinct modules, never expanded into the root's source text.
class SlangPreprocessorOutput : public ISlangWriter {
    std::vector<char> append_buffer_;

   public:
    std::string source;
    SLANG_NO_THROW SlangResult SLANG_MCALL queryInterface(SlangUUID const& uuid, void** out) override {
        if (uuid == ISlangUnknown::getTypeGuid() || uuid == ISlangWriter::getTypeGuid()) {
            *out = static_cast<ISlangWriter*>(this);
            return SLANG_OK;
        }
        *out = nullptr;
        return SLANG_E_NO_INTERFACE;
    }
    SLANG_NO_THROW uint32_t SLANG_MCALL addRef() override { return 1; }
    SLANG_NO_THROW uint32_t SLANG_MCALL release() override { return 1; }
    SLANG_NO_THROW char* SLANG_MCALL beginAppendBuffer(size_t size) override {
        append_buffer_.resize(size);
        return append_buffer_.data();
    }
    SLANG_NO_THROW SlangResult SLANG_MCALL endAppendBuffer(char* data, size_t size) override {
        return write(data, size);
    }
    SLANG_NO_THROW SlangResult SLANG_MCALL write(const char* data, size_t size) override {
        source.append(data, size);
        return SLANG_OK;
    }
    SLANG_NO_THROW void SLANG_MCALL flush() override {}
    SLANG_NO_THROW SlangBool SLANG_MCALL isConsole() override { return false; }
    SLANG_NO_THROW SlangResult SLANG_MCALL setMode(SlangWriterMode) override { return SLANG_OK; }
};

// VFS backed by canonical asset-path strings.  Preprocessing already rewrites
// every import/module path to its canonical form, so no runtime path resolution
// is needed — the VFS is a flat string→source map.
class SlangVFS : public ISlangFileSystemExt {
    struct Entry {
        std::string source;
        std::string identity;  // canonical file path (shared across aliases)
    };
    std::unordered_map<std::string, Entry> files_;

    // Slang may append .slang when resolving imports — fall back to the
    // base key when the suffixed lookup misses.
    const Entry* find_entry(const char* path) const {
        if (auto it = files_.find(path); it != files_.end()) return &it->second;
        std::string_view sv(path);
        if (sv.ends_with(".slang")) {
            if (auto it = files_.find(std::string(sv.substr(0, sv.size() - 6))); it != files_.end()) return &it->second;
        }
        return nullptr;
    }

   public:
    void add(const std::string& key, const std::string& source, const std::string& identity) {
        files_.insert_or_assign(key, Entry{source, identity});
    }

    void remove(const std::string& key) { files_.erase(key); }

    const std::string& get_source(const std::string& key) const { return files_.at(key).source; }

    // ── ISlangUnknown / ISlangCastable ──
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

    // ── ISlangFileSystem ──
    SLANG_NO_THROW SlangResult SLANG_MCALL loadFile(char const* path, ISlangBlob** outBlob) override {
        auto* entry = find_entry(path);
        if (!entry) {
            *outBlob = nullptr;
            return SLANG_E_NOT_FOUND;
        }
        *outBlob = slang_createBlob(entry->source.data(), entry->source.size());
        return SLANG_OK;
    }

    // ── ISlangFileSystemExt ──
    SLANG_NO_THROW SlangResult SLANG_MCALL getFileUniqueIdentity(const char* path,
                                                                 ISlangBlob** outUniqueIdentity) override {
        auto* entry = find_entry(path);
        if (!entry) {
            *outUniqueIdentity = nullptr;
            return SLANG_E_NOT_FOUND;
        }
        *outUniqueIdentity = make_string_blob(entry->identity).detach();
        return SLANG_OK;
    }

    // All paths are already canonical after preprocessing — return as-is.
    SLANG_NO_THROW SlangResult SLANG_MCALL calcCombinedPath(SlangPathType,
                                                            const char*,
                                                            const char* path,
                                                            ISlangBlob** pathOut) override {
        *pathOut = make_string_blob(path).detach();
        return SLANG_OK;
    }

    SLANG_NO_THROW SlangResult SLANG_MCALL getPathType(const char* path, SlangPathType* pathTypeOut) override {
        if (find_entry(path)) {
            *pathTypeOut = SLANG_PATH_TYPE_FILE;
            return SLANG_OK;
        }
        return SLANG_E_NOT_FOUND;
    }

    SLANG_NO_THROW SlangResult SLANG_MCALL getPath(PathKind, const char* path, ISlangBlob** outPath) override {
        *outPath = make_string_blob(path).detach();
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

}  // namespace

// ─── SlangCompiler ─────────────────────────────────────────────────────────

struct ShaderCache::SlangCompiler {
    struct SlotSchema {
        std::string name;
        ShaderSpecialization::Kind kind = ShaderSpecialization::Kind::Type;
    };

    struct EntrySchema {
        std::string qualified_name;
        std::vector<SlotSchema> slots;
        bool has_existential_slots = false;

        std::string_view short_name() const {
            const auto sep = qualified_name.rfind("::");
            return sep == std::string_view::npos ? std::string_view(qualified_name)
                                                  : std::string_view(qualified_name).substr(sep + 2);
        }
    };

    struct ModuleSchema {
        std::vector<SlotSchema> module_slots;
        bool has_existential_slots = false;
        std::vector<EntrySchema> entries;
    };

    struct LinkSlotSchema {
        std::string qualified_name;
        std::vector<std::string> namespace_parts;
        std::string short_name;
        std::string scalar_keyword;
        bool has_default = false;
    };

    struct ClosureSchema {
        std::unordered_map<assets::AssetId<Shader>, ModuleSchema> modules;
        std::unordered_map<std::string, LinkSlotSchema> link_slots;
        std::unordered_map<std::string, std::string> unsupported_externs;
        std::unordered_set<std::string> exported_symbols;
        bool reflection_failed = false;
        std::string reflection_error;
    };

    struct SessionBundle {
        Slang::ComPtr<slang::ISession> session;
        slang::IModule* root_module = nullptr;
        std::unordered_map<assets::AssetId<Shader>, slang::IModule*> module_by_id;
    };

    struct ResolvedSlangPlan {
        ClosureDag dag;
        std::vector<std::pair<std::string, std::string>> sorted_defines;
        std::string defs_key;
        std::string root_preprocessed;
        VariantKey variant_key;
        std::vector<VariantKey::Arg> composite_module_args;
        std::vector<VariantKey::EntryVariant> ordered_entries;
        std::vector<std::pair<LinkSlotSchema, std::string>> links_to_emit;
        std::optional<SessionBundle> warm_session;
    };

    struct SlangTarget {
        std::vector<std::uint8_t> code;
        std::optional<ShaderInterface> interface;
    };

    Slang::ComPtr<slang::IGlobalSession> global_session;

    SlangCompiler() {
        if (SLANG_FAILED(slang::createGlobalSession(global_session.writeRef()))) {
            spdlog::error("[shader.cache] Failed to create Slang global session.");
        }
    }

    void invalidate(assets::AssetId<Shader> id, const assets::AssetPath& path) {
        auto key = canonical_asset_path_string(path);
        module_ir_cache_.erase(key);
        closure_schema_cache_.erase(id);
        vfs_.remove(key);
    }

    void invalidate_ir(assets::AssetId<Shader> id, const assets::AssetPath& path) {
        module_ir_cache_.erase(canonical_asset_path_string(path));
        closure_schema_cache_.erase(id);
    }

    void clear_caches() {
        module_ir_cache_.clear();
        closure_schema_cache_.clear();
    }

    void set_preprocessed(const Shader& shader) {
        if (!shader.source.is_slang()) return;
        auto identity     = canonical_asset_path_string(shader.path);
        auto import_key   = shader.import_path.is_custom()
                                ? canonical_asset_path_string(shader_custom_path(shader.import_path.as_custom_path()))
                                : canonical_asset_path_string(shader.import_path.as_asset_path());
        auto preprocessed = preprocess_slang_compile_source(shader.source.as_str(), shader.path);
        vfs_.add(identity, preprocessed, identity);
        if (import_key != identity) vfs_.add(import_key, preprocessed, identity);
    }

    std::expected<ResolvedSlangPlan, ShaderCacheError> prepare_and_validate(
        assets::AssetId<Shader> id,
        const Shader& root_shader,
        const ShaderSpecializations& pipeline_spec,
        const ShaderSpecializations::Parameters& global_defines,
        std::string_view entry,
        const std::unordered_map<assets::AssetId<Shader>, Shader>& shaders,
        const std::unordered_map<assets::AssetId<Shader>, ShaderData>& data) {
        using Kind = ShaderSpecialization::Kind;
        const auto fail_compile = [](Stage stage, std::string message) {
            return std::unexpected(ShaderCacheError::slang_error(stage, std::move(message)));
        };
        if (!global_session) return fail_compile(Stage::SessionCreation, "Slang global session not available");

        if (auto ok = validate_defines_only(root_shader.specialization.defines(), root_shader.path, entry,
                                            ConfigError::AssetOrigin{root_shader.path});
            !ok) {
            return std::unexpected(ok.error());
        }
        if (auto ok =
                validate_defines_only(pipeline_spec.defines(), root_shader.path, entry, ConfigError::PipelineOrigin{});
            !ok) {
            return std::unexpected(ok.error());
        }
        if (auto ok = validate_defines_only(global_defines, root_shader.path, entry, ConfigError::PipelineOrigin{});
            !ok) {
            return std::unexpected(ok.error());
        }

        // Initial discovery defines: ambient globals < root defaults < pipeline overrides.
        std::vector<std::pair<std::string, std::string>> discovery_defines;
        {
            std::map<std::string, std::string> def_map;
            for (const auto& [name, val] : global_defines) {
                def_map.insert_or_assign(name, std::string(val.text()));
            }
            for (const auto& [name, val] : root_shader.specialization.defines()) {
                def_map.insert_or_assign(name, std::string(val.text()));
            }
            for (const auto& [name, val] : pipeline_spec.defines()) {
                def_map.insert_or_assign(name, std::string(val.text()));
            }
            discovery_defines.assign(def_map.begin(), def_map.end());
        }

        std::string discovery_source;
        std::vector<ShaderImport> active_root_imports;
        if (root_shader.source.is_slang()) {
            const auto original = root_shader.source.as_str();
            for (std::size_t start = 0; start < original.size();) {
                const auto end  = original.find('\n', start);
                const auto line = original.substr(start, end == std::string_view::npos ? original.size() - start : end - start);
                auto directive  = line;
                if (const auto pos = directive.find_first_not_of(" \t\r"); pos != std::string_view::npos) {
                    directive.remove_prefix(pos);
                }
                if (directive.starts_with('#')) {
                    directive.remove_prefix(1);
                    if (const auto pos = directive.find_first_not_of(" \t"); pos != std::string_view::npos) {
                        directive.remove_prefix(pos);
                    }
                } else {
                    directive = {};
                }
                if (!(directive == "error" || directive.starts_with("error ") || directive.starts_with("error\t"))) {
                    discovery_source.append(line);
                }
                discovery_source.push_back('\n');
                if (end == std::string_view::npos) break;
                start = end + 1;
            }
            const auto discovered = run_preprocess(root_shader.path, discovery_source, discovery_defines);
            if (!discovered) return std::unexpected(discovered.error());
            active_root_imports = Shader::preprocess_slang(*discovered, root_shader.path).second;
        } else {
            active_root_imports = root_shader.imports;
        }

        auto dag_res = build_closure_dag(id, active_root_imports, shaders, data, false);
        if (!dag_res) return std::unexpected(dag_res.error());
        ClosureDag dag = std::move(*dag_res);

        for (std::size_t i = 1; i < dag.nodes.size(); ++i) {
            const auto& node_shader = shaders.at(dag.nodes[i]);
            if (auto ok = validate_defines_only(node_shader.specialization.defines(), root_shader.path, entry,
                                                ConfigError::AssetOrigin{node_shader.path});
                !ok) {
                return std::unexpected(ok.error());
            }
        }

        // M2 topological DAG merge on explicit defines across the active Slang closure.
        std::set<std::string> all_define_names;
        for (const auto node_id : dag.nodes) {
            for (const auto& [name, _] : shaders.at(node_id).specialization.defines()) all_define_names.insert(name);
        }
        for (const auto& [name, _] : pipeline_spec.defines()) all_define_names.insert(name);

        std::vector<std::pair<std::string, std::string>> explicit_defines;
        explicit_defines.reserve(all_define_names.size());
        std::set<std::string> imported_define_names;
        for (std::size_t i = 1; i < dag.nodes.size(); ++i) {
            for (const auto& [name, _] : shaders.at(dag.nodes[i]).specialization.defines()) {
                imported_define_names.insert(name);
            }
        }

        for (const auto& name : all_define_names) {
            std::vector<AssetContribution> contribs;
            for (std::size_t i = 0; i < dag.nodes.size(); ++i) {
                const auto& node_defs = shaders.at(dag.nodes[i]).specialization.defines();
                if (auto it = node_defs.find(name); it != node_defs.end()) {
                    contribs.push_back({i, &it->second});
                }
            }
            const ShaderSpecialization* pipe_val = nullptr;
            if (auto pit = pipeline_spec.defines().find(name); pit != pipeline_spec.defines().end()) {
                pipe_val = &pit->second;
            }
            auto merged = merge_m2_parameter(dag, shaders, contribs, pipe_val, root_shader.path, entry,
                                             [&]() -> ConfigError::Target { return ConfigError::DefineAt{name}; });
            if (!merged) return std::unexpected(merged.error());
            if (*merged) explicit_defines.emplace_back(name, std::string((*merged)->text()));
        }

        const bool has_slang_source =
            std::ranges::any_of(dag.nodes, [&](assets::AssetId<Shader> node_id) {
                return shaders.at(node_id).source.is_slang();
            });
        std::vector<std::pair<std::string, std::string>> sorted_defines = explicit_defines;
        if (has_slang_source && !global_defines.empty()) {
            std::map<std::string, std::string> combined(explicit_defines.begin(), explicit_defines.end());
            for (const auto& [name, val] : global_defines) {
                combined.try_emplace(name, std::string(val.text()));
            }
            sorted_defines.assign(combined.begin(), combined.end());
        }

        // Check source #define conflicts against imported library settings.
        if (root_shader.source.is_slang() && !imported_define_names.empty()) {
            std::vector<std::pair<std::string, std::string>> queries;
            for (const auto& [name, val] : sorted_defines) {
                if (imported_define_names.contains(name)) queries.emplace_back(name, val);
            }
            if (!queries.empty()) {
                constexpr std::string_view conflict_marker = "__epix_import_setting_conflict_";
                constexpr std::string_view bool_marker     = "__epix_import_bool_value_";
                std::string check_source                   = discovery_source;
                for (std::size_t i = 0; i < queries.size(); ++i) {
                    const auto& [qname, qval] = queries[i];
                    if (qval == "true" || qval == "false") {
                        check_source += "\n#ifdef " + qname + "\n" + std::string(bool_marker) + std::to_string(i) +
                                        "__ " + qname + " __epix_import_bool_end_" + std::to_string(i) + "__\n#endif\n";
                    } else {
                        check_source += "\n#ifdef " + qname + "\n#if " + qname + " != " + qval + "\n" +
                                        std::string(conflict_marker) + std::to_string(i) + "__\n#endif\n#endif\n";
                    }
                }
                const auto checked = run_preprocess(root_shader.path, check_source, sorted_defines);
                if (!checked) return std::unexpected(checked.error());
                for (std::size_t i = 0; i < queries.size(); ++i) {
                    const auto& [qname, qval] = queries[i];
                    const auto index          = std::to_string(i);
                    bool conflict =
                        checked->find(std::string(conflict_marker) + index + "__") != std::string::npos;
                    if (qval == "true" || qval == "false") {
                        const auto marker = std::string(bool_marker) + index + "__";
                        if (const auto begin = checked->find(marker); begin != std::string::npos) {
                            const auto start = begin + marker.size();
                            const auto end   = checked->find("__epix_import_bool_end_" + index + "__", start);
                            if (end != std::string::npos) {
                                auto token       = std::string_view(*checked).substr(start, end - start);
                                const auto first = token.find_first_not_of(" \t\r\n");
                                const auto last  = token.find_last_not_of(" \t\r\n");
                                if (first != std::string_view::npos) token = token.substr(first, last - first + 1);
                                conflict = token != qval;
                            }
                        }
                    }
                    if (conflict) {
                        return fail_compile(
                            Stage::Compose,
                            "Inconsistent shader definition '" + qname + "' in source or imported settings");
                    }
                }
            }
        }

        // Verify Decision D5: baked_defines fingerprint on every active SlangIr module
        // against explicit asset/pipeline defines (ambient global defines excluded).
        for (const auto node_id : dag.nodes) {
            const auto& node_shader = shaders.at(node_id);
            if (!node_shader.source.is_slang_ir()) continue;
            const auto& baked = std::get<Source::SlangIr>(node_shader.source.data).baked_defines;
            if (baked == explicit_defines) continue;

            std::map<std::string, std::string> baked_map(baked.begin(), baked.end());
            std::map<std::string, std::string> active_map(explicit_defines.begin(), explicit_defines.end());
            std::optional<std::string> diff_name;
            for (const auto& [k, v] : active_map) {
                auto it = baked_map.find(k);
                if (it == baked_map.end() || it->second != v) {
                    diff_name = k;
                    break;
                }
            }
            if (!diff_name) {
                for (const auto& [k, _] : baked_map) {
                    if (!active_map.contains(k)) {
                        diff_name = k;
                        break;
                    }
                }
            }
            ConfigError::Origin origin = ConfigError::AssetOrigin{node_shader.path};
            std::optional<ConfigError::Target> target;
            if (diff_name) {
                target = ConfigError::DefineAt{*diff_name};
                if (pipeline_spec.defines().contains(*diff_name)) {
                    origin = ConfigError::PipelineOrigin{};
                } else {
                    for (const auto src_id : dag.nodes) {
                        if (shaders.at(src_id).specialization.defines().contains(*diff_name)) {
                            origin = ConfigError::AssetOrigin{shaders.at(src_id).path};
                            break;
                        }
                    }
                }
            }
            return std::unexpected(make_config_error(
                root_shader.path, entry,
                ConfigError::UnsupportedConfiguration{
                    .target = std::move(target),
                    .origin = std::move(origin),
                    .detail = std::format("precompiled Slang IR module '{}' baked defines do not match effective defines",
                                          node_shader.path.string()),
                }));
        }

        const auto root_identity     = canonical_asset_path_string(root_shader.path);
        const auto defs_key          = defs_cache_key(sorted_defines);
        std::string root_preprocessed;
        if (root_shader.source.is_slang()) {
            try {
                root_preprocessed = vfs_.get_source(root_identity);
            } catch (const std::out_of_range&) {
                root_preprocessed = preprocess_slang_compile_source(root_shader.source.as_str(), root_shader.path);
            }
        }

        // Obtain or extract ClosureSchema for (id, defs_key).
        const ClosureSchema* schema_ptr = nullptr;
        std::optional<SessionBundle> warm_session;
        auto& root_schemas = closure_schema_cache_[id];
        if (auto sit = root_schemas.find(defs_key); sit != root_schemas.end()) {
            schema_ptr = &sit->second;
        } else {
            auto session_res = create_and_load_session(dag, root_shader, sorted_defines, defs_key, root_preprocessed,
                                                       shaders);
            if (!session_res) return std::unexpected(session_res.error());
            auto extracted = extract_closure_schema(dag, *session_res);
            schema_ptr     = &root_schemas.emplace(defs_key, std::move(extracted)).first->second;
            warm_session   = std::move(*session_res);
        }
        const ClosureSchema& schema = *schema_ptr;
        if (schema.reflection_failed) {
            return std::unexpected(make_config_error(root_shader.path, entry,
                                                     ConfigError::ReflectionUnavailable{schema.reflection_error}));
        }

        const auto& root_schema = schema.modules.at(id);
        if (root_schema.entries.empty()) {
            return fail_compile(Stage::NoEntryPoints,
                                "Slang shader has no entry points; use it as an imported library");
        }

        // Select active entries on root module (Decision D3).
        std::vector<std::size_t> active_entry_indices;
        if (!entry.empty()) {
            const bool qualified_request = entry.contains("::");
            std::optional<std::size_t> found_idx;
            for (std::size_t i = 0; i < root_schema.entries.size(); ++i) {
                if (root_schema.entries[i].qualified_name != entry) continue;
                if (found_idx.has_value()) {
                    return fail_compile(Stage::Specialize, "ambiguous Slang entry point: " + std::string(entry));
                }
                found_idx = i;
            }
            if (!found_idx.has_value()) {
                if (!qualified_request) {
                    const auto short_matches = std::ranges::count_if(
                        root_schema.entries, [entry](const EntrySchema& ep) { return ep.short_name() == entry; });
                    if (short_matches != 0) {
                        const auto prefix = short_matches > 1 ? "ambiguous Slang entry point: "
                                                              : "Slang entry point requires a qualified name: ";
                        return fail_compile(Stage::Specialize, std::string(prefix) + std::string(entry));
                    }
                }
                return fail_compile(Stage::Specialize, "unknown Slang entry point: " + std::string(entry));
            }
            active_entry_indices.push_back(*found_idx);
        } else {
            active_entry_indices.reserve(root_schema.entries.size());
            for (std::size_t i = 0; i < root_schema.entries.size(); ++i) active_entry_indices.push_back(i);
        }

        for (const auto node_id : dag.nodes) {
            if (schema.modules.at(node_id).has_existential_slots) {
                return std::unexpected(make_config_error(
                    root_shader.path, entry,
                    ConfigError::UnsupportedConfiguration{
                        .target = std::nullopt,
                        .origin = std::nullopt,
                        .detail = "existential shader parameters are not supported by ShaderSpecializations",
                    }));
            }
        }
        for (const auto ep_idx : active_entry_indices) {
            if (root_schema.entries[ep_idx].has_existential_slots) {
                return std::unexpected(make_config_error(
                    root_shader.path, entry,
                    ConfigError::UnsupportedConfiguration{
                        .target = std::nullopt,
                        .origin = std::nullopt,
                        .detail = "existential shader parameters are not supported by ShaderSpecializations",
                    }));
            }
        }

        // Accumulate validated assignments across assets in V and pipeline request.
        struct ModuleSlotKey {
            assets::AssetId<Shader> owner;
            std::size_t slot_idx;
            bool operator<(const ModuleSlotKey& o) const {
                return std::tie(owner, slot_idx) < std::tie(o.owner, o.slot_idx);
            }
        };
        struct EntrySlotKey {
            assets::AssetId<Shader> owner;
            std::string ep_name;
            std::size_t slot_idx;
            bool operator<(const EntrySlotKey& o) const {
                return std::tie(owner, ep_name, slot_idx) < std::tie(o.owner, o.ep_name, o.slot_idx);
            }
        };
        struct SlotBucket {
            std::vector<AssetContribution> contribs;
            const ShaderSpecialization* pipeline_override = nullptr;
        };
        std::map<ModuleSlotKey, SlotBucket> module_buckets;
        std::map<EntrySlotKey, SlotBucket> entry_buckets;
        std::map<std::string, SlotBucket> link_buckets;

        const auto process_config = [&](const ShaderSpecializations& cfg, const ConfigError::Origin& origin,
                                        std::optional<assets::AssetId<Shader>> asset_self,
                                        std::size_t asset_node_idx) -> std::expected<void, ShaderCacheError> {
            std::set<ModuleSlotKey> seen_module_slots;
            std::set<EntrySlotKey> seen_entry_slots;

            for (const auto& group : sorted_module_groups(cfg)) {
                if (!owner_in_closure(group.owner, id, &dag)) continue;
                std::expected<void, ShaderCacheError> step_res;
                for_each_sorted_param(*group.params, [&](std::string_view param, const ShaderSpecialization& val) {
                    if (!step_res) return;
                    const ConfigError::ModuleAt raw_target{.owner     = weak_owner_handle(group.owner),
                                                           .parameter = std::string(param)};
                    assets::AssetId<Shader> resolved_owner;
                    std::size_t slot_idx = 0;
                    Kind expected_kind   = Kind::Type;

                    resolved_owner = group.owner.has_value() ? group.owner->typed<Shader>()
                                                             : (asset_self.has_value() ? *asset_self : id);
                    const auto& slots = schema.modules.at(resolved_owner).module_slots;
                    const auto it     = std::ranges::find(slots, param, &SlotSchema::name);
                    if (it == slots.end()) {
                        step_res = std::unexpected(make_config_error(
                            root_shader.path, entry,
                            ConfigError::UnknownTarget{raw_target, origin, "module parameter not found"}));
                        return;
                    }
                    slot_idx      = static_cast<std::size_t>(std::distance(slots.begin(), it));
                    expected_kind = it->kind;

                    if (val.kind() != expected_kind) {
                        step_res = std::unexpected(make_config_error(
                            root_shader.path, entry,
                            ConfigError::WrongKind{raw_target, origin, expected_kind, val.kind()}));
                        return;
                    }
                    const ModuleSlotKey key{resolved_owner, slot_idx};
                    if (!seen_module_slots.insert(key).second) {
                        step_res = std::unexpected(make_config_error(
                            root_shader.path, entry,
                            ConfigError::DuplicateTarget{
                                ConfigError::ModuleAt{.owner     = assets::Handle<Shader>(resolved_owner),
                                                      .parameter = std::string(param)},
                                origin,
                                "multiple entries resolve to the same module slot",
                            }));
                        return;
                    }
                    auto& bucket = module_buckets[key];
                    if (asset_self.has_value()) bucket.contribs.push_back({asset_node_idx, &val});
                    else bucket.pipeline_override = &val;
                });
                if (!step_res) return step_res;
            }

            for (const auto& group : sorted_entry_groups(cfg)) {
                if (!owner_in_closure(group.owner, id, &dag)) continue;
                std::expected<void, ShaderCacheError> step_res;
                for_each_sorted_param(*group.params, [&](std::string_view param, const ShaderSpecialization& val) {
                    if (!step_res) return;
                    const ConfigError::EntryAt raw_target{
                        .owner     = weak_owner_handle(group.owner),
                        .entry     = group.name ? std::optional<std::string>(std::string(*group.name)) : std::nullopt,
                        .parameter = std::string(param),
                    };

                    assets::AssetId<Shader> target_owner;
                    std::string resolved_entry_name;
                    if (!group.name.has_value()) {
                        if (asset_self.has_value() || entry.empty() ||
                            (group.owner.has_value() && group.owner->typed<Shader>() != id)) {
                            step_res = std::unexpected(make_config_error(
                                root_shader.path, entry, ConfigError::InvalidEntryContext{raw_target, origin}));
                            return;
                        }
                        target_owner        = id;
                        resolved_entry_name = root_schema.entries[active_entry_indices.front()].qualified_name;
                    } else {
                        target_owner = group.owner.has_value() ? group.owner->typed<Shader>()
                                                               : (asset_self.has_value() ? *asset_self : id);
                        const auto& entries = schema.modules.at(target_owner).entries;
                        const auto ep_it    = std::ranges::find(entries, *group.name, &EntrySchema::qualified_name);
                        if (ep_it == entries.end()) {
                            if (!group.name->empty() && !group.name->contains("::")) {
                                const auto short_matches = std::ranges::count_if(
                                    entries, [&](const EntrySchema& ep) { return ep.short_name() == *group.name; });
                                if (short_matches > 1) {
                                    step_res = std::unexpected(make_config_error(
                                        root_shader.path, entry,
                                        ConfigError::AmbiguousTarget{raw_target, origin,
                                                                     "entry short name matches multiple qualified entries"}));
                                    return;
                                }
                                if (short_matches == 1) {
                                    step_res = std::unexpected(make_config_error(
                                        root_shader.path, entry,
                                        ConfigError::UnknownTarget{raw_target, origin,
                                                                   "entry requires its qualified name"}));
                                    return;
                                }
                            }
                            step_res = std::unexpected(make_config_error(
                                root_shader.path, entry,
                                ConfigError::UnknownTarget{raw_target, origin, "entry point not found"}));
                            return;
                        }
                        resolved_entry_name = ep_it->qualified_name;
                    }

                    const auto& entries = schema.modules.at(target_owner).entries;
                    const auto ep_it    = std::ranges::find(entries, resolved_entry_name, &EntrySchema::qualified_name);
                    const auto slot_it  = std::ranges::find(ep_it->slots, param, &SlotSchema::name);
                    if (slot_it == ep_it->slots.end()) {
                        step_res = std::unexpected(make_config_error(
                            root_shader.path, entry,
                            ConfigError::UnknownTarget{raw_target, origin, "entry parameter not found"}));
                        return;
                    }
                    const std::size_t slot_idx = static_cast<std::size_t>(std::distance(ep_it->slots.begin(), slot_it));
                    if (val.kind() != slot_it->kind) {
                        step_res = std::unexpected(make_config_error(
                            root_shader.path, entry,
                            ConfigError::WrongKind{raw_target, origin, slot_it->kind, val.kind()}));
                        return;
                    }
                    const EntrySlotKey key{target_owner, resolved_entry_name, slot_idx};
                    if (!seen_entry_slots.insert(key).second) {
                        step_res = std::unexpected(make_config_error(
                            root_shader.path, entry,
                            ConfigError::DuplicateTarget{
                                ConfigError::EntryAt{.owner     = assets::Handle<Shader>(target_owner),
                                                     .entry     = resolved_entry_name,
                                                     .parameter = std::string(param)},
                                origin,
                                "multiple entries resolve to the same entry slot",
                            }));
                        return;
                    }
                    auto& bucket = entry_buckets[key];
                    if (asset_self.has_value()) bucket.contribs.push_back({asset_node_idx, &val});
                    else bucket.pipeline_override = &val;
                });
                if (!step_res) return step_res;
            }

            std::expected<void, ShaderCacheError> link_res;
            for_each_sorted_param(cfg.links(), [&](std::string_view name, const ShaderSpecialization& val) {
                if (!link_res) return;
                const std::string name_str(name);
                const ConfigError::LinkAt raw_target{name_str};
                if (auto uit = schema.unsupported_externs.find(name_str); uit != schema.unsupported_externs.end()) {
                    link_res = std::unexpected(make_config_error(
                        root_shader.path, entry,
                        ConfigError::UnsupportedConfiguration{raw_target, origin, uit->second}));
                    return;
                }
                if (!schema.link_slots.contains(name_str)) {
                    if (!name.contains("::")) {
                        const auto short_matches = std::ranges::count_if(
                            schema.link_slots, [&](const auto& kv) { return kv.second.short_name == name; });
                        if (short_matches > 1) {
                            link_res = std::unexpected(make_config_error(
                                root_shader.path, entry,
                                ConfigError::AmbiguousTarget{
                                    raw_target, origin,
                                    "link constant short name matches multiple qualified declarations"}));
                            return;
                        }
                        if (short_matches == 1) {
                            link_res = std::unexpected(make_config_error(
                                root_shader.path, entry,
                                ConfigError::UnknownTarget{raw_target, origin,
                                                           "link constant requires its qualified name"}));
                            return;
                        }
                    }
                    link_res = std::unexpected(make_config_error(
                        root_shader.path, entry,
                        ConfigError::UnknownTarget{raw_target, origin,
                                                   "extern static const scalar not found in active shader closure"}));
                    return;
                }
                if (schema.exported_symbols.contains(name_str)) {
                    link_res = std::unexpected(make_config_error(
                        root_shader.path, entry,
                        ConfigError::UnsupportedConfiguration{
                            raw_target, origin,
                            "extern constant is already exported by a module in the shader closure"}));
                    return;
                }
                if (val.kind() != Kind::Value) {
                    link_res = std::unexpected(make_config_error(
                        root_shader.path, entry, ConfigError::WrongKind{raw_target, origin, Kind::Value, val.kind()}));
                    return;
                }
                auto& bucket = link_buckets[name_str];
                if (asset_self.has_value()) bucket.contribs.push_back({asset_node_idx, &val});
                else bucket.pipeline_override = &val;
            });
            return link_res;
        };

        for (std::size_t i = 0; i < dag.nodes.size(); ++i) {
            const auto node_id      = dag.nodes[i];
            const auto& node_shader = shaders.at(node_id);
            if (auto res = process_config(node_shader.specialization, ConfigError::AssetOrigin{node_shader.path},
                                          node_id, i);
                !res) {
                return std::unexpected(res.error());
            }
        }
        if (auto res = process_config(pipeline_spec, ConfigError::PipelineOrigin{}, std::nullopt, 0); !res) {
            return std::unexpected(res.error());
        }

        // Merge M2 for module slots, active entry slots, and links; check MissingParameter.
        std::vector<VariantKey::ModuleVariant> key_modules;
        std::vector<VariantKey::Arg> composite_module_args;

        for (const auto node_id : dag.nodes) {
            const auto& slots = schema.modules.at(node_id).module_slots;
            VariantKey::ModuleVariant mod_variant{.owner = node_id, .args = {}};
            mod_variant.args.reserve(slots.size());
            for (std::size_t slot_idx = 0; slot_idx < slots.size(); ++slot_idx) {
                const ModuleSlotKey k{node_id, slot_idx};
                const auto bit = module_buckets.find(k);
                const std::vector<AssetContribution> empty_contribs;
                auto merged = merge_m2_parameter(
                    dag, shaders, bit != module_buckets.end() ? bit->second.contribs : empty_contribs,
                    bit != module_buckets.end() ? bit->second.pipeline_override : nullptr, root_shader.path, entry,
                    [&]() -> ConfigError::Target {
                        return ConfigError::ModuleAt{.owner     = assets::Handle<Shader>(node_id),
                                                     .parameter = slots[slot_idx].name};
                    });
                if (!merged) return std::unexpected(merged.error());
                if (!*merged) {
                    return std::unexpected(make_config_error(
                        root_shader.path, entry,
                        ConfigError::MissingParameter{ConfigError::ModuleAt{
                            .owner = assets::Handle<Shader>(node_id), .parameter = slots[slot_idx].name}}));
                }
                VariantKey::Arg arg{(*merged)->kind(), std::string((*merged)->text())};
                composite_module_args.push_back(arg);
                mod_variant.args.push_back(std::move(arg));
            }
            if (!mod_variant.args.empty()) key_modules.push_back(std::move(mod_variant));
        }

        std::vector<VariantKey::EntryVariant> ordered_entries;
        const bool ordinary_entries = std::ranges::all_of(root_schema.entries, [](const EntrySchema& ep) {
            return ep.qualified_name == ep.short_name() && ep.slots.empty();
        });
        if (ordinary_entries) {
            ordered_entries.reserve(root_schema.entries.size());
            for (const auto& ep : root_schema.entries) {
                ordered_entries.push_back({ep.qualified_name, {}});
            }
        } else {
            ordered_entries.reserve(active_entry_indices.size());
            for (const auto ep_idx : active_entry_indices) {
                const auto& ep = root_schema.entries[ep_idx];
                VariantKey::EntryVariant ep_variant;
                ep_variant.name = ep.qualified_name;
                for (std::size_t slot_idx = 0; slot_idx < ep.slots.size(); ++slot_idx) {
                    const EntrySlotKey k{id, ep.qualified_name, slot_idx};
                    const auto bit = entry_buckets.find(k);
                    const std::vector<AssetContribution> empty_contribs;
                    auto merged = merge_m2_parameter(
                        dag, shaders, bit != entry_buckets.end() ? bit->second.contribs : empty_contribs,
                        bit != entry_buckets.end() ? bit->second.pipeline_override : nullptr, root_shader.path, entry,
                        [&]() -> ConfigError::Target {
                            return ConfigError::EntryAt{.owner     = assets::Handle<Shader>(id),
                                                        .entry     = ep.qualified_name,
                                                        .parameter = ep.slots[slot_idx].name};
                        });
                    if (!merged) return std::unexpected(merged.error());
                    if (!*merged) {
                        return std::unexpected(make_config_error(
                            root_shader.path, entry,
                            ConfigError::MissingParameter{ConfigError::EntryAt{.owner = assets::Handle<Shader>(id),
                                                                               .entry = ep.qualified_name,
                                                                               .parameter = ep.slots[slot_idx].name}}));
                    }
                    ep_variant.args.emplace_back((*merged)->kind(), std::string((*merged)->text()));
                }
                ordered_entries.push_back(std::move(ep_variant));
            }
        }

        std::vector<VariantKey::NamedText> key_links;
        std::vector<std::pair<LinkSlotSchema, std::string>> links_to_emit;
        {
            std::vector<std::string> link_names;
            link_names.reserve(schema.link_slots.size());
            for (const auto& [name, _] : schema.link_slots) link_names.push_back(name);
            std::sort(link_names.begin(), link_names.end());
            for (const auto& qname : link_names) {
                const auto& link_slot = schema.link_slots.at(qname);
                const auto bit        = link_buckets.find(qname);
                const std::vector<AssetContribution> empty_contribs;
                auto merged = merge_m2_parameter(
                    dag, shaders, bit != link_buckets.end() ? bit->second.contribs : empty_contribs,
                    bit != link_buckets.end() ? bit->second.pipeline_override : nullptr, root_shader.path, entry,
                    [&]() -> ConfigError::Target { return ConfigError::LinkAt{qname}; });
                if (!merged) return std::unexpected(merged.error());
                if (!*merged) {
                    if (!link_slot.has_default && !schema.exported_symbols.contains(qname)) {
                        return std::unexpected(make_config_error(
                            root_shader.path, entry, ConfigError::MissingParameter{ConfigError::LinkAt{qname}}));
                    }
                    continue;
                }
                const auto expr_text = std::string((*merged)->text());
                key_links.emplace_back(qname, expr_text);
                links_to_emit.emplace_back(link_slot, expr_text);
            }
        }

        VariantKey variant_key(sorted_defines, std::move(key_modules), ordered_entries, std::move(key_links));
        return ResolvedSlangPlan{
            .dag                   = std::move(dag),
            .sorted_defines        = std::move(sorted_defines),
            .defs_key              = std::move(defs_key),
            .root_preprocessed     = std::move(root_preprocessed),
            .variant_key           = std::move(variant_key),
            .composite_module_args = std::move(composite_module_args),
            .ordered_entries       = std::move(ordered_entries),
            .links_to_emit         = std::move(links_to_emit),
            .warm_session          = std::move(warm_session),
        };
    }

    std::expected<SlangTarget, ShaderCacheError> compile_plan(
        assets::AssetId<Shader> id,
        const Shader& root_shader,
        std::string_view entry,
        ResolvedSlangPlan& plan,
        const std::unordered_map<assets::AssetId<Shader>, Shader>& shaders) {
        using Kind = ShaderSpecialization::Kind;
        std::optional<SessionBundle> local_bundle;
        if (!plan.warm_session) {
            auto res = create_and_load_session(plan.dag, root_shader, plan.sorted_defines, plan.defs_key,
                                               plan.root_preprocessed, shaders);
            if (!res) return std::unexpected(res.error());
            local_bundle = std::move(*res);
        }
        SessionBundle& bundle = plan.warm_session ? *plan.warm_session : *local_bundle;
        slang::ISession& session = *bundle.session;

        Slang::ComPtr<slang::IBlob> diag;
        std::vector<slang::IComponentType*> module_components;
        module_components.reserve(plan.dag.nodes.size() + 1);
        for (const auto node_id : plan.dag.nodes) {
            auto* mod = bundle.module_by_id.at(node_id);
            if (!mod) {
                return std::unexpected(make_config_error(
                    root_shader.path, entry,
                    ConfigError::ReflectionUnavailable{"loaded Slang module handle missing from session"}));
            }
            module_components.push_back(mod);
        }

        slang::IModule* link_provider_mod = nullptr;
        if (!plan.links_to_emit.empty()) {
            std::string link_src;
            for (const auto& [slot, expr] : plan.links_to_emit) {
                for (const auto& ns : slot.namespace_parts) {
                    link_src += "namespace ";
                    link_src += ns;
                    link_src += " {\n";
                }
                link_src += "export static const ";
                link_src += slot.scalar_keyword;
                link_src += ' ';
                link_src += slot.short_name;
                link_src += " = ";
                link_src += expr;
                link_src += ";\n";
                for (std::size_t i = 0; i < slot.namespace_parts.size(); ++i) {
                    link_src += "}\n";
                }
            }
            link_provider_mod = session.loadModuleFromSourceString(
                "__epix_links_provider", "__epix_links_provider.slang", link_src.c_str(), diag.writeRef());
            if (!link_provider_mod) {
                return std::unexpected(ShaderCacheError::slang_error(
                    Stage::Specialize, format_diagnostics("Slang link specialization failed", diag.get())));
            }
            module_components.push_back(link_provider_mod);
        }

        Slang::ComPtr<slang::IComponentType> modules_composite;
        if (SLANG_FAILED(session.createCompositeComponentType(
                module_components.data(), static_cast<SlangInt>(module_components.size()),
                modules_composite.writeRef(), diag.writeRef()))) {
            return std::unexpected(
                ShaderCacheError::slang_error(Stage::Compose, format_diagnostics("Slang compose failed", diag.get())));
        }

        const auto resolve_type = [&](std::string_view type_name) -> slang::TypeReflection* {
            const std::string name_str(type_name);
            if (auto* layout = modules_composite->getLayout(0)) {
                if (auto* t = layout->findTypeByName(name_str.c_str())) return t;
            }
            for (auto* mod : module_components) {
                if (auto* layout = mod->getLayout(0)) {
                    if (auto* t = layout->findTypeByName(name_str.c_str())) return t;
                }
            }
            return nullptr;
        };

        slang::IComponentType* final_modules_component = modules_composite.get();
        Slang::ComPtr<slang::IComponentType> specialized_modules;
        if (!plan.composite_module_args.empty()) {
            if (modules_composite->getSpecializationParamCount() !=
                static_cast<SlangInt>(plan.composite_module_args.size())) {
                return std::unexpected(make_config_error(
                    root_shader.path, entry,
                    ConfigError::ReflectionUnavailable{"module specialization slot count mismatch"}));
            }
            std::vector<slang::SpecializationArg> mod_args;
            mod_args.reserve(plan.composite_module_args.size());
            for (const auto& [kind, text] : plan.composite_module_args) {
                if (kind == Kind::Type) {
                    auto* type = resolve_type(text);
                    if (!type) {
                        return std::unexpected(ShaderCacheError::slang_error(
                            Stage::Specialize, "Slang type not found in shader or its imports: " + text));
                    }
                    mod_args.push_back(slang::SpecializationArg::fromType(type));
                } else {
                    mod_args.push_back(slang::SpecializationArg::fromExpr(text.c_str()));
                }
            }
            if (SLANG_FAILED(modules_composite->specialize(mod_args.data(), static_cast<SlangInt>(mod_args.size()),
                                                           specialized_modules.writeRef(), diag.writeRef()))) {
                return std::unexpected(ShaderCacheError::slang_error(
                    Stage::Specialize, format_diagnostics("Slang module specialization failed", diag.get())));
            }
            final_modules_component = specialized_modules.get();
        }

        // Index root module's IEntryPoint components by qualified declaration name.
        std::unordered_map<slang::FunctionReflection*, std::string> root_decl_names;
        index_entry_decl_names(bundle.root_module->getModuleReflection(), {}, root_decl_names);
        std::unordered_map<std::string, Slang::ComPtr<slang::IEntryPoint>> root_ep_by_name;
        const SlangInt ep_count = bundle.root_module->getDefinedEntryPointCount();
        for (SlangInt i = 0; i < ep_count; ++i) {
            Slang::ComPtr<slang::IEntryPoint> ep;
            if (SLANG_FAILED(bundle.root_module->getDefinedEntryPoint(i, ep.writeRef())) || !ep) {
                return std::unexpected(
                    ShaderCacheError::slang_error(Stage::Compose, "could not obtain Slang entry point"));
            }
            const auto found = root_decl_names.find(ep->getFunctionReflection());
            if (found == root_decl_names.end()) {
                return std::unexpected(ShaderCacheError::slang_error(
                    Stage::Compose, "could not identify the Slang entry point declaration"));
            }
            root_ep_by_name.try_emplace(found->second, std::move(ep));
        }

        std::vector<slang::IComponentType*> program_components{final_modules_component};
        std::vector<Slang::ComPtr<slang::IComponentType>> owned_entry_components;
        owned_entry_components.reserve(plan.ordered_entries.size() * 2);

        for (const auto& ep_variant : plan.ordered_entries) {
            auto ep_it = root_ep_by_name.find(ep_variant.name);
            if (ep_it == root_ep_by_name.end()) {
                return std::unexpected(ShaderCacheError::slang_error(
                    Stage::Compose, "could not obtain Slang entry point '" + ep_variant.name + "'"));
            }
            slang::IComponentType* ep_comp = ep_it->second.get();
            // Specialize BEFORE renaming (RenamedEntryPointComponentType exposes 0 specialization slots).
            if (!ep_variant.args.empty()) {
                std::vector<slang::SpecializationArg> ep_args;
                ep_args.reserve(ep_variant.args.size());
                for (const auto& [kind, text] : ep_variant.args) {
                    if (kind == Kind::Type) {
                        auto* type = resolve_type(text);
                        if (!type) {
                            return std::unexpected(ShaderCacheError::slang_error(
                                Stage::Specialize, "Slang type not found in shader or its imports: " + text));
                        }
                        ep_args.push_back(slang::SpecializationArg::fromType(type));
                    } else {
                        ep_args.push_back(slang::SpecializationArg::fromExpr(text.c_str()));
                    }
                }
                auto& spec_ep = owned_entry_components.emplace_back();
                if (SLANG_FAILED(ep_comp->specialize(ep_args.data(), static_cast<SlangInt>(ep_args.size()),
                                                     spec_ep.writeRef(), diag.writeRef()))) {
                    return std::unexpected(ShaderCacheError::slang_error(
                        Stage::Specialize,
                        format_diagnostics("Slang entry point specialization failed: " + ep_variant.name, diag.get())));
                }
                ep_comp = spec_ep.get();
            }

            const auto sep = ep_variant.name.rfind("::");
            const auto short_name =
                sep == std::string::npos ? std::string_view(ep_variant.name) : std::string_view(ep_variant.name).substr(sep + 2);
            if (short_name != ep_variant.name) {
                auto& renamed_ep = owned_entry_components.emplace_back();
                if (SLANG_FAILED(ep_comp->renameEntryPoint(ep_variant.name.c_str(), renamed_ep.writeRef())) ||
                    !renamed_ep) {
                    return std::unexpected(ShaderCacheError::slang_error(
                        Stage::Compose, "could not rename Slang entry point to '" + ep_variant.name + "'"));
                }
                ep_comp = renamed_ep.get();
            }
            program_components.push_back(ep_comp);
        }

        Slang::ComPtr<slang::IComponentType> composed;
        if (SLANG_FAILED(session.createCompositeComponentType(
                program_components.data(), static_cast<SlangInt>(program_components.size()),
                composed.writeRef(), diag.writeRef()))) {
            return std::unexpected(
                ShaderCacheError::slang_error(Stage::Compose, format_diagnostics("Slang compose failed", diag.get())));
        }
        Slang::ComPtr<slang::IComponentType> linked;
        if (SLANG_FAILED(composed->link(linked.writeRef(), diag.writeRef()))) {
            return std::unexpected(
                ShaderCacheError::slang_error(Stage::Link, format_diagnostics("Slang link failed", diag.get())));
        }
        Slang::ComPtr<slang::IBlob> spirv;
        if (SLANG_FAILED(linked->getTargetCode(0, spirv.writeRef(), diag.writeRef()))) {
            return std::unexpected(ShaderCacheError::slang_error(
                Stage::CodeGeneration, format_diagnostics("Slang code generation failed", diag.get())));
        }
        const auto* bytes = static_cast<const std::uint8_t*>(spirv->getBufferPointer());
        return SlangTarget{{bytes, bytes + spirv->getBufferSize()}, ShaderInterface::reflect(*linked.get())};
    }

   private:
    std::unordered_map<std::string, std::unordered_map<std::string, Slang::ComPtr<ISlangBlob>>> module_ir_cache_;
    std::unordered_map<assets::AssetId<Shader>, std::unordered_map<std::string, ClosureSchema>> closure_schema_cache_;
    SlangVFS vfs_;

    static std::string defs_cache_key(const std::vector<std::pair<std::string, std::string>>& sorted_defines) {
        std::string key;
        for (const auto& [name, val] : sorted_defines) {
            if (!key.empty()) key += '|';
            key += std::to_string(name.size());
            key += ':';
            key += name;
            key += '=';
            key += std::to_string(val.size());
            key += ':';
            key += val;
        }
        return key;
    }

    std::expected<std::string, ShaderCacheError> run_preprocess(
        const assets::AssetPath& shader_path,
        const std::string& source,
        const std::vector<std::pair<std::string, std::string>>& defines) {
        const auto fail = [](std::string message) {
            return std::unexpected(ShaderCacheError::slang_error(Stage::Compose, std::move(message)));
        };
        SlangPreprocessorOutput output;
        Slang::ComPtr<slang::ICompileRequest> request;
        if (SLANG_FAILED(global_session->createCompileRequest(request.writeRef()))) {
            return fail("Failed to create import-discovery request");
        }
        request->setFileSystem(&vfs_);
        request->setWriter(SLANG_WRITER_CHANNEL_STD_OUTPUT, &output);
        const char* args[] = {"-E"};
        if (SLANG_FAILED(request->processCommandLineArguments(args, 1))) {
            return fail("Failed to configure import-discovery preprocessing");
        }
        for (const auto& [name, val] : defines) request->addPreprocessorDefine(name.c_str(), val.c_str());
        const auto unit = request->addTranslationUnit(SLANG_SOURCE_LANGUAGE_SLANG, "import_discovery");
        const auto path = canonical_asset_path_string(shader_path);
        request->addTranslationUnitSourceString(unit, path.c_str(), source.c_str());
        if (SLANG_FAILED(request->compile())) {
            const auto diagnostic = request->getDiagnosticOutput();
            return fail(std::string("Shader preprocessing failed: ") + (diagnostic ? diagnostic : ""));
        }
        return output.source;
    }

    std::expected<SessionBundle, ShaderCacheError> create_and_load_session(
        const ClosureDag& dag,
        const Shader& root_shader,
        const std::vector<std::pair<std::string, std::string>>& sorted_defines,
        const std::string& defs_key,
        const std::string& root_preprocessed,
        const std::unordered_map<assets::AssetId<Shader>, Shader>& shaders) {
        const auto root_id   = dag.nodes.front();
        const auto root_path = canonical_asset_path_string(root_shader.path);

        std::vector<slang::PreprocessorMacroDesc> macros;
        macros.reserve(sorted_defines.size());
        for (const auto& [name, val] : sorted_defines) macros.push_back({name.c_str(), val.c_str()});

        slang::TargetDesc target_desc = {};
        target_desc.format            = SLANG_SPIRV;

        const char* search_paths[]                     = {""};
        slang::CompilerOptionEntry compiler_options[1] = {};
        compiler_options[0].name                       = slang::CompilerOptionName::VulkanUseEntryPointName;
        compiler_options[0].value.kind                 = slang::CompilerOptionValueKind::Int;
        compiler_options[0].value.intValue0            = 1;

        slang::SessionDesc session_desc       = {};
        session_desc.targets                  = &target_desc;
        session_desc.targetCount              = 1;
        session_desc.defaultMatrixLayoutMode  = SLANG_MATRIX_LAYOUT_COLUMN_MAJOR;
        session_desc.searchPaths              = search_paths;
        session_desc.searchPathCount          = 1;
        session_desc.preprocessorMacros       = macros.empty() ? nullptr : macros.data();
        session_desc.preprocessorMacroCount   = static_cast<SlangInt>(macros.size());
        session_desc.compilerOptionEntries    = compiler_options;
        session_desc.compilerOptionEntryCount = 1;
        session_desc.fileSystem               = &vfs_;

        SessionBundle bundle;
        if (SLANG_FAILED(global_session->createSession(session_desc, bundle.session.writeRef()))) {
            return std::unexpected(
                ShaderCacheError::slang_error(Stage::SessionCreation, "Failed to create Slang session"));
        }

        // Preload active closure dependencies in post-order (leaves before parents), skipping root.
        for (const auto dep_id : dag.postorder) {
            if (dep_id == root_id) continue;
            const auto& dep = shaders.at(dep_id);
            if (!dep.source.is_slang() && !dep.source.is_slang_ir()) continue;

            const auto identity    = canonical_asset_path_string(dep.path);
            const auto import_name = dep.import_path.is_custom()
                                         ? canonical_asset_path_string(shader_custom_path(dep.import_path.as_custom_path()))
                                         : canonical_asset_path_string(dep.import_path.as_asset_path());
            if (dep.source.is_slang_ir()) {
                const auto& ir_bytes = std::get<Source::SlangIr>(dep.source.data).bytes;
                Slang::ComPtr<ISlangBlob> ir_blob;
                ir_blob.attach(slang_createBlob(ir_bytes.data(), ir_bytes.size()));
                Slang::ComPtr<slang::IBlob> diag;
                auto* loaded = bundle.session->loadModuleFromIRBlob(import_name.c_str(), identity.c_str(),
                                                                    ir_blob.get(), diag.writeRef());
                if (loaded) bundle.module_by_id.try_emplace(dep_id, loaded);
                continue;
            }

            auto outer_it = module_ir_cache_.find(identity);
            if (outer_it == module_ir_cache_.end()) continue;
            auto inner_it = outer_it->second.find(defs_key);
            if (inner_it == outer_it->second.end()) continue;
            Slang::ComPtr<slang::IBlob> diag;
            auto* loaded = bundle.session->loadModuleFromIRBlob(import_name.c_str(), identity.c_str(),
                                                                inner_it->second.get(), diag.writeRef());
            if (!loaded) {
                spdlog::debug("[shader.cache] Cached IR blob stale for '{}', evicting.", identity);
                outer_it->second.erase(inner_it);
                if (outer_it->second.empty()) module_ir_cache_.erase(outer_it);
            } else {
                bundle.module_by_id.try_emplace(dep_id, loaded);
            }
        }

        Slang::ComPtr<slang::IBlob> diagnostics;
        if (root_shader.source.is_slang()) {
            bundle.root_module = bundle.session->loadModuleFromSourceString(
                "shader", root_path.c_str(), root_preprocessed.c_str(), diagnostics.writeRef());
            if (!bundle.root_module) {
                return std::unexpected(ShaderCacheError::slang_error(
                    Stage::ModuleLoad, format_diagnostics("Slang compilation failed", diagnostics.get())));
            }
        } else {
            const auto& ir_bytes = std::get<Source::SlangIr>(root_shader.source.data).bytes;
            Slang::ComPtr<ISlangBlob> ir_blob;
            ir_blob.attach(slang_createBlob(ir_bytes.data(), ir_bytes.size()));
            bundle.root_module = bundle.session->loadModuleFromIRBlob(
                root_path.c_str(), root_path.c_str(), ir_blob.get(), diagnostics.writeRef());
            if (!bundle.root_module) {
                return std::unexpected(ShaderCacheError::slang_error(
                    Stage::ModuleLoad, format_diagnostics("Slang IR root load failed", diagnostics.get())));
            }
        }
        bundle.module_by_id.insert_or_assign(root_id, bundle.root_module);

        cache_loaded_modules(bundle.session.get(), defs_key, root_path);

        // Map any remaining dependency modules loaded transitively from VFS.
        std::unordered_map<std::string, slang::IModule*> by_uid;
        const SlangInt loaded_count = bundle.session->getLoadedModuleCount();
        for (SlangInt i = 0; i < loaded_count; ++i) {
            if (auto* lm = bundle.session->getLoadedModule(i)) {
                if (const char* uid = lm->getUniqueIdentity()) by_uid.try_emplace(uid, lm);
                if (const char* nm = lm->getName()) by_uid.try_emplace(nm, lm);
            }
        }
        for (const auto node_id : dag.nodes) {
            if (bundle.module_by_id.contains(node_id)) continue;
            const auto& dep = shaders.at(node_id);
            const auto uid  = canonical_asset_path_string(dep.path);
            slang::IModule* matched = nullptr;
            if (auto it = by_uid.find(uid); it != by_uid.end()) matched = it->second;
            else {
                const auto imp_name = dep.import_path.is_custom()
                                          ? canonical_asset_path_string(shader_custom_path(dep.import_path.as_custom_path()))
                                          : canonical_asset_path_string(dep.import_path.as_asset_path());
                if (auto it2 = by_uid.find(imp_name); it2 != by_uid.end()) matched = it2->second;
            }
            bundle.module_by_id.try_emplace(node_id, matched);
        }

        return bundle;
    }

    static std::string_view scalar_type_keyword(slang::TypeReflection::ScalarType scalar) {
        using ST = slang::TypeReflection::ScalarType;
        switch (scalar) {
            case ST::Bool: return "bool";
            case ST::Int8: return "int8_t";
            case ST::UInt8: return "uint8_t";
            case ST::Int16: return "int16_t";
            case ST::UInt16: return "uint16_t";
            case ST::Int32: return "int";
            case ST::UInt32: return "uint";
            case ST::Int64: return "int64_t";
            case ST::UInt64: return "uint64_t";
            case ST::Float16: return "half";
            case ST::Float32: return "float";
            case ST::Float64: return "double";
            case ST::IntPtr: return "intptr_t";
            case ST::UIntPtr: return "uintptr_t";
            default: return {};
        }
    }

    static bool decl_has_modifier(slang::DeclReflection* decl, slang::Modifier::ID mod_id) {
        if (!decl) return false;
        if (decl->findModifier(mod_id) != nullptr) return true;
        if (decl->getKind() == slang::DeclReflection::Kind::Variable) {
            if (auto* var = decl->asVariable(); var && var->findModifier(mod_id) != nullptr) return true;
        }
        return false;
    }

    static std::string join_namespace(const std::vector<std::string>& parts, std::string_view leaf) {
        std::string out;
        for (const auto& p : parts) {
            out += p;
            out += "::";
        }
        out += leaf;
        return out;
    }

    static void collect_link_decls(slang::DeclReflection* decl,
                                   std::vector<std::string>& ns_parts,
                                   bool in_struct,
                                   ClosureSchema& schema) {
        if (!decl) return;
        using Kind = slang::DeclReflection::Kind;
        const auto dkind = decl->getKind();
        if (dkind == Kind::Module) {
            for (unsigned i = 0; i < decl->getChildrenCount(); ++i) {
                collect_link_decls(decl->getChild(i), ns_parts, in_struct, schema);
            }
            return;
        }
        if (dkind == Kind::Namespace) {
            const char* ns_name = decl->getName();
            const bool pushed   = ns_name && *ns_name;
            if (pushed) ns_parts.emplace_back(ns_name);
            for (unsigned i = 0; i < decl->getChildrenCount(); ++i) {
                collect_link_decls(decl->getChild(i), ns_parts, in_struct, schema);
            }
            if (pushed) ns_parts.pop_back();
            return;
        }
        if (dkind == Kind::Struct) {
            if (const char* nm = decl->getName(); nm && *nm) {
                const auto qname = join_namespace(ns_parts, nm);
                if (!in_struct && decl_has_modifier(decl, slang::Modifier::Extern)) {
                    schema.unsupported_externs.try_emplace(
                        qname, "extern type declarations are not supported by ShaderSpecializations::links");
                }
                if (!in_struct && decl_has_modifier(decl, slang::Modifier::Export)) {
                    schema.exported_symbols.insert(qname);
                }
            }
            for (unsigned i = 0; i < decl->getChildrenCount(); ++i) {
                collect_link_decls(decl->getChild(i), ns_parts, true, schema);
            }
            return;
        }

        slang::DeclReflection* inner = nullptr;
        if (dkind == Kind::Generic) {
            if (auto* gen = decl->asGeneric()) inner = gen->getInnerDecl();
        }
        const char* raw_name = decl->getName();
        if ((!raw_name || !*raw_name) && inner) raw_name = inner->getName();
        if (!raw_name || !*raw_name) return;

        const std::string qname = join_namespace(ns_parts, raw_name);
        const bool is_extern    = decl_has_modifier(decl, slang::Modifier::Extern) ||
                                  (inner && decl_has_modifier(inner, slang::Modifier::Extern));
        const bool is_export    = decl_has_modifier(decl, slang::Modifier::Export) ||
                                  (inner && decl_has_modifier(inner, slang::Modifier::Export));
        if (!in_struct && is_export) schema.exported_symbols.insert(qname);
        if (!is_extern) return;

        if (in_struct || dkind != Kind::Variable) {
            schema.unsupported_externs.try_emplace(
                qname, "links only support scalar extern static const variables");
            return;
        }
        auto* var = decl->asVariable();
        if (!var || !decl_has_modifier(decl, slang::Modifier::Static) ||
            !decl_has_modifier(decl, slang::Modifier::Const)) {
            schema.unsupported_externs.try_emplace(
                qname, "extern link variable must be declared static const");
            return;
        }
        auto* type = var->getType();
        if (!type || type->getKind() != slang::TypeReflection::Kind::Scalar) {
            schema.unsupported_externs.try_emplace(
                qname, "links only support scalar extern static const variables");
            return;
        }
        const auto kw = scalar_type_keyword(type->getScalarType());
        if (kw.empty()) {
            schema.unsupported_externs.try_emplace(
                qname, "unsupported scalar type on extern static const variable");
            return;
        }
        if (schema.unsupported_externs.contains(qname)) return;
        if (auto it = schema.link_slots.find(qname); it != schema.link_slots.end()) {
            if (it->second.scalar_keyword != kw) {
                schema.link_slots.erase(it);
                schema.unsupported_externs.try_emplace(
                    qname, "conflicting scalar types across extern static const declarations");
            } else {
                it->second.has_default = it->second.has_default || var->hasDefaultValue();
            }
            return;
        }
        schema.link_slots.emplace(qname, LinkSlotSchema{
                                             .qualified_name  = qname,
                                             .namespace_parts = ns_parts,
                                             .short_name      = raw_name,
                                             .scalar_keyword  = std::string(kw),
                                             .has_default     = var->hasDefaultValue(),
                                         });
    }

    static void index_entry_decl_names(slang::DeclReflection* decl,
                                       std::string prefix,
                                       std::unordered_map<slang::FunctionReflection*, std::string>& names) {
        if (!decl) return;
        using Kind = slang::DeclReflection::Kind;
        switch (decl->getKind()) {
            case Kind::Func:
                if (auto* function = decl->asFunction(); function && decl->getName()) {
                    names.try_emplace(function, prefix + decl->getName());
                }
                return;
            case Kind::Generic:
                if (auto* generic = decl->asGeneric()) {
                    index_entry_decl_names(generic->getInnerDecl(), std::move(prefix), names);
                }
                return;
            case Kind::Namespace:
            case Kind::Struct:
                if (const auto* name = decl->getName()) prefix += std::string(name) + "::";
                break;
            default: break;
        }
        for (unsigned i = 0; i < decl->getChildrenCount(); ++i) {
            index_entry_decl_names(decl->getChild(i), prefix, names);
        }
    }

    static ClosureSchema extract_closure_schema(const ClosureDag& dag, const SessionBundle& bundle) {
        ClosureSchema schema;
        for (const auto node_id : dag.nodes) {
            auto* mod = bundle.module_by_id.at(node_id);
            if (!mod) {
                schema.reflection_failed = true;
                schema.reflection_error  = "failed to obtain loaded Slang module reflection";
                return schema;
            }
            ModuleSchema mod_schema;
            const SlangInt mod_param_count = mod->getSpecializationParamCount();
            if (mod_param_count > 0) {
                auto* layout = mod->getLayout(0);
                if (!layout || layout->getTypeParameterCount() != static_cast<unsigned>(mod_param_count)) {
                    schema.reflection_failed = true;
                    schema.reflection_error  = "cannot enumerate Slang module specialization slots";
                    return schema;
                }
                for (unsigned j = 0; j < static_cast<unsigned>(mod_param_count); ++j) {
                    auto* tp         = layout->getTypeParameterByIndex(j);
                    const char* name = tp ? tp->getName() : nullptr;
                    if (!name || *name == '\0') {
                        mod_schema.has_existential_slots = true;
                        continue;
                    }
                    mod_schema.module_slots.push_back({name, ShaderSpecialization::Kind::Type});
                }
            }

            std::unordered_map<slang::FunctionReflection*, std::string> decl_names;
            index_entry_decl_names(mod->getModuleReflection(), {}, decl_names);
            const SlangInt ep_count = mod->getDefinedEntryPointCount();
            for (SlangInt i = 0; i < ep_count; ++i) {
                Slang::ComPtr<slang::IEntryPoint> ep;
                if (SLANG_FAILED(mod->getDefinedEntryPoint(i, ep.writeRef())) || !ep) {
                    schema.reflection_failed = true;
                    schema.reflection_error  = "could not obtain Slang entry point";
                    return schema;
                }
                const auto found = decl_names.find(ep->getFunctionReflection());
                if (found == decl_names.end()) {
                    schema.reflection_failed = true;
                    schema.reflection_error  = "could not identify the Slang entry point declaration";
                    return schema;
                }

                EntrySchema ep_schema;
                ep_schema.qualified_name      = found->second;
                const SlangInt ep_param_count = ep->getSpecializationParamCount();
                if (ep_param_count > 0) {
                    auto* layout = ep->getLayout(0);
                    if (!layout || layout->getTypeParameterCount() != static_cast<unsigned>(ep_param_count)) {
                        schema.reflection_failed = true;
                        schema.reflection_error  = "cannot enumerate Slang entry point specialization slots";
                        return schema;
                    }
                    std::unordered_map<std::string, ShaderSpecialization::Kind> kind_by_name;
                    if (auto* fn = ep->getFunctionReflection()) {
                        for (auto* gen = fn->getGenericContainer(); gen; gen = gen->getOuterGenericContainer()) {
                            for (unsigned k = 0; k < gen->getTypeParameterCount(); ++k) {
                                if (auto* tp = gen->getTypeParameter(k); tp && tp->getName()) {
                                    kind_by_name.try_emplace(tp->getName(), ShaderSpecialization::Kind::Type);
                                }
                            }
                            for (unsigned k = 0; k < gen->getValueParameterCount(); ++k) {
                                if (auto* vp = gen->getValueParameter(k); vp && vp->getName()) {
                                    kind_by_name.try_emplace(vp->getName(), ShaderSpecialization::Kind::Value);
                                }
                            }
                        }
                    }
                    for (unsigned j = 0; j < static_cast<unsigned>(ep_param_count); ++j) {
                        auto* tp         = layout->getTypeParameterByIndex(j);
                        const char* name = tp ? tp->getName() : nullptr;
                        if (!name || *name == '\0') {
                            ep_schema.has_existential_slots = true;
                            continue;
                        }
                        auto kit = kind_by_name.find(name);
                        if (kit == kind_by_name.end()) {
                            ep_schema.has_existential_slots = true;
                            continue;
                        }
                        ep_schema.slots.push_back({name, kit->second});
                    }
                }
                mod_schema.entries.push_back(std::move(ep_schema));
            }
            schema.modules.emplace(node_id, std::move(mod_schema));

            std::vector<std::string> ns_parts;
            collect_link_decls(mod->getModuleReflection(), ns_parts, false, schema);
        }
        return schema;
    }

    // After compilation, serialize any newly loaded dependency modules and
    // store them in module_ir_cache_ for future sessions.
    void cache_loaded_modules(slang::ISession* session, const std::string& defs_key, const std::string& root_identity) {
        SlangInt count = session->getLoadedModuleCount();
        for (SlangInt i = 0; i < count; ++i) {
            auto* loaded_mod = session->getLoadedModule(i);
            if (!loaded_mod) continue;
            const char* uid = loaded_mod->getUniqueIdentity();
            if (!uid) continue;
            std::string identity(uid);
            // Skip root module — it varies by preprocessor macros and is already
            // cached at the ShaderData::processed_shaders level.
            if (identity == root_identity) continue;
            if (module_ir_cache_[identity].contains(defs_key)) continue;

            Slang::ComPtr<ISlangBlob> blob;
            if (SLANG_SUCCEEDED(loaded_mod->serialize(blob.writeRef())) && blob) {
                spdlog::trace("[shader.cache] Cached serialized IR for '{}' (defs='{}').", identity, defs_key);
                module_ir_cache_[identity].emplace(defs_key, std::move(blob));
            }
        }
    }
};

VariantKey::VariantKey(std::vector<NamedText> defines,
                       std::vector<ModuleVariant> modules,
                       std::vector<EntryVariant> active_entries,
                       std::vector<NamedText> links)
    : defines_(std::move(defines)),
      modules_(std::move(modules)),
      active_entries_(std::move(active_entries)),
      links_(std::move(links)) {
    sort_and_dedup_keep_last(defines_, &NamedText::first);
    std::erase_if(modules_, [](const ModuleVariant& m) { return m.args.empty(); });
    sort_and_dedup_keep_last(modules_, &ModuleVariant::owner);
    sort_and_dedup_keep_last(active_entries_, &EntryVariant::name);
    sort_and_dedup_keep_last(links_, &NamedText::first);
}

std::size_t VariantHash::operator()(const VariantKey& key) const noexcept {
    std::size_t hash = 0;
    auto add         = [&](std::size_t value) { hash ^= value + 0x9e3779b9 + (hash << 6) + (hash >> 2); };
    auto add_str     = [&](std::string_view s) { add(std::hash<std::string_view>{}(s)); };
    auto add_args    = [&](const std::vector<VariantKey::Arg>& args) {
        add(args.size());
        for (const auto& [kind, text] : args) {
            add(static_cast<std::size_t>(kind));
            add_str(text);
        }
    };
    add(key.defines().size());
    for (const auto& [name, text] : key.defines()) {
        add_str(name);
        add_str(text);
    }
    add(key.modules().size());
    for (const auto& mod : key.modules()) {
        add(std::hash<assets::AssetId<Shader>>{}(mod.owner));
        add_args(mod.args);
    }
    add(key.active_entries().size());
    for (const auto& ep : key.active_entries()) {
        add_str(ep.name);
        add_args(ep.args);
    }
    add(key.links().size());
    for (const auto& [name, text] : key.links()) {
        add_str(name);
        add_str(text);
    }
    return hash;
}

ShaderCache::ShaderCache(wgpu::Device device, LoadModuleFn load_module)
    : device_(std::move(device)), load_module_(std::move(load_module)), slang_(std::make_shared<SlangCompiler>()) {}

void ShaderCache::set_global_defines(ShaderSpecializations::Parameters defines) {
    if (global_defines_ == defines) return;
    global_defines_ = std::move(defines);
    for (auto& [_, shader_data] : data_) {
        shader_data.processed_shaders.clear();
    }
    slang_->clear_caches();
}

std::expected<void, ShaderCacheError> ShaderCache::add_import_to_composer(
    ShaderComposer& composer,
    const std::unordered_map<assets::AssetId<Shader>, ShaderData>& data,
    const std::unordered_map<assets::AssetId<Shader>, Shader>& shaders,
    assets::AssetId<Shader> shader_id,
    const ShaderImport& import_ref) {
    const std::string module_name = import_ref.module_name();
    auto missing_import           = [&]() {
        if (auto shader_it = shaders.find(shader_id); shader_it != shaders.end()) {
            return resolve_import_key(shader_it->second, import_ref);
        }
        return import_ref;
    };

    if (composer.contains_module(module_name)) return {};

    auto data_it = data.find(shader_id);
    if (data_it == data.end()) return std::unexpected(ShaderCacheError::import_not_available({missing_import()}));

    auto provider_it = data_it->second.resolved_imports.find(import_ref);
    if (provider_it == data_it->second.resolved_imports.end()) {
        return std::unexpected(ShaderCacheError::import_not_available({missing_import()}));
    }

    auto sit = shaders.find(provider_it->second);
    if (sit == shaders.end()) return std::unexpected(ShaderCacheError::import_not_available({missing_import()}));
    const Shader& shader = sit->second;

    for (const auto& dep : shader.imports) {
        if (auto res = add_import_to_composer(composer, data, shaders, provider_it->second, dep); !res)
            return std::unexpected(res.error());
    }

    if (auto res = composer.add_module(module_name, shader.source.as_str(), shader.specialization.defines()); !res)
        return std::unexpected(ShaderCacheError::process_error(std::move(res.error())));

    spdlog::trace("[shader.cache] Added module '{}' to composer.", module_name);
    return {};
}

std::vector<CachedPipelineId> ShaderCache::clear(assets::AssetId<Shader> id) {
    std::unordered_set<CachedPipelineId> affected;

    std::queue<assets::AssetId<Shader>> work;
    work.push(id);
    std::unordered_set<assets::AssetId<Shader>> visited;

    while (!work.empty()) {
        auto cur = work.front();
        work.pop();
        if (!visited.insert(cur).second) continue;

        auto dit = data_.find(cur);
        if (dit != data_.end()) {
            affected.insert(dit->second.pipelines.begin(), dit->second.pipelines.end());
            dit->second.processed_shaders.clear();
            for (auto dep_id : dit->second.dependents) work.push(dep_id);
        }

        auto sit = shaders_.find(cur);
        if (sit != shaders_.end()) {
            // Serialized modules contain their dependencies' IR. Retire every
            // affected ancestor, while retaining its unchanged VFS source.
            slang_->invalidate_ir(cur, sit->second.path);
            for (const auto& visible_name : visible_imports(sit->second)) {
                composer_.remove_module(visible_name.module_name());
            }
        }
    }

    return {affected.begin(), affected.end()};
}

std::expected<CompiledShader, ShaderCacheError> ShaderCache::get(
    CachedPipelineId requester,
    assets::AssetId<Shader> id,
    const ShaderSpecializations& specialization,
    std::string_view entry) {
    auto sit = shaders_.find(id);
    if (sit == shaders_.end()) return std::unexpected(ShaderCacheError::not_loaded(id));
    const Shader& shader = sit->second;

    auto& shader_data = data_[id];
    shader_data.pipelines.insert(requester);

    auto missing_imports = missing_imports_for_shader(shaders_, data_, id);
    if (!missing_imports.empty()) {
        return std::unexpected(ShaderCacheError::import_not_available(std::move(missing_imports)));
    }

    if (shader.source.is_slang_ir() && shader.path.path.extension() == ".slang-module") {
        return std::unexpected(ShaderCacheError::slang_error(
            ShaderCacheError::SlangCompileError::Stage::ModuleLoad,
            "Root shader cannot be a pre-compiled Slang IR module (.slang-module); "
            "SlangIr sources are only valid as imported dependencies"));
    }

    ShaderCacheSource source;
    std::optional<ShaderInterface> interface;
    std::vector<std::uint8_t> slang_spirv;
    std::string composed_wgsl;
    VariantKey key;

    if (shader.source.is_spirv()) {
        if (auto ok = validate_non_slang_specializations(
                shader.specialization, ConfigError::AssetOrigin{shader.path}, id, nullptr, shader.path, entry, false,
                "SPIR-V");
            !ok) {
            return std::unexpected(ok.error());
        }
        if (auto ok = validate_non_slang_specializations(
                specialization, ConfigError::PipelineOrigin{}, id, nullptr, shader.path, entry, false, "SPIR-V");
            !ok) {
            return std::unexpected(ok.error());
        }
        if (auto cache_it = shader_data.processed_shaders.find(key); cache_it != shader_data.processed_shaders.end()) {
            spdlog::trace("[shader.cache] Cache hit for shader '{}'.", assets::UntypedAssetId(id));
            return cache_it->second.borrow();
        }
        const auto& bytes = std::get<Source::SpirV>(shader.source.data).bytes;
        source            = ShaderCacheSource{ShaderCacheSource::SpirV{std::span<const std::uint8_t>(bytes)}};
    } else if (shader.source.is_wgsl()) {
        auto dag_res = build_closure_dag(id, shader.imports, shaders_, data_, true);
        if (!dag_res) return std::unexpected(dag_res.error());
        const ClosureDag& wgsl_dag = *dag_res;
        for (const auto node_id : wgsl_dag.nodes) {
            const auto& node_shader = shaders_.at(node_id);
            if (auto ok = validate_non_slang_specializations(
                    node_shader.specialization, ConfigError::AssetOrigin{node_shader.path}, id, &wgsl_dag,
                    shader.path, entry, true, "WGSL");
                !ok) {
                return std::unexpected(ok.error());
            }
        }
        if (auto ok = validate_non_slang_specializations(
                specialization, ConfigError::PipelineOrigin{}, id, &wgsl_dag, shader.path, entry, true, "WGSL");
            !ok) {
            return std::unexpected(ok.error());
        }
        if (auto ok = validate_defines_only(global_defines_, shader.path, entry, ConfigError::PipelineOrigin{}); !ok) {
            return std::unexpected(ok.error());
        }

        std::set<std::string> all_define_names;
        for (const auto node_id : wgsl_dag.nodes) {
            for (const auto& [name, _] : shaders_.at(node_id).specialization.defines()) all_define_names.insert(name);
        }
        for (const auto& [name, _] : specialization.defines()) all_define_names.insert(name);
        for (const auto& [name, _] : global_defines_) all_define_names.insert(name);

        std::vector<VariantKey::NamedText> wgsl_defines;
        ShaderSpecializations::Parameters effective_wgsl_defs;
        for (const auto& name : all_define_names) {
            std::vector<AssetContribution> contribs;
            for (std::size_t i = 0; i < wgsl_dag.nodes.size(); ++i) {
                const auto& node_defs = shaders_.at(wgsl_dag.nodes[i]).specialization.defines();
                if (auto it = node_defs.find(name); it != node_defs.end()) {
                    contribs.push_back({i, &it->second});
                }
            }
            const ShaderSpecialization* pipe_val = nullptr;
            if (auto pit = specialization.defines().find(name); pit != specialization.defines().end()) {
                pipe_val = &pit->second;
            }
            auto merged = merge_m2_parameter(wgsl_dag, shaders_, contribs, pipe_val, shader.path, entry,
                                             [&]() -> ConfigError::Target { return ConfigError::DefineAt{name}; });
            if (!merged) return std::unexpected(merged.error());
            if (*merged) {
                wgsl_defines.emplace_back(name, std::string((*merged)->text()));
                effective_wgsl_defs.insert_or_assign(name, **merged);
            } else if (auto git = global_defines_.find(name); git != global_defines_.end()) {
                wgsl_defines.emplace_back(name, std::string(git->second.text()));
                effective_wgsl_defs.insert_or_assign(name, git->second);
            }
        }
        key = VariantKey(std::move(wgsl_defines));

        if (auto cache_it = shader_data.processed_shaders.find(key); cache_it != shader_data.processed_shaders.end()) {
            spdlog::trace("[shader.cache] Cache hit for shader '{}'.", assets::UntypedAssetId(id));
            return cache_it->second.borrow();
        }

        for (const auto& imp : shader.imports) {
            if (auto res = add_import_to_composer(composer_, data_, shaders_, id, imp); !res) {
                return std::unexpected(res.error());
            }
        }
        auto composed = composer_.compose(shader.source.as_str(), canonical_asset_path_string(shader.path),
                                          effective_wgsl_defs);
        if (!composed) return std::unexpected(ShaderCacheError::process_error(std::move(composed.error())));
        composed_wgsl = std::move(composed.value());
        source        = ShaderCacheSource{ShaderCacheSource::Wgsl{std::string_view(composed_wgsl)}};
    } else {
        auto plan_res =
            slang_->prepare_and_validate(id, shader, specialization, global_defines_, entry, shaders_, data_);
        if (!plan_res) return std::unexpected(plan_res.error());

        if (auto cache_it = shader_data.processed_shaders.find(plan_res->variant_key);
            cache_it != shader_data.processed_shaders.end()) {
            spdlog::trace("[shader.cache] Cache hit for shader '{}'.", assets::UntypedAssetId(id));
            return cache_it->second.borrow();
        }

        auto spirv = slang_->compile_plan(id, shader, entry, *plan_res, shaders_);
        if (!spirv) return std::unexpected(spirv.error());
        key         = std::move(plan_res->variant_key);
        slang_spirv = std::move(spirv->code);
        interface   = std::move(spirv->interface);
        source      = ShaderCacheSource{ShaderCacheSource::SpirV{std::span<const std::uint8_t>(slang_spirv)}};
    }

    spdlog::debug("[shader.cache] Compiling shader '{}' ({} defines).", assets::UntypedAssetId(id),
                  key.defines().size());
    auto module_result = load_module_(device_, source, shader.validate_shader);
    if (!module_result) return std::unexpected(module_result.error());

    auto stored = shader_data.processed_shaders.emplace(
        std::move(key), ShaderData::CachedVariant{std::move(*module_result), std::move(interface)});
    return stored.first->second.borrow();
}

void ShaderCache::register_import_names(const Shader& shader, assets::AssetId<Shader> id) {
    for (const auto& visible_name : visible_imports(shader)) {
        import_path_shaders_.insert_or_assign(visible_name, id);
    }
}

void ShaderCache::unregister_import_names(const Shader& shader) {
    for (const auto& visible_name : visible_imports(shader)) {
        import_path_shaders_.erase(visible_name);
    }
}

std::vector<CachedPipelineId> ShaderCache::set_shader(assets::AssetId<Shader> id, Shader shader) {
    auto cleared = clear(id);
    std::unordered_set<CachedPipelineId> affected(cleared.begin(), cleared.end());

    if (auto existing = shaders_.find(id); existing != shaders_.end()) {
        slang_->invalidate(id, existing->second.path);
        unregister_import_names(existing->second);
    }
    slang_->invalidate(id, shader.path);
    invalidate_dependents(shaders_, data_, waiting_on_import_, id);
    reset_shader_links(data_, waiting_on_import_, id);

    shaders_[id]                = shader;
    const Shader& stored_shader = shaders_.at(id);
    auto& shader_data           = data_[id];

    slang_->set_preprocessed(stored_shader);
    register_import_names(stored_shader, id);

    auto resolve_waiters = [&](const ShaderImport& visible_name) {
        auto wit = waiting_on_import_.find(visible_name);
        if (wit == waiting_on_import_.end()) {
            return;
        }

        auto waiting_ids = std::move(wit->second);
        waiting_on_import_.erase(wit);
        for (auto waiting_id : waiting_ids) {
            auto waiter_it = shaders_.find(waiting_id);
            if (waiter_it == shaders_.end()) {
                continue;
            }

            auto& waiter_data = data_[waiting_id];
            for (const auto& import_ref : waiter_it->second.imports) {
                if (resolve_import_key(waiter_it->second, import_ref) != visible_name) {
                    continue;
                }
                waiter_data.resolved_imports.insert_or_assign(import_ref, id);
                shader_data.dependents.insert(waiting_id);
            }

            if (std::ranges::all_of(waiter_it->second.imports, [&](const ShaderImport& import_ref) {
                    return waiter_data.resolved_imports.contains(import_ref);
                })) {
                affected.insert(waiter_data.pipelines.begin(), waiter_data.pipelines.end());
            }
        }
    };

    for (const auto& visible_name : visible_imports(stored_shader)) {
        resolve_waiters(visible_name);
    }

    for (const auto& import_ref : stored_shader.imports) {
        auto import_key = resolve_import_key(stored_shader, import_ref);
        if (auto provider_it = import_path_shaders_.find(import_key); provider_it != import_path_shaders_.end()) {
            shader_data.resolved_imports.insert_or_assign(import_ref, provider_it->second);
            data_[provider_it->second].dependents.insert(id);
        } else {
            waiting_on_import_[import_key].insert(id);
        }
    }

    spdlog::debug("[shader.cache] Set shader '{}'. {} pipelines affected.", assets::UntypedAssetId(id),
                  affected.size());
    return {affected.begin(), affected.end()};
}

std::vector<CachedPipelineId> ShaderCache::remove(assets::AssetId<Shader> id) {
    auto sit = shaders_.find(id);
    if (sit != shaders_.end()) slang_->invalidate(id, sit->second.path);
    auto affected = clear(id);
    if (sit == shaders_.end()) {
        return affected;
    }

    unregister_import_names(sit->second);
    invalidate_dependents(shaders_, data_, waiting_on_import_, id);
    reset_shader_links(data_, waiting_on_import_, id);
    shaders_.erase(sit);

    spdlog::debug("[shader.cache] Removed shader '{}'. {} pipelines affected.", assets::UntypedAssetId(id),
                  affected.size());
    return affected;
}

std::vector<CachedPipelineId> ShaderCache::sync(utils::input_iterable<assets::AssetEvent<Shader>> events,
                                                const assets::Assets<Shader>& shaders) {
    // Bevy PipelineCache::extract_shaders (pipeline_cache.rs:776-806): manual
    // Assets::emplace shaders produce Added, not LoadedWithDependencies. Publish
    // them immediately too; get() already waits for unavailable imports before
    // compiling. Unused is not removal from asset storage.
    std::unordered_set<CachedPipelineId> affected;
    for (const auto& event : events) {
        if (event.is_added() || event.is_modified()) {
            auto val = shaders.get(event.id);
            if (val.has_value()) {
                auto ids = set_shader(event.id, val.value().get());
                affected.insert(ids.begin(), ids.end());
            }
        } else if (event.is_removed()) {
            auto ids = remove(event.id);
            affected.insert(ids.begin(), ids.end());
        }
    }
    return std::ranges::to<std::vector>(affected);
}

std::string ShaderCacheError::message() const {
    return std::visit(
        [](auto&& e) -> std::string {
            using T = std::decay_t<decltype(e)>;
            if constexpr (std::is_same_v<T, ShaderNotLoaded>) {
                return std::format("shader not loaded (id={})", assets::UntypedAssetId(e.id));
            } else if constexpr (std::is_same_v<T, ProcessShaderError>) {
                return std::visit([](const auto& cause) -> std::string {
                    using Cause = std::decay_t<decltype(cause)>;
                    if constexpr (std::is_same_v<Cause, ComposeError::ImportNotFound>) {
                        return std::format("WGSL composition failed: import '{}' not found", cause.import_name);
                    } else if constexpr (std::is_same_v<Cause, ComposeError::ParseError>) {
                        return std::format("WGSL composition failed in '{}': {}", cause.module_name, cause.details);
                    } else {
                        return std::format("WGSL composition failed: circular imports {}", cause.cycle_chain);
                    }
                }, e.error.data);
            } else if constexpr (std::is_same_v<T, ShaderImportNotYetAvailable>) {
                if (e.missing_imports.empty()) {
                    return "shader import not yet available";
                }
                return std::format("shader imports not yet available: {}", e.missing_imports);
            } else if constexpr (std::is_same_v<T, CreateShaderModule>) {
                return std::format("create shader module failed: {}", e.wgpu_message);
            } else if constexpr (std::is_same_v<T, SlangCompileError>) {
                using Stage = SlangCompileError::Stage;
                const auto stage = [&] {
                    switch (e.stage) {
                        case Stage::SessionCreation: return "session creation";
                        case Stage::ModuleLoad: return "module load";
                        case Stage::Compose: return "composition";
                        case Stage::Specialize: return "specialization";
                        case Stage::Link: return "link";
                        case Stage::CodeGeneration: return "code generation";
                        case Stage::NoEntryPoints: return "entry point discovery";
                    }
                    return "unknown stage";
                }();
                return std::format("Slang compilation failed ({}): {}", stage, e.message);
            } else if constexpr (std::is_same_v<T, SpecializationConfigError>) {
                using E = SpecializationConfigError;
                const auto kind_name = [](ShaderSpecialization::Kind kind) {
                    using Kind = ShaderSpecialization::Kind;
                    switch (kind) {
                        case Kind::Define: return "Define";
                        case Kind::Type: return "Type";
                        case Kind::Value: return "Value";
                    }
                    return "unknown kind";
                };
                const auto target_name = [](const E::Target& target) {
                    return std::visit([](const auto& at) {
                        using At = std::decay_t<decltype(at)>;
                        if constexpr (std::is_same_v<At, E::DefineAt>) {
                            return std::format("define {}", at.name);
                        } else if constexpr (std::is_same_v<At, E::LinkAt>) {
                            return std::format("link {}", at.name);
                        } else {
                            std::string label;
                            if constexpr (std::is_same_v<At, E::ModuleAt>) {
                                label = std::format("module {}", at.parameter);
                            } else {
                                const std::string_view name = !at.entry ? "<selected>"
                                    : at.entry->empty() ? "<empty>" : std::string_view(*at.entry);
                                label = std::format("entry {}::{}", name, at.parameter);
                            }
                            if (at.owner) {
                                if (const auto path = at.owner->path()) label += std::format(" (owner {})", path->string());
                                else label += std::format(" (owner {})", assets::UntypedAssetId(at.owner->id()));
                            }
                            return label;
                        }
                    }, target);
                };
                return std::visit([&](const auto& cause) {
                    using Cause = std::decay_t<decltype(cause)>;
                    std::string context = e.shader.string();
                    if (e.entry) context += std::format(" [entry {}]", *e.entry);
                    const auto add_origin = [&](const E::Origin& origin) {
                        if (const auto* asset = std::get_if<E::AssetOrigin>(&origin)) {
                            const auto path = asset->source_asset.string();
                            context += path.empty() ? " [asset]" : std::format(" [asset {}]", path);
                        } else {
                            context += " [pipeline]";
                        }
                    };
                    const E::Target* target = nullptr;
                    if constexpr (std::is_same_v<Cause, E::UnsupportedConfiguration>) {
                        if (cause.origin) add_origin(*cause.origin);
                        if (cause.target) target = &*cause.target;
                    } else {
                        if constexpr (requires { cause.origin; }) add_origin(cause.origin);
                        if constexpr (requires { cause.target; }) target = &cause.target;
                    }

                    std::string detail;
                    if constexpr (std::is_same_v<Cause, E::InvalidEntryContext>) {
                        detail = "entry shorthand requires a pipeline request with a selected entry";
                    } else if constexpr (std::is_same_v<Cause, E::UnknownTarget>) {
                        detail = "unknown target";
                    } else if constexpr (std::is_same_v<Cause, E::AmbiguousTarget>) {
                        detail = "ambiguous target";
                    } else if constexpr (std::is_same_v<Cause, E::DuplicateTarget>) {
                        detail = "duplicate target";
                    } else if constexpr (std::is_same_v<Cause, E::MissingParameter>) {
                        detail = "missing required parameter";
                    } else if constexpr (std::is_same_v<Cause, E::WrongKind>) {
                        detail = std::format("expected {}, got {}", kind_name(cause.expected), kind_name(cause.found));
                    } else if constexpr (std::is_same_v<Cause, E::ConflictingDefaults>) {
                        detail = "conflicting asset defaults";
                    } else if constexpr (std::is_same_v<Cause, E::UnsupportedConfiguration>) {
                        detail = "unsupported configuration";
                    } else if constexpr (std::is_same_v<Cause, E::ReflectionUnavailable>) {
                        detail = "reflection unavailable";
                    }
                    if constexpr (requires { cause.detail; }) {
                        if (!cause.detail.empty()) detail += ": " + cause.detail;
                    }
                    if (target) return std::format("{}: specialization '{}': {}", context, target_name(*target), detail);
                    return std::format("{}: specialization: {}", context, detail);
                }, e.cause);
            }
        },
        data);
}

}  // namespace epix::shader
