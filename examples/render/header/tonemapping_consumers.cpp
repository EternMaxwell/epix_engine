// Top: source colour. Middle: Reinhard (left) / display transform (right).
// Bottom: Bevy's approximate inverse. All rows are real Material2d consumers.
#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/camera.hpp>
#include <epix/core_graph.hpp>
#include <epix/image.hpp>
#include <epix/input.hpp>
#include <epix/mesh.hpp>
#include <epix/render.hpp>
#include <epix/sdl3/core.hpp>
#include <epix/sdl3/render.hpp>
#include <epix/sprite.hpp>
#include <epix/sprite_render.hpp>
#include <epix/time.hpp>
#include <epix/transform.hpp>
#include <epix/window.hpp>
#include <expected>
#include <span>
#include <string_view>
#include <tuple>
#include <variant>
#include <vector>

using namespace epix;

struct TonemappingConsumerMaterial : sprite_render::Material2d<TonemappingConsumerMaterial> {
    static shader::ShaderRef fragment_shader() {
        return shader::ShaderRef::from_str("embedded://examples/tonemapping_consumers.slang");
    }
    static std::expected<void,render::SpecializedMeshPipelineError> specialize(
        render::RenderPipelineDescriptor& descriptor,const mesh::MeshVertexBufferLayoutRef&,
        sprite_render::Material2dKey<TonemappingConsumerMaterial>);
};

template <>
struct render::render_resource::AsBindGroup<TonemappingConsumerMaterial> : render::render_resource::AsBindGroupBase {
    using Data=std::monostate;
    using Param=std::tuple<>;
    static constexpr std::string_view label() { return "tonemapping consumers"; }
    static Data bind_group_data(const TonemappingConsumerMaterial&) { return {}; }
    static std::vector<wgpu::BindGroupLayoutEntry> layout_entries(const wgpu::Device&,bool) {
        namespace types=render::render_resource::binding_types;
        return {types::texture_3d(wgpu::TextureSampleType::eFloat).build(0,wgpu::ShaderStage::eFragment),
            types::sampler(wgpu::SamplerBindingType::eFiltering).build(1,wgpu::ShaderStage::eFragment)};
    }
    static std::expected<render::render_resource::UnpreparedBindGroup,render::render_resource::AsBindGroupError>
    unprepared_bind_group(const wgpu::Device&,const wgpu::BindGroupLayout&,const TonemappingConsumerMaterial&,Param&,bool) {
        return std::unexpected(render::render_resource::AsBindGroupError{render::render_resource::CreateBindGroupDirectly{}});
    }
    static std::expected<render::render_resource::PreparedBindGroup,render::render_resource::AsBindGroupError>
    as_bind_group(const wgpu::Device& device,const wgpu::BindGroupLayout& layout,const TonemappingConsumerMaterial&,Param&) {
        // None/Reinhard never sample a LUT. Supply the typed unused arguments
        // required by the shared helper; real bundled LUTs have GPU tests.
        const auto texture=device.createTexture(wgpu::TextureDescriptor{}.setDimension(wgpu::TextureDimension::e3D)
            .setSize({1,1,1}).setFormat(wgpu::TextureFormat::eRGBA8Unorm).setUsage(wgpu::TextureUsage::eTextureBinding));
        const auto view=texture.createView();const auto sampler=device.createSampler();
        render::render_resource::PreparedBindGroup prepared;
        prepared.bind_group=device.createBindGroup(wgpu::BindGroupDescriptor{}.setLayout(layout).setEntries(std::array{
            wgpu::BindGroupEntry{}.setBinding(0).setTextureView(view),wgpu::BindGroupEntry{}.setBinding(1).setSampler(sampler)}));
        return prepared;
    }
};

std::expected<void,render::SpecializedMeshPipelineError> TonemappingConsumerMaterial::specialize(
    render::RenderPipelineDescriptor& descriptor,const mesh::MeshVertexBufferLayoutRef&,
    sprite_render::Material2dKey<TonemappingConsumerMaterial>) {
    if(descriptor.fragment) {
        // This consumer chooses its own mapping inside the material; the
        // camera uses None to avoid applying a second post-process mapping.
        std::erase_if(descriptor.fragment->shader_defs,[](const shader::ShaderDefVal& definition) {
            return definition.name.starts_with("TONEMAP_METHOD_");
        });
        descriptor.fragment->shader_defs.emplace_back("TONEMAP_METHOD_REINHARD");
    }
    return {};
}

namespace {
constexpr std::string_view source=R"slang(
import epix.color_operations;
import epix.tonemapping;
import epix.view;
[[vk::binding(0,MATERIAL_BIND_GROUP)]] Texture3D<float4> unused_lut;
[[vk::binding(1,MATERIAL_BIND_GROUP)]] SamplerState unused_sampler;
struct FragmentInput { [[vk::location(2)]] float2 uv; };
epix::view::ColorGrading neutral_grading() {
    epix::view::ColorGrading g;
    g.balance=float3x3(1,0,0,0,1,0,0,0,1);g.saturation=float3(1);g.contrast=float3(1);
    g.gamma=float3(1);g.gain=float3(1);g.lift=float3(0);g.midtone_range=float2(0.2,0.8);
    g.exposure=0;g.hue=0;g.post_saturation=1;return g;
}
[shader("fragment")] float4 fragment(FragmentInput input):SV_Target {
    float hue=floor(min(input.uv.x,0.9999)*12.0)*(6.283185307179586/12.0);
    float4 color=float4(epix::color_operations::hsv_to_rgb(float3(hue,0.75,0.4)),1.0);
    if(input.uv.y<1.0/3.0) return color;
    if(input.uv.y<2.0/3.0) {
        if(input.uv.x<0.5) return epix::tonemapping::tone_mapping(color,neutral_grading(),unused_lut,unused_sampler);
        return float4(epix::tonemapping::somewhat_boring_display_transform(color.rgb),color.a);
    }
    return epix::tonemapping::approximate_inverse_tone_mapping(color,neutral_grading(),unused_lut,unused_sampler);
}
)slang";
void setup(ecs::Commands commands,ecs::ResMut<assets::Assets<mesh::Mesh>> meshes,
           ecs::ResMut<assets::Assets<TonemappingConsumerMaterial>> materials) {
    auto projection=camera::OrthographicProjection::default_2d();
    projection.scaling_mode=camera::ScalingMode::FixedVertical{4.0f};
    commands.spawn(camera::Camera2d{},camera::Projection::orthographic(projection),transform::Transform{},
        core_graph::Tonemapping::None,core_graph::DebandDither::Disabled);
    commands.spawn(mesh::Mesh2d{meshes->emplace(mesh::Rectangle{6.4f,3.2f}.mesh().build())},
        sprite_render::MeshMaterial2d<TonemappingConsumerMaterial>{materials->emplace(TonemappingConsumerMaterial{})},
        transform::Transform{});
}
} // namespace

int main() {
    auto app=app::App::create();
    window::Window primary;primary.title="Tonemapping: source / Reinhard | display transform / inverse";
    primary.size={1000,600};
    app.add_plugins(app::TaskPoolPlugin{},
        window::WindowPlugin{.primary_window=primary,.exit_condition=window::ExitCondition::OnPrimaryClosed},
        input::InputPlugin{},time::TimePlugin{},sdl3::SDL3Plugin{},sdl3::SDL3RenderPlugin{},
        transform::TransformPlugin{},camera::CameraPlugin{},assets::AssetPlugin{},image::ImagePlugin{},
        mesh::MeshPlugin{},sprite::SpritePlugin{},render::FrameCountPlugin{},render::RenderPlugin{},
        core_graph::CoreGraphPlugin{},sprite_render::SpriteRenderPlugin{},
        sprite_render::Material2dPlugin<TonemappingConsumerMaterial>{});
    app.resource_mut<assets::EmbeddedAssetRegistry>().insert_asset_static(
        "examples/tonemapping_consumers.slang",std::as_bytes(std::span{source}));
    app.add_systems(app::Startup,ecs::into(setup));
    app.run();
}
