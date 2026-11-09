// The same WGSL material selects its first, second or fallback branch for
// three meshes. Duplicate or incorrectly active branches fail native parsing.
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
#include <vector>

using namespace epix;
struct ConditionalMaterial : sprite_render::Material2d<ConditionalMaterial> {
    std::uint32_t choice=0;
    static shader::ShaderRef fragment_shader() {
        return shader::ShaderRef::from_str("embedded://examples/conditional_material.wgsl");
    }
    static std::expected<void,render::SpecializedMeshPipelineError> specialize(
        render::RenderPipelineDescriptor&,const mesh::MeshVertexBufferLayoutRef&,
        sprite_render::Material2dKey<ConditionalMaterial>);
};
template<>
struct render::render_resource::AsBindGroup<ConditionalMaterial> : render::render_resource::AsBindGroupBase {
    using Data=std::uint32_t;
    using Param=std::tuple<>;
    static constexpr std::string_view label() { return "WGSL conditional material"; }
    static Data bind_group_data(const ConditionalMaterial& material) { return material.choice; }
    static std::vector<wgpu::BindGroupLayoutEntry> layout_entries(const wgpu::Device&,bool) { return {}; }
    static std::expected<render::render_resource::UnpreparedBindGroup,render::render_resource::AsBindGroupError>
    unprepared_bind_group(const wgpu::Device&,const wgpu::BindGroupLayout&,const ConditionalMaterial&,Param&,bool) {
        return render::render_resource::UnpreparedBindGroup{};
    }
};
std::expected<void,render::SpecializedMeshPipelineError> ConditionalMaterial::specialize(
    render::RenderPipelineDescriptor& descriptor,const mesh::MeshVertexBufferLayoutRef&,
    sprite_render::Material2dKey<ConditionalMaterial> key) {
    if(descriptor.fragment) {
        if(key.bind_group_data==0) descriptor.fragment->shader_defs.emplace_back("FIRST");
        if(key.bind_group_data==1) descriptor.fragment->shader_defs.emplace_back("SECOND");
    }
    return {};
}
namespace {
constexpr std::string_view fragment=R"wgsl(
#ifdef FIRST
fn selected_color()->vec4<f32> { return vec4(1.0,0.0,0.0,1.0); }
#else ifdef SECOND
fn selected_color()->vec4<f32> { return vec4(0.0,1.0,0.0,1.0); }
#else
fn selected_color()->vec4<f32> { return vec4(0.0,0.0,1.0,1.0); }
#endif
@fragment fn fragment()->@location(0) vec4<f32> { return selected_color(); }
)wgsl";
void setup(ecs::Commands commands,ecs::ResMut<assets::Assets<mesh::Mesh>> meshes,
           ecs::ResMut<assets::Assets<ConditionalMaterial>> materials) {
    auto projection=camera::OrthographicProjection::default_2d();
    projection.scaling_mode=camera::ScalingMode::FixedVertical{4.5f};
    commands.spawn(camera::Camera2d{},camera::Projection::orthographic(projection),transform::Transform{},
        core_graph::Tonemapping::None,core_graph::DebandDither::Disabled);
    const auto square=meshes->emplace(mesh::Rectangle{1.0f,1.0f}.mesh().build());
    for(std::uint32_t i=0;i<3;++i) commands.spawn(mesh::Mesh2d{square},
        sprite_render::MeshMaterial2d<ConditionalMaterial>{materials->emplace(ConditionalMaterial{.choice=i})},
        transform::Transform::from_xyz(2.2f*(float(i)-1),0,0));
}
} // namespace
int main() {
    auto app=app::App::create();
    window::Window primary;primary.title="WGSL branches: first / second / fallback";primary.size={1280,720};
    app.add_plugins(app::TaskPoolPlugin{},
        window::WindowPlugin{.primary_window=primary,.exit_condition=window::ExitCondition::OnPrimaryClosed},
        input::InputPlugin{},time::TimePlugin{},sdl3::SDL3Plugin{},sdl3::SDL3RenderPlugin{},
        transform::TransformPlugin{},camera::CameraPlugin{},assets::AssetPlugin{},image::ImagePlugin{},
        mesh::MeshPlugin{},sprite::SpritePlugin{},render::FrameCountPlugin{},render::RenderPlugin{},
        core_graph::CoreGraphPlugin{},sprite_render::SpriteRenderPlugin{},
        sprite_render::Material2dPlugin<ConditionalMaterial>{});
    app.resource_mut<assets::EmbeddedAssetRegistry>().insert_asset_static(
        "examples/conditional_material.wgsl",std::as_bytes(std::span{fragment}));
    app.add_systems(app::Startup,ecs::into(setup));
    app.run();
}
