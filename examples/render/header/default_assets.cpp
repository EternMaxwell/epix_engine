// The 2D scene uses only default handles: white sprite, magenta mesh material,
// and cyan sprite with a default atlas layout. --3d compares a default mesh and
// material against explicitly allocated controls using the same geometry/shader.
#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/camera.hpp>
#include <epix/core_graph.hpp>
#include <epix/ecs.hpp>
#include <epix/image.hpp>
#include <epix/input.hpp>
#include <epix/mesh.hpp>
#include <epix/pbr/material_plugin.hpp>
#include <epix/pbr/pbr_plugin.hpp>
#include <epix/render.hpp>
#include <epix/sdl3/core.hpp>
#include <epix/sdl3/render.hpp>
#include <epix/sprite.hpp>
#include <epix/sprite_render.hpp>
#include <epix/time.hpp>
#include <epix/transform.hpp>
#include <epix/window.hpp>
#include <expected>
#include <string_view>
#include <tuple>
#include <variant>
#include <vector>

using namespace epix;
using namespace epix::app;
using namespace epix::ecs;

// This tests generic Material defaults, not StandardMaterial's lighting graph.
struct DefaultAssetMaterial : pbr::Material<DefaultAssetMaterial> {};
template <>
struct epix::render::render_resource::AsBindGroup<DefaultAssetMaterial>
    : epix::render::render_resource::AsBindGroupBase {
    using Data = std::monostate;
    using Param = std::tuple<>;
    static constexpr std::string_view label() { return "default asset material"; }
    static std::vector<wgpu::BindGroupLayoutEntry> layout_entries(const wgpu::Device&, bool) { return {}; }
    static Data bind_group_data(const DefaultAssetMaterial&) { return {}; }
    static std::expected<epix::render::render_resource::UnpreparedBindGroup,
                         epix::render::render_resource::AsBindGroupError>
    unprepared_bind_group(const wgpu::Device&, const wgpu::BindGroupLayout&,
                         const DefaultAssetMaterial&, Param&, bool) {
        return epix::render::render_resource::UnpreparedBindGroup{};
    }
};

namespace {
void setup_2d(Commands commands, ResMut<assets::Assets<mesh::Mesh>> meshes,
              ResMut<assets::Assets<image::TextureAtlasLayout>> layouts) {
    (void)meshes->insert(assets::AssetId<mesh::Mesh>{}, mesh::Rectangle(1.0f, 1.0f).mesh().build()).value();
    (void)layouts->insert(assets::AssetId<image::TextureAtlasLayout>{},
                          image::TextureAtlasLayout::from_grid({1u, 1u}, 1, 1)).value();
    auto projection = camera::OrthographicProjection::default_2d();
    projection.scaling_mode = camera::ScalingMode::FixedVertical{4.5f};
    commands.spawn(camera::Camera2d{}, camera::Projection::orthographic(projection),
                   transform::Transform{}, core_graph::Tonemapping::None);
    auto white = sprite::Sprite{};
    white.custom_size = glm::vec2(1.0f);
    commands.spawn(white, transform::Transform::from_xyz(-2.2f, 0.0f, 0.0f));
    commands.spawn(mesh::Mesh2d{}, sprite_render::MeshMaterial2d<sprite_render::ColorMaterial>{},
                   transform::Transform{});
    auto cyan = sprite::Sprite{};
    cyan.custom_size = glm::vec2(1.0f);
    cyan.texture_atlas = image::TextureAtlas{};
    cyan.color = color::Color::srgb(0.0f, 1.0f, 1.0f);
    commands.spawn(cyan, transform::Transform::from_xyz(2.2f, 0.0f, 0.0f));
}

void setup_3d(Commands commands, ResMut<assets::Assets<mesh::Mesh>> meshes,
              ResMut<assets::Assets<DefaultAssetMaterial>> materials) {
    auto cube = mesh::Cuboid(1.0f, 1.0f, 1.0f).mesh().build();
    (void)meshes->insert(assets::AssetId<mesh::Mesh>{}, cube).value();
    (void)materials->insert(assets::AssetId<DefaultAssetMaterial>{}, DefaultAssetMaterial{}).value();
    commands.spawn(camera::Camera3d{},
                   camera::Projection::orthographic(camera::OrthographicProjection{
                       .scaling_mode = camera::ScalingMode::FixedVertical{4.5f}}),
                   transform::Transform::from_xyz(0.0f, 0.0f, 6.0f), core_graph::Tonemapping::None);
    commands.spawn(mesh::Mesh3d{}, pbr::MeshMaterial3d<DefaultAssetMaterial>{},
                   transform::Transform::from_xyz(-1.4f, 0.0f, 0.0f));
    commands.spawn(mesh::Mesh3d{meshes->emplace(std::move(cube))},
                   pbr::MeshMaterial3d<DefaultAssetMaterial>{materials->emplace(DefaultAssetMaterial{})},
                   transform::Transform::from_xyz(1.4f, 0.0f, 0.0f));
}
}  // namespace

int main(int argc, char** argv) {
    bool scene_3d = false;
    for (int i = 1; i < argc; ++i) scene_3d |= std::string_view(argv[i]) == "--3d";
    App app = App::create();
    window::Window primary;
    primary.title = scene_3d ? "Default assets: 3D default / explicit control"
                             : "Default assets: white image / magenta material / cyan atlas";
    primary.size = {1280, 720};
    app.add_plugins(TaskPoolPlugin{})
        .add_plugins(window::WindowPlugin{.primary_window = primary,
                                         .exit_condition = window::ExitCondition::OnPrimaryClosed})
        .add_plugins(input::InputPlugin{}, time::TimePlugin{}, sdl3::SDL3Plugin{}, sdl3::SDL3RenderPlugin{})
        .add_plugins(transform::TransformPlugin{}, camera::CameraPlugin{}, assets::AssetPlugin{})
        .add_plugins(image::ImagePlugin{}, mesh::MeshPlugin{}, render::FrameCountPlugin{})
        .add_plugins(render::RenderPlugin{}, core_graph::CoreGraphPlugin{});
    if (scene_3d) {
        app.add_plugins(pbr::MaterialPlugin<DefaultAssetMaterial>{}, pbr::PbrPlugin{});
        app.add_systems(Startup, into(setup_3d));
    } else {
        app.add_plugins(sprite::SpritePlugin{}, sprite_render::SpriteRenderPlugin{});
        app.add_systems(Startup, into(setup_2d));
    }
    app.run();
}
