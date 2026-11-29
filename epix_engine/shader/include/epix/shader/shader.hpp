#pragma once

#ifndef EPIX_CXX_MODULE
#include <zpp_bits.h>

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/common.hpp>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <stdexec/execution.hpp>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>
#include <webgpu/webgpu.hpp>
#endif

namespace epix::shader {

inline std::string canonical_asset_path_string(const assets::AssetPath& path) {
    std::string normalized;
    if (!path.source.is_default()) {
        normalized += *path.source.as_str();
        normalized += "://";
    }

    if (path.path.has_root_directory()) {
        normalized += '/';
        normalized += path.path.relative_path().generic_string();
    } else {
        normalized += path.path.generic_string();
    }

    if (path.label) {
        normalized += '#';
        normalized += *path.label;
    }
    return normalized;
}

/** @brief Owns the literal or expression text of a named shader setting. */
EPIX_EXPORT class ShaderSpecialization {
public:
    enum class Kind { Define, Type, Value };

    // Like define(true); enables ordinary map operator[] assignment.
    ShaderSpecialization() = default;

    static ShaderSpecialization define() { return {}; }
    // Macro tokens retain their literal spelling, including the unsigned u suffix.
    template <std::integral T>
        requires (sizeof(T) <= sizeof(std::uint32_t))
    static ShaderSpecialization define(T input);

    static ShaderSpecialization type(std::string_view name) { return {Kind::Type, std::string(name)}; }
    static ShaderSpecialization value(std::string_view expression) { return {Kind::Value, std::string(expression)}; }

    // Slang checks the target parameter's type. Character pointers use the text overload.
    template <std::integral T>
    static ShaderSpecialization value(T input);

    Kind kind() const noexcept { return kind_; }
    std::string_view text() const noexcept { return text_; }
    bool operator==(const ShaderSpecialization&) const = default;

private:
    friend zpp::bits::access;

    ShaderSpecialization(Kind kind, std::string text) : kind_(kind), text_(std::move(text)) {}

    template <std::integral T>
    static std::string integral_literal(T input);

    template <typename Archive>
        requires (std::remove_cvref_t<Archive>::kind() == zpp::bits::kind::out)
    friend zpp::bits::errc serialize(Archive& archive, const ShaderSpecialization& self) {
        return archive(static_cast<std::uint8_t>(self.kind_), self.text_);
    }

    template <typename Archive>
        requires (std::remove_cvref_t<Archive>::kind() == zpp::bits::kind::in)
    friend zpp::bits::errc serialize(Archive& archive, ShaderSpecialization& self) {
        std::uint8_t raw_kind = 0;
        std::string text;
        if (auto err = archive(raw_kind, text); zpp::bits::failure(err)) return err;
        if (raw_kind > static_cast<std::uint8_t>(Kind::Value)) return std::errc::invalid_argument;
        self.kind_ = static_cast<Kind>(raw_kind);
        self.text_ = std::move(text);
        return {};
    }

    Kind kind_ = Kind::Define;
    std::string text_ = "true";
};

template <std::integral T>
    requires (sizeof(T) <= sizeof(std::uint32_t))
ShaderSpecialization ShaderSpecialization::define(T input) {
    return {Kind::Define, integral_literal(input)};
}

template <std::integral T>
ShaderSpecialization ShaderSpecialization::value(T input) {
    return {Kind::Value, integral_literal(input)};
}

template <std::integral T>
std::string ShaderSpecialization::integral_literal(T input) {
    if constexpr (std::same_as<T, bool>) {
        return input ? "true" : "false";
    } else if constexpr (std::is_signed_v<T>) {
        static_assert(sizeof(T) <= sizeof(std::int64_t));
        const auto number = static_cast<std::int64_t>(input);
        if constexpr (sizeof(T) > sizeof(std::int32_t)) return std::format("{}ll", number);
        else return std::format("{}", number);
    } else {
        static_assert(sizeof(T) <= sizeof(std::uint64_t));
        const auto number = static_cast<std::uint64_t>(input);
        if constexpr (sizeof(T) > sizeof(std::uint32_t)) return std::format("{}ull", number);
        else return std::format("{}u", number);
    }
}

/** @brief Controls whether backend shader validation is requested. */
EPIX_EXPORT enum class ValidateShader : std::uint8_t {
    Disabled = 0,
    Enabled  = 1,
};

/** @brief Shader source payload.
 *
 * A shader can start from WGSL text, Slang text, or SPIR-V bytes.
 */
EPIX_EXPORT struct Source {
    /** @brief WGSL source text. */
    struct Wgsl {
        std::string code;
    };
    /** @brief SPIR-V bytecode. */
    struct SpirV {
        std::vector<std::uint8_t> bytes;
    };
    /** @brief Slang source text. */
    struct Slang {
        std::string code;
    };
    /** @brief Pre-compiled Slang IR blob (content of a .slang-module file).
     *
     * The bytes are the raw output of Slang's `IModule::serialize()`.  These
     * modules are loaded via `loadModuleFromIRBlob` and bypass source-level
     * preprocessing.  The module's import graph is opaque — dependencies are
     * resolved by Slang internally during deserialization.
     */
    struct SlangIr {
        std::vector<std::uint8_t> bytes;
        std::vector<std::pair<std::string, std::string>> baked_defines;
    };

    /** @brief The active payload. */
    std::variant<Wgsl, SpirV, Slang, SlangIr> data;

    /** @brief Create WGSL source. */
    static Source wgsl(std::string code) noexcept { return {Wgsl{std::move(code)}}; }
    /** @brief Create SPIR-V source. */
    static Source spirv(std::vector<std::uint8_t> bytes) noexcept { return {SpirV{std::move(bytes)}}; }
    /** @brief Create Slang source. */
    static Source slang(std::string code) noexcept { return {Slang{std::move(code)}}; }
    /** @brief Create a pre-compiled Slang IR module source. */
    static Source slang_ir(std::vector<std::uint8_t> bytes,
                           std::vector<std::pair<std::string, std::string>> baked_defines = {}) noexcept {
        return {SlangIr{std::move(bytes), std::move(baked_defines)}};
    }

    /** @brief Returns `true` when this source holds WGSL text. */
    bool is_wgsl() const noexcept { return std::holds_alternative<Wgsl>(data); }
    /** @brief Returns `true` when this source holds SPIR-V bytes. */
    bool is_spirv() const noexcept { return std::holds_alternative<SpirV>(data); }
    /** @brief Returns `true` when this source holds Slang text. */
    bool is_slang() const noexcept { return std::holds_alternative<Slang>(data); }
    /** @brief Returns `true` when this source holds a pre-compiled Slang IR blob. */
    bool is_slang_ir() const noexcept { return std::holds_alternative<SlangIr>(data); }

    /** @brief Read WGSL or Slang text as a string view.
     *
     * Call this only when the source is WGSL or Slang. Calling it for SPIR-V
     * is invalid.
     */
    std::string_view as_str() const {
        if (auto* w = std::get_if<Wgsl>(&data)) return w->code;
        if (auto* s = std::get_if<Slang>(&data)) return s->code;
        return std::get<Wgsl>(data).code;  // UB fallback
    }
};

/** @brief One shader import target.
 *
 * This keeps the exact kind of import the shader asked for.
 *
 * There are four cases:
 *
 * - WGSL `#import some::mod` or Slang `import some.mod;` becomes
 *   `ShaderImport::custom("some/mod")`.
 * - WGSL `#import "embedded://shared/math.wgsl"` or Slang
 *   `import "source://shared/math.slang";` becomes
 *   `ShaderImport::asset_path("source://shared/math.slang")`.
 * - WGSL `#import "/shared/math.wgsl"` or Slang
 *   `import "/shared/math.slang";`, given the current shader source `source`
 *   becomes `ShaderImport::asset_path("source://shared/math.slang")`
 * - WGSL `#import "common/math.wgsl"` or Slang
 *   `import "common/math.slang";` given this shader path `path://to/this/shader.[ext]`
 *   becomes `ShaderImport::asset_path("path://to/this/common/math.slang")`
 *
 * This is also used for the shader to declare how other shaders can import a shader itself.
 *
 *  - wgsl: use `#define_import_path ui::button` to expose `ui/button`
 *  - slang: `module epix.core;` or `module "epix/core";` to expose `epix/core`
 *
 * Custom names are stored as normalized paths. `::`, `.`, `/`, and `\` are
 * all accepted as separators and normalized to `/`.
 *
 * Custom imports are looked up by module name, while
 * asset-path imports are resolved as concrete files with the correct source and
 * path semantics preserved.
 */
EPIX_EXPORT struct EPIX_API ShaderImport {
    /** @brief Stored import value.
     *
     * `assets::AssetPath` means "load this file".
     * `std::filesystem::path` means "load the module with this custom name".
     */
    std::variant<assets::AssetPath, std::filesystem::path> data;

    /** @brief Create an empty import value. */
    ShaderImport() = default;
    /** @brief Create a file-backed import. */
    explicit ShaderImport(assets::AssetPath p) : data(std::move(p)) {}
    /** @brief Create a custom-name import. */
    explicit ShaderImport(std::in_place_index_t<1>, std::filesystem::path name)
        : data(std::in_place_index<1>, std::move(name).lexically_normal()) {}

    /** @brief Helper for `ShaderImport` from an asset path. */
    static ShaderImport asset_path(assets::AssetPath p) { return ShaderImport(std::move(p)); }
    /** @brief Helper for `ShaderImport` from a custom module name. */
    static ShaderImport custom(std::filesystem::path name) {
        return ShaderImport(std::in_place_index<1>, std::move(name));
    }

    /** @brief Returns `true` when this import points to a file. */
    bool is_asset_path() const noexcept { return std::holds_alternative<assets::AssetPath>(data); }
    /** @brief Returns `true` when this import points to a custom module name. */
    bool is_custom() const noexcept { return std::holds_alternative<std::filesystem::path>(data); }

    /** @brief Get the file-backed import path. */
    const assets::AssetPath& as_asset_path() const { return std::get<assets::AssetPath>(data); }
    /** @brief Get the custom module path. */
    const std::filesystem::path& as_custom_path() const { return std::get<std::filesystem::path>(data); }
    /** @brief Get the custom module name as a normalized string. */
    std::string as_custom() const { return as_custom_path().generic_string(); }

    /** @brief Get the canonical module key used by shader composition.
     *
     * A custom import returns the normalized custom path unchanged.
     * A file import returns the canonical path wrapped in quotes so different
     * files with the same filename still stay distinct.
     */
    std::string module_name() const {
        if (is_asset_path()) return '"' + canonical_asset_path_string(as_asset_path()) + '"';
        return as_custom();
    }

    bool operator==(const ShaderImport&) const = default;
};

// ─── Forward-declare Shader so Handle<Shader> can be used in fields ────────
EPIX_EXPORT struct EPIX_API Shader;

/** @brief Named specialization settings grouped by scope and declaration context.
 *
 * Omitted owners are relative to the configuration. Explicit owners are weak:
 * keep the asset alive separately if it must remain loaded.
 */
EPIX_EXPORT class ShaderSpecializations {
public:
    using Parameters = std::unordered_map<std::string, ShaderSpecialization>;
    // A weak handle is an asset id. Storing only the id cannot extend lifetime.
    using Owner = std::optional<assets::UntypedAssetId>;
    struct EntryContext {
        Owner owner;
        std::optional<std::string> name;
        bool operator==(const EntryContext&) const = default;
    };
    struct EntryContextHash {
        std::size_t operator()(const EntryContext& context) const noexcept {
            const auto owner = std::hash<Owner>{}(context.owner);
            const auto name = std::hash<std::optional<std::string>>{}(context.name);
            return owner ^ (name + 0x9e3779b9u + (owner << 6) + (owner >> 2));
        }
    };
    using Modules = std::unordered_map<Owner, Parameters>;
    using Entries = std::unordered_map<EntryContext, Parameters, EntryContextHash>;

    const Parameters& defines() const noexcept { return defines_; }
    const Parameters& links() const noexcept { return links_; }
    const Modules& modules() const noexcept { return modules_; }
    const Entries& entries() const noexcept { return entries_; }

    const Parameters* find_module() const noexcept {
        auto it = modules_.find(std::nullopt);
        return it != modules_.end() ? &it->second : nullptr;
    }
    const Parameters* find_module(const assets::Handle<Shader>& owner) const noexcept;

    const Parameters* find_entry() const noexcept {
        auto it = entries_.find(EntryContext{});
        return it != entries_.end() ? &it->second : nullptr;
    }
    const Parameters* find_entry(std::string_view name) const {
        auto it = entries_.find(EntryContext{std::nullopt, std::string(name)});
        return it != entries_.end() ? &it->second : nullptr;
    }
    const Parameters* find_entry(const assets::Handle<Shader>& owner, std::string_view name) const;

    Parameters& module() & { return modules_[std::nullopt]; }
    Parameters& module(const assets::Handle<Shader>& owner) &;

    /** @brief Use the entry selected by the request. Not valid in asset defaults. */
    Parameters& entry() & { return entries_[EntryContext{}]; }
    /** @brief Use this exact entry name; an empty name is not the shorthand. */
    Parameters& entry(std::string_view name) & { return entries_[{std::nullopt, std::string(name)}]; }
    Parameters& entry(const assets::Handle<Shader>& owner, std::string_view name) &;

    // Like assignment through the maps above, these replace an existing value at the same location.
    auto&& add_define(this auto&& self, std::string_view name, ShaderSpecialization value) {
        self.defines_.insert_or_assign(std::string(name), std::move(value));
        return std::forward<decltype(self)>(self);
    }
    auto&& add_link(this auto&& self, std::string_view name, ShaderSpecialization value) {
        self.links_.insert_or_assign(std::string(name), std::move(value));
        return std::forward<decltype(self)>(self);
    }
    auto&& add_module(this auto&& self, std::string_view parameter, ShaderSpecialization value) {
        self.module().insert_or_assign(std::string(parameter), std::move(value));
        return std::forward<decltype(self)>(self);
    }
    auto&& add_module(this auto&& self, const assets::Handle<Shader>& owner,
                      std::string_view parameter, ShaderSpecialization value) {
        self.module(owner).insert_or_assign(std::string(parameter), std::move(value));
        return std::forward<decltype(self)>(self);
    }
    auto&& add_entry(this auto&& self, std::string_view parameter, ShaderSpecialization value) {
        self.entry().insert_or_assign(std::string(parameter), std::move(value));
        return std::forward<decltype(self)>(self);
    }
    auto&& add_entry(this auto&& self, std::string_view name, std::string_view parameter,
                     ShaderSpecialization value) {
        self.entry(name).insert_or_assign(std::string(parameter), std::move(value));
        return std::forward<decltype(self)>(self);
    }
    auto&& add_entry(this auto&& self, const assets::Handle<Shader>& owner, std::string_view name,
                     std::string_view parameter, ShaderSpecialization value) {
        self.entry(owner, name).insert_or_assign(std::string(parameter), std::move(value));
        return std::forward<decltype(self)>(self);
    }

    auto&& merge(this auto&& self, const ShaderSpecializations& other) {
        merge_impl(self, other);
        return std::forward<decltype(self)>(self);
    }
    auto&& merge(this auto&& self, ShaderSpecializations&& other) {
        merge_impl(self, std::move(other));
        return std::forward<decltype(self)>(self);
    }

    bool operator==(const ShaderSpecializations&) const = default;

private:
    friend struct epix::assets::meta_access;

    template <typename Other>
    static void merge_impl(ShaderSpecializations& dst, Other&& src) {
        if (&dst == &src) return;
        auto merge_params = [](Parameters& target, auto&& source) {
            for (auto&& [name, val] : source) {
                if constexpr (std::is_lvalue_reference_v<Other>) {
                    target.insert_or_assign(name, val);
                } else {
                    target.insert_or_assign(name, std::move(val));
                }
            }
        };
        merge_params(dst.defines_, src.defines_);
        merge_params(dst.links_, src.links_);
        for (auto&& [owner, params] : src.modules_) {
            if (params.empty()) continue;
            merge_params(dst.modules_[owner], params);
        }
        for (auto&& [ctx, params] : src.entries_) {
            if (params.empty()) continue;
            merge_params(dst.entries_[ctx], params);
        }
    }

    EPIX_API static zpp::bits::errc serialize(assets::MetaArchiveOut& archive,
                                              const ShaderSpecializations& self,
                                              const assets::AssetServer& asset_server);
    EPIX_API static zpp::bits::errc serialize(assets::MetaArchiveIn& archive,
                                              ShaderSpecializations& self,
                                              const assets::AssetServer& asset_server);

    Parameters defines_;
    Parameters links_;
    Modules modules_;
    Entries entries_;
};

/** @brief Parsed shader asset.
 *
 * `path` is where the shader comes from.
 * `import_path` is the name other shaders use to import it.
 * `imports` is what this shader asks for.
 * `file_dependencies` contains only imports that were resolved as actual file
 * dependencies during loading.
 *
 * Note:
 *  - Other shaders can import this shader using either `path` or `import_path` (if an custom name is used)
 *  - Shaders added manually can also have assigned `path`, and will be resolved by the composer and compiler
 *    but will not be visible in loader and asset server, so cannot be imported by asset path, only custom name
 */
EPIX_EXPORT struct EPIX_API Shader {
    /** @brief The shader asset path. */
    assets::AssetPath path;
    /** @brief Original source or bytecode. */
    Source source;
    /** @brief The shader's own import name.
     *
     * If the source does not declare a custom import name, this falls back to
     * `ShaderImport::asset_path(path)`.
     */
    ShaderImport import_path;
    /** @brief Imports declared by this shader. */
    std::vector<ShaderImport> imports;
    /** @brief Default specialization settings attached to this shader. */
    ShaderSpecializations specialization;
    /** @brief File dependencies loaded through the asset system. */
    std::vector<assets::Handle<Shader>> file_dependencies;
    /** @brief Validation mode used when creating the backend shader module. */
    ValidateShader validate_shader = ValidateShader::Disabled;

    /** @brief Parse WGSL imports.
     *
     * `#define_import_path ui/button` sets the shader's own import name to a
     * custom import.
     *
     * For `#import`, WGSL has the same four cases described by `ShaderImport`:
     *
     * - `#import some::mod` -> custom import stored as `some/mod`.
     * - `#import "embedded://shared/math.wgsl"` -> file import with explicit source.
     * - `#import "/shared/math.wgsl"` -> file import relative to the source root.
     * - `#import "common/math.wgsl"` -> file import relative to the importing shader.
     */
    static std::pair<ShaderImport, std::vector<ShaderImport>> preprocess(std::string_view source,
                                                                         const assets::AssetPath& path);

    /** @brief Parse Slang imports.
     *
     * `module scene;` sets the shader's own import name to a custom import.
     *
     * For string-literal `import` and `__include`, Slang has the same three
     * file cases as WGSL:
     *
     * - `import lighting.core;` or `__include helpers;` -> custom import
     *   stored as a normalized path like `lighting/core`.
     * - `import "source://shared/lighting.slang";` -> file import with explicit source.
     * - `import "/shared/lighting.slang";` -> file import relative to the source root.
     * - `import "lighting/common.slang";` -> file import relative to the importing shader.
     *
     * The same path rules also apply to string-literal `__include` directives.
     */
    static std::pair<ShaderImport, std::vector<ShaderImport>> preprocess_slang(std::string_view source,
                                                                               const assets::AssetPath& path);

    /** @brief Create a shader from WGSL source and parse its imports. */
    static Shader from_wgsl(std::string source, assets::AssetPath path);
    /** @brief Create a WGSL shader and attach default specialization settings. */
    static Shader from_wgsl_with_spec(std::string source,
                                      assets::AssetPath path,
                                      ShaderSpecializations specialization);
    /** @brief Create a shader from SPIR-V bytes. */
    static Shader from_spirv(std::vector<std::uint8_t> source, assets::AssetPath path);
    /** @brief Create a shader from Slang source and parse its imports. */
    static Shader from_slang(std::string source, assets::AssetPath path);
    /** @brief Create a Slang shader and attach default specialization settings. */
    static Shader from_slang_with_spec(std::string source,
                                       assets::AssetPath path,
                                       ShaderSpecializations specialization);
    /** @brief Create a shader from a pre-compiled Slang IR blob (.slang-module).
     *
     * The `import_path` defaults to `ShaderImport::asset_path(path)`.  No
     * import scanning is performed — the module's dependency graph is embedded
     * inside the IR blob and resolved by Slang at load time.
     */
    static Shader from_slang_ir(std::vector<std::uint8_t> bytes, assets::AssetPath path);
};

inline const ShaderSpecializations::Parameters* ShaderSpecializations::find_module(
    const assets::Handle<Shader>& owner) const noexcept {
    auto it = modules_.find(assets::UntypedAssetId(owner.id()));
    return it != modules_.end() ? &it->second : nullptr;
}

inline const ShaderSpecializations::Parameters* ShaderSpecializations::find_entry(
    const assets::Handle<Shader>& owner, std::string_view name) const {
    auto it = entries_.find(EntryContext{assets::UntypedAssetId(owner.id()), std::string(name)});
    return it != entries_.end() ? &it->second : nullptr;
}

inline ShaderSpecializations::Parameters& ShaderSpecializations::module(const assets::Handle<Shader>& owner) & {
    return modules_[assets::UntypedAssetId(owner.id())];
}

inline ShaderSpecializations::Parameters& ShaderSpecializations::entry(const assets::Handle<Shader>& owner,
                                                                       std::string_view name) & {
    return entries_[{assets::UntypedAssetId(owner.id()), std::string(name)}];
}

/** @brief Loader settings for shader assets. */
EPIX_EXPORT struct ShaderSettings {
    /** @brief Specialization settings attached to the loaded shader. */
    ShaderSpecializations specialization;
};

/** @brief Error returned while loading a shader asset. */
EPIX_EXPORT struct ShaderLoaderError {
    /** @brief File read error. */
    struct Io {
        std::error_code code;
        std::filesystem::path path;
    };
    /** @brief Parse error with byte offset. */
    struct Parse {
        std::filesystem::path path;
        std::size_t byte_offset;
    };
    /** @brief The active error value. */
    std::variant<Io, Parse> data;

    /** @brief Build an I/O error value. */
    static ShaderLoaderError io(std::error_code code, std::filesystem::path p) { return {Io{code, std::move(p)}}; }
    /** @brief Build a parse error value. */
    static ShaderLoaderError parse(std::filesystem::path p, std::size_t offset = 0) {
        return {Parse{std::move(p), offset}};
    }
};

/** @brief Convert `ShaderLoaderError` into `std::exception_ptr`. */
EPIX_EXPORT inline std::exception_ptr to_exception_ptr(const ShaderLoaderError& err) noexcept {
    return std::visit(
        [](const auto& e) -> std::exception_ptr {
            using T = std::decay_t<decltype(e)>;
            if constexpr (std::same_as<T, ShaderLoaderError::Io>) {
                return std::make_exception_ptr(
                    std::runtime_error("ShaderLoaderError::Io: " + e.path.string() + " [" + e.code.message() + "]"));
            } else {
                return std::make_exception_ptr(std::runtime_error("ShaderLoaderError::Parse: " + e.path.string() +
                                                                  " at byte " + std::to_string(e.byte_offset)));
            }
        },
        err.data);
}

/** @brief Asset loader for shader files. */
EPIX_EXPORT struct EPIX_API ShaderLoader {
    using Asset    = Shader;
    using Settings = ShaderSettings;
    using Error    = ShaderLoaderError;

    /** @brief File extensions handled by this loader. */
    static std::span<std::string_view> extensions();
    /** @brief Load one shader from a stream.
     *
     * File-backed imports are resolved through `context` and added to
     * `file_dependencies`. Custom-name imports stay as logical imports.
     */
    static STDEXEC::task<std::expected<Shader, Error>> load(assets::Reader& reader,
                                                            const Settings& settings,
                                                            assets::LoadContext& context);
};

/** @brief Processing settings used before shader loading. */
EPIX_EXPORT struct ShaderProcessorSettings {
    /** @brief Settings forwarded to `ShaderLoader`. */
    ShaderSettings loader_settings;
    /** @brief When `true`, WGSL preprocessing is enabled. */
    bool preprocess_wgsl = true;
    /** @brief When `true`, Slang preprocessing is enabled. */
    bool preprocess_slang = true;
    /** @brief When `true`, `.slang` files are compiled to a Slang IR blob during
     *  asset processing.  The resulting blob is stored as
     *  `ProcessedSourceKind::SlangIr` in the processed asset and loaded back as
     *  `Source::SlangIr`.  Compilation uses a fresh Slang session that reads
     *  transitive source dependencies from the asset source; if any dep cannot
     *  be read or compilation fails the processor falls back to the normal
     *  text-preprocessing path.
     */
    bool preprocess_slang_to_ir = true;
};

/** @brief Asset processor for shader sources. */
EPIX_EXPORT struct EPIX_API ShaderProcessor {
    using Settings     = ShaderProcessorSettings;
    using OutputLoader = ShaderLoader;

    ShaderProcessor() = default;
    explicit ShaderProcessor(std::shared_ptr<void> custom_registry) : custom_registry_(std::move(custom_registry)) {}

    /** @brief Process one shader asset before it is loaded. */
    STDEXEC::task<std::expected<OutputLoader::Settings, std::exception_ptr>> process(assets::ProcessContext& context,
                                                                                     const Settings& settings,
                                                                                     assets::Writer& writer) const;

   private:
    std::shared_ptr<void> custom_registry_;
};

/** @brief Reference to a shader.
 *
 * Use this when a system can accept either the default shader, a concrete
 * loaded handle, or a filesystem path that will be resolved later.
 */
EPIX_EXPORT struct ShaderRef {
    /** @brief Use the built-in default shader. */
    struct Default {};
    /** @brief Reference a shader by loaded handle. */
    struct ByHandle {
        assets::Handle<Shader> handle;
    };
    /** @brief Reference a shader by path. */
    struct ByPath {
        std::filesystem::path path;
    };

    /** @brief The active reference form. */
    std::variant<Default, ByHandle, ByPath> value;

    /** @brief Create a default shader reference. */
    ShaderRef() noexcept : value(Default{}) {}
    /** @brief Create a handle-based shader reference. */
    ShaderRef(ByHandle h) : value(std::move(h)) {}
    /** @brief Create a path-based shader reference. */
    ShaderRef(ByPath p) : value(std::move(p)) {}

    /** @brief Create a handle-based shader reference. */
    static ShaderRef from_handle(assets::Handle<Shader> h) { return ShaderRef{ByHandle{std::move(h)}}; }
    /** @brief Create a path-based shader reference. */
    static ShaderRef from_path(std::filesystem::path p) { return ShaderRef{ByPath{std::move(p)}}; }
    /** @brief Create a path-based shader reference from text. */
    static ShaderRef from_str(std::string_view s) { return ShaderRef{ByPath{std::filesystem::path{s}}}; }

    /** @brief Returns `true` when this is the default shader. */
    bool is_default() const noexcept { return std::holds_alternative<Default>(value); }
    /** @brief Returns `true` when this stores a handle. */
    bool is_handle() const noexcept { return std::holds_alternative<ByHandle>(value); }
    /** @brief Returns `true` when this stores a path. */
    bool is_path() const noexcept { return std::holds_alternative<ByPath>(value); }
};

/** @brief App plugin that registers shader loading and processing. */
EPIX_EXPORT struct EPIX_API ShaderPlugin {
    /** @brief Register shader systems and asset support into the app. */
    void attach(epix::app::App& app);
};

}  // namespace epix::shader

template <>
struct std::hash<epix::shader::ShaderImport> {
    std::size_t operator()(const epix::shader::ShaderImport& import) const noexcept {
        return std::visit(
            []<typename T>(const T& v) -> std::size_t {
                if constexpr (std::same_as<T, epix::assets::AssetPath>) {
                    return std::hash<epix::assets::AssetPath>{}(v);
                } else {
                    return std::hash<std::filesystem::path>{}(v) ^ std::size_t(0x1'0000);
                }
            },
            import.data);
    }
};

template <>
struct std::hash<epix::assets::AssetId<epix::shader::Shader>> {
    std::size_t operator()(const epix::assets::AssetId<epix::shader::Shader>& id) const noexcept {
        return std::visit([]<typename T>(const T& index) { return std::hash<T>{}(index); }, id);
    }
};

template <>
struct std::formatter<epix::shader::ShaderImport> : std::formatter<std::string_view> {
    template <typename FormatContext>
    auto format(const epix::shader::ShaderImport& import, FormatContext& ctx) const {
        const auto module_name = import.module_name();
        return std::formatter<std::string_view>::format(module_name, ctx);
    }
};
