#pragma once

#ifndef EPIX_CXX_MODULE
#include <algorithm>
#include <concepts>
#include <epix/pbr/material.hpp>
#include <functional>
#include <optional>
#include <tuple>
#include <unordered_set>
#include <utility>
#endif

namespace epix::pbr {

/** @brief Mesh pipeline exposed to an extension, after base specialization
 * (Bevy `MaterialExtensionPipeline`). */
EPIX_EXPORT struct MaterialExtensionPipeline {
    MeshPipeline mesh_pipeline;
};

/** @brief The mesh key and the extension's own associated binding data. Like
 * MaterialPipelineKey, this carrier is named before its CRTP trait is complete. */
EPIX_EXPORT template <typename E>
struct MaterialExtensionKey {
    MeshPipelineKey mesh_key{};
    typename MaterialData<E>::type bind_group_data{};
};

/** @brief CRTP defaults for Bevy's MaterialExtension trait. Specialize
 * AsBindGroup<E> as for a Material; only override the hooks the extension needs.
 * Meshlet hooks are outside the port's non-meshlet material architecture. */
EPIX_EXPORT template <typename E>
struct MaterialExtension : render::render_resource::AsBindGroupBase {
    using BindGroup = render::render_resource::AsBindGroup<E>;

    static std::optional<render::render_resource::BindlessSlabResourceLimit> bindless_slot_count()
        requires requires {
            { BindGroup::bindless_slot_count() }
                -> std::same_as<std::optional<render::render_resource::BindlessSlabResourceLimit>>;
        }
    {
        return BindGroup::bindless_slot_count();
    }
    static std::optional<render::render_resource::BindlessDescriptor> bindless_descriptor()
        requires requires {
            { BindGroup::bindless_descriptor() }
                -> std::same_as<std::optional<render::render_resource::BindlessDescriptor>>;
        }
    {
        return BindGroup::bindless_descriptor();
    }
    static bool bindless_supported(const wgpu::Device& device)
        requires requires {
            { BindGroup::bindless_supported(device) } -> std::same_as<bool>;
        }
    {
        return BindGroup::bindless_supported(device);
    }

    static shader::ShaderRef vertex_shader() { return {}; }
    static shader::ShaderRef fragment_shader() { return {}; }
    static shader::ShaderRef prepass_vertex_shader() { return {}; }
    static shader::ShaderRef prepass_fragment_shader() { return {}; }
    static shader::ShaderRef deferred_vertex_shader() { return {}; }
    static shader::ShaderRef deferred_fragment_shader() { return {}; }
    static std::optional<render::AlphaMode> alpha_mode() { return std::nullopt; }
    static bool enable_prepass() { return true; }
    static bool enable_shadows() { return true; }
    static std::expected<void, render::SpecializedMeshPipelineError> specialize(
        const MaterialExtensionPipeline&, render::RenderPipelineDescriptor&,
        const mesh::MeshVertexBufferLayoutRef&, MaterialExtensionKey<E>) {
        return {};
    }
};

/** @brief Exact extension trait, separate from the plugin's Clone/Eq/Hash
 * associated-data bound. Invalid hooks are rejected at declaration level. */
EPIX_EXPORT template <typename E>
concept MaterialExtensionImpl = render::render_resource::AsBindGroupImpl<E> &&
    std::derived_from<E, MaterialExtension<E>> && assets::Asset<E> && std::copy_constructible<E> &&
    requires(const MaterialExtensionPipeline& pipeline, render::RenderPipelineDescriptor& descriptor,
             const mesh::MeshVertexBufferLayoutRef& layout, MaterialExtensionKey<E> key) {
        { E::vertex_shader() } -> std::same_as<shader::ShaderRef>;
        { E::fragment_shader() } -> std::same_as<shader::ShaderRef>;
        { E::prepass_vertex_shader() } -> std::same_as<shader::ShaderRef>;
        { E::prepass_fragment_shader() } -> std::same_as<shader::ShaderRef>;
        { E::deferred_vertex_shader() } -> std::same_as<shader::ShaderRef>;
        { E::deferred_fragment_shader() } -> std::same_as<shader::ShaderRef>;
        { E::alpha_mode() } -> std::same_as<std::optional<render::AlphaMode>>;
        { E::enable_prepass() } -> std::same_as<bool>;
        { E::enable_shadows() } -> std::same_as<bool>;
        { E::specialize(pipeline, descriptor, layout, std::move(key)) }
            -> std::same_as<std::expected<void, render::SpecializedMeshPipelineError>>;
    };

/** @brief Member-wise associated data. Native's packed representation is not a
 * GPU record; C++ uses ordinary members, equality and hashing, not packed access. */
EPIX_EXPORT template <typename B, typename E>
struct MaterialExtensionBindGroupData {
    B base;
    E extension;

    bool operator==(const MaterialExtensionBindGroupData&) const = default;
};

/** @brief An owned base material plus extension (Bevy ExtendedMaterial).
 * Each shader falls back independently; flags belong to the extension, while
 * render method, bias and transmission-texture use belong to the base. */
EPIX_EXPORT template <MaterialImpl B, MaterialExtensionImpl E>
struct ExtendedMaterial : Material<ExtendedMaterial<B, E>> {
    B base;
    E extension;

    static shader::ShaderRef vertex_shader() {
        auto shader = E::vertex_shader();
        return shader.is_default() ? B::vertex_shader() : std::move(shader);
    }
    static shader::ShaderRef fragment_shader() {
        auto shader = E::fragment_shader();
        return shader.is_default() ? B::fragment_shader() : std::move(shader);
    }
    static shader::ShaderRef prepass_vertex_shader() {
        auto shader = E::prepass_vertex_shader();
        return shader.is_default() ? B::prepass_vertex_shader() : std::move(shader);
    }
    static shader::ShaderRef prepass_fragment_shader() {
        auto shader = E::prepass_fragment_shader();
        return shader.is_default() ? B::prepass_fragment_shader() : std::move(shader);
    }
    static shader::ShaderRef deferred_vertex_shader() {
        auto shader = E::deferred_vertex_shader();
        return shader.is_default() ? B::deferred_vertex_shader() : std::move(shader);
    }
    static shader::ShaderRef deferred_fragment_shader() {
        auto shader = E::deferred_fragment_shader();
        return shader.is_default() ? B::deferred_fragment_shader() : std::move(shader);
    }
    render::AlphaMode alpha_mode() const {
        auto mode = E::alpha_mode();
        return mode ? *mode : base.alpha_mode();
    }
    OpaqueRendererMethod opaque_render_method() const { return base.opaque_render_method(); }
    float depth_bias() const { return base.depth_bias(); }
    bool reads_view_transmission_texture() const { return base.reads_view_transmission_texture(); }
    static bool enable_prepass() { return E::enable_prepass(); }
    static bool enable_shadows() { return E::enable_shadows(); }

    static std::expected<void, render::SpecializedMeshPipelineError> specialize(
        const MaterialPipeline& pipeline, render::RenderPipelineDescriptor& descriptor,
        const mesh::MeshVertexBufferLayoutRef& layout, MaterialPipelineKey<ExtendedMaterial> key);

    // Neither field in Bevy's Asset derive is marked #[dependency]. Do not
    // recursively forward the components' dependency visitors.
    void visit_dependencies(utils::function_ref<void(assets::UntypedAssetId)>) const {}
};

}  // namespace epix::pbr

template <typename B, typename E>
    requires requires(const B& base, const E& extension) {
        { std::hash<B>{}(base) } -> std::convertible_to<std::size_t>;
        { std::hash<E>{}(extension) } -> std::convertible_to<std::size_t>;
    }
struct std::hash<epix::pbr::MaterialExtensionBindGroupData<B, E>> {
    std::size_t operator()(const epix::pbr::MaterialExtensionBindGroupData<B, E>& data) const {
        const auto base = std::hash<B>{}(data.base);
        return base ^ (std::hash<E>{}(data.extension) + 0x9e3779b9 + (base << 6) + (base >> 2));
    }
};

namespace epix::render::render_resource {

/** @brief Native ordered base/extension binding composition. Only layout
 * entries deduplicate; owned resources, buffers and index tables concatenate. */
EPIX_EXPORT template <pbr::MaterialImpl B, pbr::MaterialExtensionImpl E>
struct AsBindGroup<pbr::ExtendedMaterial<B, E>> : AsBindGroupBase {
    using Component = pbr::ExtendedMaterial<B, E>;
    using Base = AsBindGroup<B>;
    using Extension = AsBindGroup<E>;
    using Data = pbr::MaterialExtensionBindGroupData<typename Base::Data, typename Extension::Data>;
    using Param = std::tuple<typename Base::Param, typename Extension::Param>;

    static std::optional<BindlessSlabResourceLimit> bindless_slot_count() {
        const auto base = Base::bindless_slot_count();
        if (!base) return std::nullopt;
        const auto extension = Extension::bindless_slot_count();
        if (!extension) return std::nullopt;
        if (!base->custom) return extension;
        if (!extension->custom) return base;
        return BindlessSlabResourceLimit{std::min(*base->custom, *extension->custom)};
    }
    static bool bindless_supported(const wgpu::Device& device) {
        return Base::bindless_supported(device) && Extension::bindless_supported(device);
    }
    static std::string_view label() { return Extension::label(); }
    static Data bind_group_data(const Component& component) {
        return {Base::bind_group_data(component.base), Extension::bind_group_data(component.extension)};
    }
    static std::expected<UnpreparedBindGroup, AsBindGroupError> unprepared_bind_group(
        const wgpu::Device& device, const wgpu::BindGroupLayout& layout, const Component& component,
        Param& param, bool force_no_bindless) {
        force_no_bindless = force_no_bindless || !bindless_slot_count();
        auto base = Base::unprepared_bind_group(device, layout, component.base, std::get<0>(param), force_no_bindless);
        if (!base) return std::unexpected(std::move(base.error()));
        auto extension = Extension::unprepared_bind_group(
            device, layout, component.extension, std::get<1>(param), force_no_bindless);
        if (!extension) return std::unexpected(std::move(extension.error()));
        for (auto& [binding, resource] : extension->bindings.resources_mut())
            base->bindings.push_back(binding, std::move(resource));
        return std::move(*base);
    }
    static std::vector<wgpu::BindGroupLayoutEntry> layout_entries(const wgpu::Device& device, bool force_no_bindless) {
        force_no_bindless = force_no_bindless || !bindless_slot_count();
        auto base = Base::layout_entries(device, force_no_bindless);
        auto extension = Extension::layout_entries(device, force_no_bindless);
        std::unordered_set<std::uint32_t> seen;
        std::vector<wgpu::BindGroupLayoutEntry> entries;
        entries.reserve(base.size() + extension.size());
        for (auto& entry : base)
            if (seen.insert(entry.binding).second) entries.push_back(std::move(entry));
        for (auto& entry : extension)
            if (seen.insert(entry.binding).second) entries.push_back(std::move(entry));
        return entries;
    }
    static std::optional<BindlessDescriptor> bindless_descriptor() {
        auto base = Base::bindless_descriptor();
        if (!base) return std::nullopt;
        auto extension = Extension::bindless_descriptor();
        if (!extension) return std::nullopt;
        base->buffers.insert(base->buffers.end(), extension->buffers.begin(), extension->buffers.end());
        base->index_tables.insert(base->index_tables.end(), extension->index_tables.begin(), extension->index_tables.end());
        base->resources.resize(std::max(base->resources.size(), extension->resources.size()), BindlessResourceType::None);
        for (std::size_t index = 0; index < extension->resources.size(); ++index)
            if (base->resources[index] == BindlessResourceType::None) base->resources[index] = extension->resources[index];
        return base;
    }
};

}  // namespace epix::render::render_resource

namespace epix::pbr {

template <MaterialImpl B, MaterialExtensionImpl E>
std::expected<void, render::SpecializedMeshPipelineError> ExtendedMaterial<B, E>::specialize(
    const MaterialPipeline& pipeline, render::RenderPipelineDescriptor& descriptor,
    const mesh::MeshVertexBufferLayoutRef& layout, MaterialPipelineKey<ExtendedMaterial> key) {
    auto base_result = B::specialize(pipeline, descriptor, layout,
                                    MaterialPipelineKey<B>{key.mesh_key, std::move(key.bind_group_data.base)});
    if (!base_result) return std::unexpected(std::move(base_result.error()));
    return E::specialize(MaterialExtensionPipeline{pipeline.mesh_pipeline}, descriptor, layout,
                         MaterialExtensionKey<E>{key.mesh_key, std::move(key.bind_group_data.extension)});
}

}  // namespace epix::pbr
