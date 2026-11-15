#include <epix/pbr/forward_decal_material.hpp>
#include <epix/pbr/material_plugin.hpp>
#include <gtest/gtest.h>

#include <bit>
#include <limits>

namespace forward_decal_test {
namespace pbr = epix::pbr;
namespace render = epix::render;
namespace rr = render::render_resource;
using Extension = pbr::ForwardDecalMaterialExt;
using Uniform = pbr::ForwardDecalMaterialExtUniform;
using Group = rr::AsBindGroup<Extension>;

// Independent ordinary base material: no StandardMaterial or decal plugin.
struct Base : pbr::Material<Base> {};
struct NotMaterial {};
}  // namespace forward_decal_test

template <>
struct epix::render::render_resource::AsBindGroup<forward_decal_test::Base> : AsBindGroupBase {
    using Data = std::monostate;
    using Param = std::tuple<>;
    static std::string_view label() { return "forward decal test base"; }
    static Data bind_group_data(const forward_decal_test::Base&) { return {}; }
    static std::vector<wgpu::BindGroupLayoutEntry> layout_entries(const wgpu::Device&, bool) { return {}; }
    static std::expected<UnpreparedBindGroup, AsBindGroupError> unprepared_bind_group(
        const wgpu::Device&, const wgpu::BindGroupLayout&, const forward_decal_test::Base&, Param&, bool) {
        return UnpreparedBindGroup{};
    }
};

namespace forward_decal_test {
template <typename B>
concept CanDecal = requires { typename pbr::ForwardDecalMaterial<B>; };
using Material = pbr::ForwardDecalMaterial<Base>;
static_assert(pbr::MaterialExtensionImpl<Extension>);
static_assert(rr::AsBindGroupImpl<Extension>);
static_assert(rr::AsBindGroupDataKey<Extension>);
static_assert(rr::ShaderWritable<Uniform> && rr::ShaderReadable<Uniform>);
static_assert(rr::ShaderTypeInfo<Uniform>::shader_size == 4);
static_assert(sizeof(Uniform) == 4);
static_assert(CanDecal<Base> && !CanDecal<NotMaterial> && !CanDecal<Extension>);
static_assert(std::same_as<Material, pbr::ExtendedMaterial<Base, Extension>>);
static_assert(pbr::MaterialImpl<Material>);
static_assert(requires(pbr::MaterialPlugin<Material> plugin, epix::app::App& app) { plugin.attach(app); });
static_assert(std::same_as<Group::Data, std::monostate>);
static_assert(std::same_as<Group::Param, std::tuple<epix::ecs::Res<render::RenderAssets<render::texture::GpuImage>>,
    epix::ecs::Res<render::texture::FallbackImage>, epix::ecs::Res<render::RenderAssets<render::GpuShaderStorageBuffer>>>>);

TEST(ForwardDecalMaterial, DefaultsAndExtensionHooksMatchNative) {
    EXPECT_EQ(Extension{}.depth_fade_factor, 8.0f);
    EXPECT_EQ(Uniform{}.inv_depth_fade_factor, 0.0f);
    ASSERT_TRUE(Extension::alpha_mode());
    EXPECT_EQ(*Extension::alpha_mode(), render::AlphaMode::blend());
    EXPECT_TRUE(Extension::enable_prepass()); EXPECT_FALSE(Extension::enable_shadows());
    EXPECT_TRUE(Extension::vertex_shader().is_default()); EXPECT_TRUE(Extension::fragment_shader().is_default());
    EXPECT_TRUE(Extension::prepass_vertex_shader().is_default());
    EXPECT_TRUE(Extension::prepass_fragment_shader().is_default());
    EXPECT_TRUE(Extension::deferred_vertex_shader().is_default());
    EXPECT_TRUE(Extension::deferred_fragment_shader().is_default());
    EXPECT_EQ(Material{}.alpha_mode(), render::AlphaMode::blend());
    EXPECT_FALSE(Material::enable_shadows()); EXPECT_TRUE(Material::enable_prepass());
}

TEST(ForwardDecalMaterial, ConversionClampsNegativeZeroTinyAndNanWithoutClampingLargeValues) {
    const render::RenderAssets<render::texture::GpuImage> images;
    const auto check = [&](float factor, float expected) {
        const auto value = rr::as_bind_group_shader_type<Uniform>(Extension{.depth_fade_factor = factor}, images);
        EXPECT_EQ(std::bit_cast<std::uint32_t>(value.inv_depth_fade_factor),
                  std::bit_cast<std::uint32_t>(expected)) << factor;
    };
    for (const auto factor : {-10.0f, -0.0f, 0.0f, 0.0001f, 0.001f,
                             std::numeric_limits<float>::denorm_min(),
                             -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()})
        check(factor, 1.0f / 0.001f);
    check(8.0f, 0.125f); check(2.0f, 0.5f); check(0.25f, 4.0f);
    check(std::numeric_limits<float>::infinity(), 0.0f);
    check(std::numeric_limits<float>::max(), 1.0f / std::numeric_limits<float>::max());
}

TEST(ForwardDecalMaterial, UniformEncodingIsExactlyOneFloat) {
    const Uniform uniform{0.125f};
    std::array<std::uint8_t, 8> bytes; bytes.fill(0xA5);
    rr::ShaderTypeInfo<Uniform>::write_into(uniform, std::span{bytes}.first(4));
    EXPECT_EQ((std::bit_cast<std::array<std::uint8_t, 4>>(uniform.inv_depth_fade_factor)),
              (std::array<std::uint8_t, 4>{bytes[0], bytes[1], bytes[2], bytes[3]}));
    for (unsigned index = 4; index < bytes.size(); ++index) EXPECT_EQ(bytes[index], 0xA5);
    const auto decoded = rr::ShaderTypeInfo<Uniform>::read_from(std::span{bytes}.first(4));
    ASSERT_TRUE(decoded); EXPECT_EQ(decoded->inv_depth_fade_factor, 0.125f);
    EXPECT_FALSE(rr::ShaderTypeInfo<Uniform>::read_from(std::span{bytes}.first(3)));
    EXPECT_THROW(rr::ShaderTypeInfo<Uniform>::write_into(uniform, std::span{bytes}.first(3)), std::out_of_range);
}

TEST(ForwardDecalMaterial, LayoutKeepsUniformBinding200WithoutBindlessOrDynamicOffsets) {
    for (bool force : {false, true}) {
        const auto entries = Group::layout_entries({}, force);
        ASSERT_EQ(entries.size(), 1u); const auto& entry = entries.front();
        EXPECT_EQ(entry.binding, 200u);
        EXPECT_EQ(entry.visibility, wgpu::ShaderStage::eVertex | wgpu::ShaderStage::eFragment | wgpu::ShaderStage::eCompute);
        EXPECT_EQ(entry.buffer.type, wgpu::BufferBindingType::eUniform);
        EXPECT_FALSE(entry.buffer.hasDynamicOffset); EXPECT_EQ(entry.buffer.minBindingSize, 4u);
    }
    EXPECT_FALSE(Group::bindless_slot_count()); EXPECT_FALSE(Group::bindless_descriptor());
    EXPECT_TRUE(Group::bindless_supported({}));
    EXPECT_EQ(Group::label(), "ForwardDecalMaterialExt");
    EXPECT_EQ(Group::bind_group_data(Extension{}), Group::bind_group_data(Extension{.depth_fade_factor = 0.25f}));
}

TEST(ForwardDecalMaterial, SpecializationPreservesDepthWritesShadersAndPriorDefinitions) {
    render::RenderPipelineDescriptor descriptor;
    descriptor.label = "base pipeline";
    descriptor.depth_stencil = wgpu::DepthStencilState().setFormat(wgpu::TextureFormat::eDepth32Float)
        .setDepthWriteEnabled(wgpu::OptionalBool::eTrue).setDepthCompare(wgpu::CompareFunction::eGreaterEqual);
    descriptor.vertex.shader_defs.emplace_back("EXISTING_VERTEX");
    descriptor.fragment.emplace(); descriptor.fragment->shader_defs.emplace_back("EXISTING_FRAGMENT");
    const auto vertex_shader = descriptor.vertex.shader.id();
    const auto fragment_shader = descriptor.fragment->shader.id();
    ASSERT_TRUE(Extension::specialize({}, descriptor, {}, {}));
    EXPECT_EQ(descriptor.label, "forward_decal_base pipeline");
    EXPECT_EQ(descriptor.depth_stencil->depthCompare, wgpu::CompareFunction::eAlways);
    EXPECT_EQ(descriptor.depth_stencil->depthWriteEnabled, wgpu::OptionalBool::eTrue);
    EXPECT_EQ(descriptor.depth_stencil->format, wgpu::TextureFormat::eDepth32Float);
    ASSERT_EQ(descriptor.vertex.shader_defs.size(), 2u);
    EXPECT_EQ(descriptor.vertex.shader_defs[0].name, "EXISTING_VERTEX");
    EXPECT_EQ(descriptor.vertex.shader_defs[1].name, "FORWARD_DECAL");
    ASSERT_EQ(descriptor.fragment->shader_defs.size(), 2u);
    EXPECT_EQ(descriptor.fragment->shader_defs[0].name, "EXISTING_FRAGMENT");
    EXPECT_EQ(descriptor.fragment->shader_defs[1].name, "FORWARD_DECAL");
    EXPECT_EQ(descriptor.vertex.shader.id(), vertex_shader);
    EXPECT_EQ(descriptor.fragment->shader.id(), fragment_shader);
}

TEST(ForwardDecalMaterial, SpecializationAllowsAbsentFragmentAndAbsentLabel) {
    render::RenderPipelineDescriptor descriptor;
    descriptor.depth_stencil.emplace();
    ASSERT_TRUE(Extension::specialize({}, descriptor, {}, {}));
    EXPECT_TRUE(descriptor.label.empty()); EXPECT_FALSE(descriptor.fragment);
    ASSERT_EQ(descriptor.vertex.shader_defs.size(), 1u);
    EXPECT_EQ(descriptor.vertex.shader_defs[0].name, "FORWARD_DECAL");
}

TEST(ForwardDecalMaterial, SpecializationRejectsMissingDepthBeforeOtherMutation) {
    render::RenderPipelineDescriptor descriptor; descriptor.label = "untouched";
    EXPECT_THROW((void)Extension::specialize({}, descriptor, {}, {}), std::bad_optional_access);
    EXPECT_EQ(descriptor.label, "untouched"); EXPECT_TRUE(descriptor.vertex.shader_defs.empty());
}

TEST(ForwardDecalMaterial, GenericSpecializationRunsTheExtensionOnAnOrdinaryBase) {
    pbr::MaterialPipeline pipeline; render::RenderPipelineDescriptor descriptor;
    descriptor.label = "generic"; descriptor.depth_stencil.emplace();
    ASSERT_TRUE(Material::specialize(pipeline, descriptor, {}, {}));
    EXPECT_EQ(descriptor.label, "forward_decal_generic");
    EXPECT_EQ(descriptor.depth_stencil->depthCompare, wgpu::CompareFunction::eAlways);
    const auto entries = rr::AsBindGroup<Material>::layout_entries({}, false);
    ASSERT_EQ(entries.size(), 1u); EXPECT_EQ(entries[0].binding, 200u);
}
}  // namespace forward_decal_test
