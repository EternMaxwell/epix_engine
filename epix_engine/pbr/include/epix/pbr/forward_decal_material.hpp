#pragma once

#ifndef EPIX_CXX_MODULE
#include <array>
#include <cmath>
#include <epix/pbr/extended_material.hpp>
#include <epix/render/as_bind_group_shader_type.hpp>
#include <epix/render/storage.hpp>
#endif

namespace epix::pbr {

/** @brief Shader record for ForwardDecalMaterialExt (Bevy decal/forward.rs).
 * One encoded float at binding200; it is not a padded sixteen-byte record. */
EPIX_EXPORT struct ForwardDecalMaterialExtUniform {
    float inv_depth_fade_factor = 0.0f;
};

/** @brief Material-only forward-decal extension. Full decal rendering also
 * requires the decal component/plugin and a camera depth prepass. */
EPIX_EXPORT struct ForwardDecalMaterialExt : MaterialExtension<ForwardDecalMaterialExt> {
    /** @brief Distance threshold for surface blending, in meters. */
    float depth_fade_factor = 8.0f;

    static std::optional<render::AlphaMode> alpha_mode() { return render::AlphaMode::blend(); }
    static bool enable_shadows() { return false; }
    static std::expected<void, render::SpecializedMeshPipelineError> specialize(
        const MaterialExtensionPipeline&, render::RenderPipelineDescriptor& descriptor,
        const mesh::MeshVertexBufferLayoutRef&, MaterialExtensionKey<ForwardDecalMaterialExt>);
};

}  // namespace epix::pbr

namespace epix::render::render_resource {

template <>
struct ShaderTypeInfo<pbr::ForwardDecalMaterialExtUniform> : RawShaderType<pbr::ForwardDecalMaterialExtUniform> {};

template <>
struct AsBindGroupShaderType<pbr::ForwardDecalMaterialExt, pbr::ForwardDecalMaterialExtUniform> {
    static pbr::ForwardDecalMaterialExtUniform as_bind_group_shader_type(
        const pbr::ForwardDecalMaterialExt& material, const RenderAssets<texture::GpuImage>&) {
        // Rust f32::max returns the non-NaN operand. std::max would propagate
        // NaN from the first operand; fmax preserves the native contract.
        return {1.0f / std::fmax(material.depth_fade_factor, 0.001f)};
    }
};

template <>
struct AsBindGroup<pbr::ForwardDecalMaterialExt> : AsBindGroupBase {
    using Data = std::monostate;
    // Bevy's derive retains all three system parameters, even without images.
    using Param = std::tuple<ecs::Res<RenderAssets<texture::GpuImage>>, ecs::Res<texture::FallbackImage>,
                             ecs::Res<RenderAssets<GpuShaderStorageBuffer>>>;

    static constexpr std::string_view label() { return "ForwardDecalMaterialExt"; }
    static Data bind_group_data(const pbr::ForwardDecalMaterialExt&) { return {}; }
    static std::vector<wgpu::BindGroupLayoutEntry> layout_entries(const wgpu::Device&, bool) {
        constexpr auto size = ShaderTypeInfo<pbr::ForwardDecalMaterialExtUniform>::shader_size;
        return {binding_types::uniform_buffer(false, size).build(
            200, wgpu::ShaderStage::eVertex | wgpu::ShaderStage::eFragment | wgpu::ShaderStage::eCompute)};
    }

    static std::expected<UnpreparedBindGroup, AsBindGroupError> unprepared_bind_group(
        const wgpu::Device& device, const wgpu::BindGroupLayout&, const pbr::ForwardDecalMaterialExt& material,
        Param& param, bool) {
        const auto uniform = as_bind_group_shader_type<pbr::ForwardDecalMaterialExtUniform>(
            material, std::get<0>(param).get());
        std::array<std::uint8_t, ShaderTypeInfo<pbr::ForwardDecalMaterialExtUniform>::shader_size> encoded;
        ShaderTypeInfo<pbr::ForwardDecalMaterialExtUniform>::write_into(uniform, encoded);
        auto buffer = create_buffer_with_data(device, std::as_bytes(std::span{encoded}), wgpu::BufferUsage::eUniform);
        BindingResources resources;
        resources.push_back(200, BindingResources::buffer(std::move(buffer)));
        return UnpreparedBindGroup{std::move(resources)};
    }
};

}  // namespace epix::render::render_resource

namespace epix::pbr {

/** @brief A base material extended with native forward-decal properties.
 * The base still supplies the shaders; it must implement decal projection. */
EPIX_EXPORT template <MaterialImpl B>
using ForwardDecalMaterial = ExtendedMaterial<B, ForwardDecalMaterialExt>;

inline std::expected<void, render::SpecializedMeshPipelineError> ForwardDecalMaterialExt::specialize(
    const MaterialExtensionPipeline&, render::RenderPipelineDescriptor& descriptor,
    const mesh::MeshVertexBufferLayoutRef&, MaterialExtensionKey<ForwardDecalMaterialExt>) {
    descriptor.depth_stencil.value().depthCompare = wgpu::CompareFunction::eAlways;
    descriptor.vertex.shader_defs.emplace_back("FORWARD_DECAL");
    if (descriptor.fragment) descriptor.fragment->shader_defs.emplace_back("FORWARD_DECAL");
    // Pipeline descriptors use an empty string for the absent native label.
    if (!descriptor.label.empty()) descriptor.label = "forward_decal_" + descriptor.label;
    return {};
}

}  // namespace epix::pbr
