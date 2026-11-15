#pragma once

#include <epix/pbr/extended_material.hpp>
#include <array>
#include <cstring>

// An ordinary custom base deliberately keeps this generic-composition example
// independent of StandardMaterial and its optional texture/shadow features.
namespace extended_material_demo {
namespace pbr = epix::pbr;
namespace render = epix::render;
namespace rr = render::render_resource;
namespace shader = epix::shader;

struct Base : pbr::Material<Base> {
    glm::vec4 tint{0.12f, 0.24f, 0.6f, 1.0f};
    int swap = 0;
    static shader::ShaderRef fragment_shader() {
        return shader::ShaderRef::from_str("embedded://examples/extended_material/base.slang");
    }
    static bool enable_shadows() { return false; }
    static std::expected<void, render::SpecializedMeshPipelineError> specialize(
        const pbr::MaterialPipeline&, render::RenderPipelineDescriptor&,
        const epix::mesh::MeshVertexBufferLayoutRef&, pbr::MaterialPipelineKey<Base>);
};
struct Extension : pbr::MaterialExtension<Extension> {
    glm::vec4 multiply{0.5f, 0.8f, 0.3f, 1.0f};
    glm::vec4 add{0.1f, 0.03f, 0.2f, 0.0f};
    int swap = 0;
    static shader::ShaderRef fragment_shader() {
        return shader::ShaderRef::from_str("embedded://examples/extended_material/combined.slang");
    }
    static bool enable_shadows() { return false; }
    static std::expected<void, render::SpecializedMeshPipelineError> specialize(
        const pbr::MaterialExtensionPipeline&, render::RenderPipelineDescriptor&,
        const epix::mesh::MeshVertexBufferLayoutRef&, pbr::MaterialExtensionKey<Extension>);
};

inline constexpr std::string_view base_fragment = R"slang(
struct BaseValues { float4 tint; };
[[vk::binding(0,3)]] ConstantBuffer<BaseValues> base_values;
[shader("fragment")] float4 fragment() : SV_Target0 {
    float3 tint = base_values.tint.rgb;
#ifdef BASE_SWAP
    tint = tint.bgr;
#endif
    return float4(tint, 1.0);
}
)slang";
inline constexpr std::string_view combined_fragment = R"slang(
struct BaseValues { float4 tint; };
struct ExtensionValues { float4 multiply; float4 add; };
[[vk::binding(0,3)]] ConstantBuffer<BaseValues> base_values;
[[vk::binding(100,3)]] ConstantBuffer<ExtensionValues> extension_values;
[shader("fragment")] float4 fragment() : SV_Target0 {
    float3 tint = base_values.tint.rgb;
#ifdef BASE_SWAP
    tint = tint.bgr;
#endif
    float3 result = saturate(tint * extension_values.multiply.rgb + extension_values.add.rgb);
#ifdef EXTENSION_SWAP
    result = result.gbr;
#endif
    return float4(result, 1.0);
}
)slang";

inline void register_shaders(epix::app::App& app) {
    auto& embedded = app.resource_mut<epix::assets::EmbeddedAssetRegistry>();
    embedded.insert_asset_static("examples/extended_material/base.slang", std::as_bytes(std::span{base_fragment}));
    embedded.insert_asset_static("examples/extended_material/combined.slang", std::as_bytes(std::span{combined_fragment}));
}
}  // namespace extended_material_demo

namespace epix::render::render_resource {
template <> struct AsBindGroup<extended_material_demo::Base> : AsBindGroupBase {
    using Data = int;
    using Param = std::tuple<>;
    static std::string_view label() { return "extension demo base"; }
    static Data bind_group_data(const extended_material_demo::Base& base) { return base.swap; }
    static std::vector<wgpu::BindGroupLayoutEntry> layout_entries(const wgpu::Device&, bool) {
        return {binding_types::uniform_buffer(false, 16).build(0, wgpu::ShaderStage::eFragment)};
    }
    static std::expected<UnpreparedBindGroup, AsBindGroupError> unprepared_bind_group(
        const wgpu::Device&, const wgpu::BindGroupLayout&, const extended_material_demo::Base& base, Param&, bool) {
        std::vector<std::byte> bytes(16);
        std::memcpy(bytes.data(), &base.tint, bytes.size());
        UnpreparedBindGroup group;
        group.bindings.push_back(0, OwnedData{std::move(bytes)});
        return group;
    }
};
template <> struct AsBindGroup<extended_material_demo::Extension> : AsBindGroupBase {
    using Data = int;
    using Param = std::tuple<>;
    static std::string_view label() { return "extension demo combined"; }
    static Data bind_group_data(const extended_material_demo::Extension& extension) { return extension.swap; }
    static std::vector<wgpu::BindGroupLayoutEntry> layout_entries(const wgpu::Device&, bool) {
        return {binding_types::uniform_buffer(false, 32).build(100, wgpu::ShaderStage::eFragment)};
    }
    static std::expected<UnpreparedBindGroup, AsBindGroupError> unprepared_bind_group(
        const wgpu::Device&, const wgpu::BindGroupLayout&, const extended_material_demo::Extension& extension,
        Param&, bool) {
        std::vector<std::byte> bytes(32);
        std::memcpy(bytes.data(), &extension.multiply, 16);
        std::memcpy(bytes.data() + 16, &extension.add, 16);
        UnpreparedBindGroup group;
        group.bindings.push_back(100, OwnedData{std::move(bytes)});
        return group;
    }
};
}  // namespace epix::render::render_resource

namespace extended_material_demo {
using Combined = pbr::ExtendedMaterial<Base, Extension>;

inline std::array<Combined, 3> materials() {
    return {Combined{},
        Combined{.base = Base{.tint = {0.7f, 0.16f, 0.08f, 1}, .swap = 1},
                 .extension = Extension{.multiply = {0.3f, 0.6f, 0.9f, 1}, .add = {0.02f, 0.13f, 0.04f, 0}, .swap = 1}},
        Combined{.base = Base{.tint = {0.05f, 0.65f, 0.2f, 1}},
                 .extension = Extension{.multiply = {0.8f, 0.4f, 0.6f, 1}, .add = {0.03f, 0.11f, 0.07f, 0}}}};
}

inline std::expected<void, render::SpecializedMeshPipelineError> Base::specialize(
    const pbr::MaterialPipeline&, render::RenderPipelineDescriptor& descriptor,
    const epix::mesh::MeshVertexBufferLayoutRef&, pbr::MaterialPipelineKey<Base> key) {
    descriptor.label += " base";
    if (descriptor.fragment && key.bind_group_data) descriptor.fragment->shader_defs.emplace_back("BASE_SWAP");
    return {};
}
inline std::expected<void, render::SpecializedMeshPipelineError> Extension::specialize(
    const pbr::MaterialExtensionPipeline&, render::RenderPipelineDescriptor& descriptor,
    const epix::mesh::MeshVertexBufferLayoutRef&, pbr::MaterialExtensionKey<Extension> key) {
    descriptor.label += " extension";
    if (descriptor.fragment && key.bind_group_data) descriptor.fragment->shader_defs.emplace_back("EXTENSION_SWAP");
    return {};
}
static_assert(pbr::MaterialImpl<Combined>);
static_assert(rr::AsBindGroupDataKey<Combined>);
}  // namespace extended_material_demo
