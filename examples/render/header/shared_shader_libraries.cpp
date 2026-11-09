// Twelve hue bands: direct HSV conversion above, RGB->HSV->RGB below.
// Both rows import RenderPlugin's shared colour library; bindless is imported
// with its feature disabled. Active binding arrays have separate GPU tests.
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

struct SharedColorMaterial : sprite_render::Material2d<SharedColorMaterial> {
    static shader::ShaderRef fragment_shader() {
        return shader::ShaderRef::from_str("embedded://examples/shared_color_libraries.slang");
    }
};

template <>
struct render::render_resource::AsBindGroup<SharedColorMaterial> : render::render_resource::AsBindGroupBase {
    using Data = std::monostate;
    using Param = std::tuple<>;
    static constexpr std::string_view label() { return "shared colour libraries"; }
    static std::vector<wgpu::BindGroupLayoutEntry> layout_entries(const wgpu::Device&, bool) { return {}; }
    static Data bind_group_data(const SharedColorMaterial&) { return {}; }
    static std::expected<render::render_resource::UnpreparedBindGroup, render::render_resource::AsBindGroupError>
    unprepared_bind_group(const wgpu::Device&, const wgpu::BindGroupLayout&, const SharedColorMaterial&, Param&, bool) {
        return render::render_resource::UnpreparedBindGroup{};
    }
};

namespace {
constexpr std::string_view source = R"slang(
import epix.bindless;
import epix.color_operations;
struct FragmentInput { [[vk::location(2)]] float2 uv; };
[shader("fragment")]
float4 fragment(FragmentInput input):SV_Target {
    float hue=floor(min(input.uv.x,0.9999)*12.0)*(6.283185307179586/12.0);
    float3 color=epix::color_operations::hsv_to_rgb(float3(hue,0.8,0.75));
    if(input.uv.y>=0.5) {
        float3 hsv=epix::color_operations::rgb_to_hsv(color);
        // rgb_to_hsv uses signed remainder in Bevy. Wrap the hue explicitly
        // here because hsv_to_rgb's documented input is nonnegative.
        if(hsv.x<0.0) hsv.x+=6.283185307179586;
        color=epix::color_operations::hsv_to_rgb(hsv);
    }
    return float4(color,1.0);
}
)slang";

void setup(ecs::Commands commands, ecs::ResMut<assets::Assets<mesh::Mesh>> meshes,
           ecs::ResMut<assets::Assets<SharedColorMaterial>> materials) {
    auto projection = camera::OrthographicProjection::default_2d();
    projection.scaling_mode = camera::ScalingMode::FixedVertical{4.0f};
    commands.spawn(camera::Camera2d{}, camera::Projection::orthographic(projection),
                   transform::Transform{}, core_graph::Tonemapping::None, core_graph::DebandDither::Disabled);
    commands.spawn(mesh::Mesh2d{meshes->emplace(mesh::Rectangle{6.4f,3.2f}.mesh().build())},
        sprite_render::MeshMaterial2d<SharedColorMaterial>{materials->emplace(SharedColorMaterial{})},
        transform::Transform{});
}
} // namespace

int main() {
    auto app = app::App::create();
    window::Window primary;
    primary.title = "Shared shader libraries: HSV / RGB round trip";
    primary.size = {1000,600};
    app.add_plugins(app::TaskPoolPlugin{},
        window::WindowPlugin{.primary_window=primary,.exit_condition=window::ExitCondition::OnPrimaryClosed},
        input::InputPlugin{},time::TimePlugin{},sdl3::SDL3Plugin{},sdl3::SDL3RenderPlugin{},
        transform::TransformPlugin{},camera::CameraPlugin{},assets::AssetPlugin{},image::ImagePlugin{},
        mesh::MeshPlugin{},sprite::SpritePlugin{},render::FrameCountPlugin{},render::RenderPlugin{},
        core_graph::CoreGraphPlugin{},sprite_render::SpriteRenderPlugin{},
        sprite_render::Material2dPlugin<SharedColorMaterial>{});
    app.resource_mut<assets::EmbeddedAssetRegistry>().insert_asset_static(
        "examples/shared_color_libraries.slang",std::as_bytes(std::span{source}));
    app.add_systems(app::Startup,ecs::into(setup));
    app.run();
}
