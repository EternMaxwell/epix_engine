#pragma once

#ifndef EPIX_CXX_MODULE
#include <cstdint>
#include <epix/common.hpp>
#include <epix/ecs.hpp>
#include <epix/utils.hpp>
#include <expected>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>
#endif
#include <epix/shader/shader.hpp>
#include <epix/shader/shader_composer.hpp>
#include <epix/shader/reflection.hpp>

namespace epix::shader {

/** @brief Id used by `ShaderCache` to track which pipeline owns cached shader variants. */
EPIX_EXPORT struct CachedPipelineId : utils::int_base<std::uint64_t> {
    using utils::int_base<std::uint64_t>::int_base;
};

}  // namespace epix::shader

template <>
struct std::hash<epix::shader::CachedPipelineId> {
    std::size_t operator()(const epix::shader::CachedPipelineId& id) const noexcept {
        return std::hash<std::uint64_t>{}(id.get());
    }
};

namespace epix::shader {

EPIX_EXPORT class EPIX_API VariantKey {
public:
    using Arg       = std::pair<ShaderSpecialization::Kind, std::string>;
    using NamedText = std::pair<std::string, std::string>;
    struct ModuleVariant {
        assets::AssetId<Shader> owner;
        std::vector<Arg> args;
        bool operator==(const ModuleVariant&) const = default;
    };
    struct EntryVariant {
        std::string name;
        std::vector<Arg> args;
        bool operator==(const EntryVariant&) const = default;
    };

    VariantKey() = default;
    explicit VariantKey(std::vector<NamedText> defines,
                        std::vector<ModuleVariant> modules = {},
                        std::vector<EntryVariant> active_entries = {},
                        std::vector<NamedText> links = {});

    const std::vector<NamedText>& defines() const noexcept { return defines_; }
    const std::vector<ModuleVariant>& modules() const noexcept { return modules_; }
    const std::vector<EntryVariant>& active_entries() const noexcept { return active_entries_; }
    const std::vector<NamedText>& links() const noexcept { return links_; }

    bool operator==(const VariantKey&) const = default;

private:
    std::vector<NamedText> defines_;
    std::vector<ModuleVariant> modules_;
    std::vector<EntryVariant> active_entries_;
    std::vector<NamedText> links_;
};

EPIX_EXPORT struct EPIX_API VariantHash {
    std::size_t operator()(const VariantKey& key) const noexcept;
};

/// A retained native handle and optional, read-only reflection borrowed from the cache.
EPIX_EXPORT struct CompiledShader {
    wgpu::ShaderModule module;
    std::optional<std::reference_wrapper<const ShaderInterface>> interface;
};

/** @brief Cache state stored for one shader asset.
 *
 * This type is exported, but it mainly exists so `ShaderCache` can track which
 * pipelines use a shader, which compiled variants already exist, and which
 * imports have been resolved.
 */
EPIX_EXPORT struct ShaderData {
    /** @brief Pipelines currently using this shader. */
    std::unordered_set<CachedPipelineId> pipelines;
    struct CachedVariant {
        wgpu::ShaderModule module;
        std::optional<ShaderInterface> interface;

        CompiledShader borrow() const {
            return {module, interface ? std::optional{std::cref(*interface)} : std::nullopt};
        }
    };
    /** @brief Compiled modules keyed by definitions and any entry-point specialization. */
    std::unordered_map<VariantKey, CachedVariant, VariantHash> processed_shaders;
    /** @brief Imports already matched to concrete shader assets. */
    std::unordered_map<ShaderImport, assets::AssetId<Shader>> resolved_imports;
    /** @brief Shaders that depend on this shader. */
    std::unordered_set<assets::AssetId<Shader>> dependents;
};

/** @brief Source payload passed to the backend shader-module loader. */
EPIX_EXPORT struct ShaderCacheSource {
    /** @brief SPIR-V bytes ready for backend module creation. */
    struct SpirV {
        std::span<const std::uint8_t> bytes;
    };
    /** @brief Final WGSL text ready for backend module creation. */
    struct Wgsl {
        std::string_view source;
    };

    /** @brief The active source form. */
    std::variant<SpirV, Wgsl> data;
};

/** @brief Error returned by `ShaderCache`.
 *
 * Common cases are:
 *
 * - the requested shader is not loaded yet,
 * - one of its imports is still missing,
 * - WGSL composition failed,
 * - Slang compilation failed,
 * - backend shader-module creation failed.
 */
EPIX_EXPORT struct EPIX_API ShaderCacheError {
    /** @brief The requested shader asset is missing from the cache. */
    struct ShaderNotLoaded {
        assets::AssetId<Shader> id;
    };
    /** @brief WGSL processing failed before backend shader-module creation. */
    struct ProcessShaderError {
        ComposeError error;
    };
    /** @brief At least one imported shader is not available yet. */
    struct ShaderImportNotYetAvailable {
        std::vector<ShaderImport> missing_imports;
    };
    /** @brief Backend shader-module creation failed. */
    struct CreateShaderModule {
        std::string wgpu_message;
    };
    /** @brief Slang compilation failed. */
    struct SlangCompileError {
        /** @brief Step where Slang failed. */
        enum class Stage {
            SessionCreation,
            ModuleLoad,
            Compose,
            Specialize,
            Link,
            CodeGeneration,
            /** @brief The shader has no entry points and cannot be compiled
             *         as a root SPIR-V module.  Use it as an imported library. */
            NoEntryPoints,
        };
        /** @brief Step where the failure happened. */
        Stage stage;
        /** @brief Error text returned by Slang. */
        std::string message;
    };

    // Engine-level configuration errors are distinct from Slang compiler diagnostics.
    struct SpecializationConfigError {
        // A diagnostic position, not a configuration key. Explicit owners from configs are weak.
        struct DefineAt { std::string name; };
        struct ModuleAt {
            std::optional<assets::Handle<Shader>> owner;
            std::string parameter;
        };
        struct EntryAt {
            std::optional<assets::Handle<Shader>> owner;
            std::optional<std::string> entry;
            std::string parameter;
        };
        struct LinkAt { std::string name; };
        using Target = std::variant<DefineAt, ModuleAt, EntryAt, LinkAt>;

        struct AssetOrigin { assets::AssetPath source_asset; };
        struct PipelineOrigin {};
        using Origin = std::variant<AssetOrigin, PipelineOrigin>;
        struct InvalidEntryContext {
            Target target;
            Origin origin;
        };
        struct UnknownTarget {
            Target target;
            Origin origin;
            std::string detail;
        };
        struct AmbiguousTarget {
            Target target;
            Origin origin;
            std::string detail;
        };
        struct DuplicateTarget {
            Target target;  // Resolved target, not either alias.
            Origin origin;                     // One configuration supplied both.
            std::string detail;
        };
        struct MissingParameter {
            Target target;  // Resolved required slot.
        };
        struct WrongKind {
            Target target;
            Origin origin;
            ShaderSpecialization::Kind expected;
            ShaderSpecialization::Kind found;
        };
        struct ConflictingDefaults {
            Target target;  // Resolved subject of the conflict.
            std::string detail;                 // May name multiple asset sources.
        };
        struct UnsupportedConfiguration {
            std::optional<Target> target;  // Supplied position, when one is known.
            std::optional<Origin> origin;  // When attributable.
            std::string detail;
        };
        struct ReflectionUnavailable {
            std::string detail;                 // No proven target to report.
        };
        using Cause = std::variant<InvalidEntryContext, UnknownTarget, AmbiguousTarget,
                                   DuplicateTarget, MissingParameter, WrongKind,
                                   ConflictingDefaults, UnsupportedConfiguration,
                                   ReflectionUnavailable>;
        assets::AssetPath shader;
        std::optional<std::string> entry;
        Cause cause;
    };

    /** @brief The active error value. */
    std::variant<ShaderNotLoaded, ProcessShaderError, ShaderImportNotYetAvailable, CreateShaderModule,
                 SlangCompileError, SpecializationConfigError> data;

    /** @brief Create a `ShaderNotLoaded` error. */
    static ShaderCacheError not_loaded(assets::AssetId<Shader> id) { return {ShaderNotLoaded{id}}; }
    /** @brief Create a `ProcessShaderError`. */
    static ShaderCacheError process_error(ComposeError error) { return {ProcessShaderError{std::move(error)}}; }
    /** @brief Create a `ShaderImportNotYetAvailable` error. */
    static ShaderCacheError import_not_available(std::vector<ShaderImport> missing_imports = {}) {
        return {ShaderImportNotYetAvailable{std::move(missing_imports)}};
    }
    /** @brief Create a `CreateShaderModule` error. */
    static ShaderCacheError create_module_failed(std::string wgpu_message) {
        return {CreateShaderModule{std::move(wgpu_message)}};
    }
    /** @brief Create a `SlangCompileError`. */
    static ShaderCacheError slang_error(SlangCompileError::Stage stage, std::string message) {
        return {SlangCompileError{stage, std::move(message)}};
    }

    /** @brief Returns `true` for errors that may succeed later without changing code.
     *
     * For example, a missing import may become available after another shader is
     * loaded.
     */
    bool is_recoverable() const noexcept {
        return std::holds_alternative<ShaderNotLoaded>(data) ||
               std::holds_alternative<ShaderImportNotYetAvailable>(data);
    }

    /** @brief Build a readable error message. */
    std::string message() const;
};

/** @brief Runtime cache for resolved and compiled shaders.
 *
 * Typical flow:
 *
 * - call `set_shader(...)` when a shader asset is loaded or changed,
 * - call `get(...)` when a pipeline needs a compiled shader variant,
 * - call `remove(...)` or `sync(...)` when assets are removed or events arrive.
 *
 * `ShaderCache` resolves recursive imports, composes WGSL, compiles Slang,
 * caches compiled modules by definition set, and tells you which pipelines need
 * to rebuild when something changes.
 */
EPIX_EXPORT struct EPIX_API ShaderCache {
    /** @brief Callback that turns final WGSL or SPIR-V into a backend shader module. */
    using LoadModuleFn = std::function<std::expected<wgpu::ShaderModule, ShaderCacheError>(
        const wgpu::Device&, const ShaderCacheSource&, ValidateShader)>;

    /** @brief Create a shader cache bound to one device and one backend loader callback. */
    ShaderCache(wgpu::Device device, LoadModuleFn load_module);

    /** @brief Get or build one compiled shader variant.
     *
     * Registers `requester` as a user and may populate the cache, so `get`
     * requires mutable, protected access even though reflection is read-only.
     * In ECS systems, declare that access so the scheduler coordinates it
     * with systems that update shader assets.
     * `shader` is the root shader asset.
     * `specialization` supplies defines, module/entry generic parameters, and
     * link-time scalar constants for this request.
     * Ordinary, unspecialized modules can be shared by multiple entry points.
     * A namespaced Slang entry must use its qualified name (e.g. `Lighting::fill`),
     * which is also the backend export name. Selecting a single entry specializes
     * only that entry; omitting `entry` specializes all defined root entries.
     *
     * The result's module value retains the native handle. Its optional
     * reflection is borrowed: read or copy it before cache access ends and
     * before the variant is invalidated (e.g. by updating an imported shader).
     *
     * If imports are still missing, this returns
     * `ShaderCacheError::import_not_available()` instead of forcing a hard
     * failure.
     */
    std::expected<CompiledShader, ShaderCacheError> get(
        CachedPipelineId requester,
        assets::AssetId<Shader> shader,
        const ShaderSpecializations& specialization = {},
        std::string_view entry = {});

    /** @brief Set ambient defines applied to source shaders when not overridden. */
    void set_global_defines(ShaderSpecializations::Parameters defines);
    /** @brief Read the current ambient global defines. */
    const ShaderSpecializations::Parameters& global_defines() const noexcept { return global_defines_; }

    /** @brief Insert or replace one shader in the cache.
     *
     * This updates import resolution, clears stale compiled variants, and
     * returns pipeline ids that should rebuild.
     */
    std::vector<CachedPipelineId> set_shader(assets::AssetId<Shader> id, Shader shader);
    /** @brief Remove one shader from the cache and return affected pipelines. */
    std::vector<CachedPipelineId> remove(assets::AssetId<Shader> id);

    /** @brief Apply a batch of shader asset events, and return affected pipelines.
     *
     * `Added` and `Modified` publish the asset; `Removed` removes it. `Unused`
     * and `LoadedWithDependencies` are ignored, as in Bevy's pipeline cache.
     *
     * The return value is the full list of pipelines that should rebuild.
     */
    std::vector<CachedPipelineId> sync(utils::input_iterable<assets::AssetEvent<Shader>> events,
                                       const assets::Assets<Shader>& shaders);

   private:
    wgpu::Device device_;
    std::unordered_map<assets::AssetId<Shader>, ShaderData> data_;
    LoadModuleFn load_module_;
    std::unordered_map<assets::AssetId<Shader>, Shader> shaders_;
    std::unordered_map<ShaderImport, assets::AssetId<Shader>> import_path_shaders_;
    std::unordered_map<ShaderImport, std::unordered_set<assets::AssetId<Shader>>> waiting_on_import_;
    ShaderComposer composer_;
    ShaderSpecializations::Parameters global_defines_;

    struct SlangCompiler;
    std::shared_ptr<SlangCompiler> slang_;

    std::vector<CachedPipelineId> clear(assets::AssetId<Shader> id);

    // Register/unregister the secondary import name (asset path from file path)
    // when it differs from the primary import_path.
    void register_import_names(const Shader& shader, assets::AssetId<Shader> id);
    void unregister_import_names(const Shader& shader);

    static std::expected<void, ShaderCacheError> add_import_to_composer(
        ShaderComposer& composer,
        const std::unordered_map<assets::AssetId<Shader>, ShaderData>& data,
        const std::unordered_map<assets::AssetId<Shader>, Shader>& shaders,
        assets::AssetId<Shader> shader_id,
        const ShaderImport& import_ref);
};

}  // namespace epix::shader
