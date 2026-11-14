// An empty mask must hide even a mesh sharing its entity with a camera.
// The green square is a separate-camera control. --nonempty-control enables
// layer 0 on the camera/mesh entity, making its magenta rectangle visible.
#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/camera.hpp>
#include <epix/core_graph.hpp>
#include <epix/ecs.hpp>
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
#include <spdlog/spdlog.h>
#include <string_view>

using namespace epix;
using namespace epix::app;
using namespace epix::ecs;

namespace {
struct SceneMode { bool nonempty_control = false; };
struct SharedMaskCamera {};

void setup(Commands commands, Res<SceneMode> mode,
           ResMut<assets::Assets<mesh::Mesh>> meshes,
           ResMut<assets::Assets<sprite_render::ColorMaterial>> materials) {
    auto projection = camera::OrthographicProjection::default_2d();
    projection.scaling_mode = camera::ScalingMode::FixedVertical{4.5f};
    commands.spawn(camera::Camera2d{}, camera::Projection::orthographic(projection),
                   transform::Transform{}, core_graph::Tonemapping::None);

    const auto green = materials->emplace(sprite_render::ColorMaterial::from_color(
        color::Color::linear_rgba(0.0f, 1.0f, 0.0f, 1.0f)));
    commands.spawn(mesh::Mesh2d{meshes->emplace(mesh::Rectangle(1.0f, 1.0f).mesh().build())},
                   sprite_render::MeshMaterial2d<sprite_render::ColorMaterial>{green},
                   transform::Transform::from_xyz(-2.2f, 0.0f, 0.0f));

    auto overlay = camera::Camera{};
    overlay.order = 1;
    overlay.clear_color = camera::ClearColorConfig::None{};
    const auto magenta = materials->emplace(sprite_render::ColorMaterial::from_color(
        color::Color::linear_rgba(1.0f, 0.0f, 1.0f, 1.0f)));
    commands.spawn(SharedMaskCamera{}, camera::Camera2d{}, overlay,
                   camera::Projection::orthographic(projection), core_graph::Tonemapping::None,
                   camera::NoCpuCulling{},
                   mode->nonempty_control ? camera::RenderLayers::layer(0) : camera::RenderLayers::none(),
                   mesh::Mesh2d{meshes->emplace(mesh::Rectangle(2.4f, 1.4f).mesh().build())},
                   sprite_render::MeshMaterial2d<sprite_render::ColorMaterial>{magenta},
                   transform::Transform{});
}

void inspect(Res<SceneMode> mode, Local<unsigned> frames, Local<bool> logged,
             Query<Item<const camera::RenderLayers&, const camera::ViewVisibility&,
                        const camera::VisibleEntities&>, With<SharedMaskCamera>> cameras) {
    if (*logged || ++*frames < 12) return;
    for (auto&& [layers, visibility, entities] : cameras.iter()) {
        const auto mesh_class = meta::type_index(meta::type_id<mesh::Mesh2d>());
        const auto count = entities.len(mesh_class);
        const bool expected = mode->nonempty_control;
        const bool valid = layers.intersects(layers) == expected && visibility.get() == expected &&
                           count == (expected ? 2u : 0u);
        if (!valid) {
            spdlog::error("[render-layers] unexpected shared-mask visibility: self={} visible={} meshes={}",
                          layers.intersects(layers), visibility.get(), count);
        } else {
            spdlog::info("[render-layers] verified shared-mask visibility: nonempty={} visible={} meshes={}",
                         expected, visibility.get(), count);
        }
    }
    *logged = true;
}
}  // namespace

int main(int argc, char** argv) {
    SceneMode mode;
    for (int i = 1; i < argc; ++i)
        mode.nonempty_control |= std::string_view(argv[i]) == "--nonempty-control";
    auto app = App::create();
    app.world_mut().insert_resource(mode);
    app.world_mut().insert_resource(camera::ClearColor{color::Color::BLACK});
    window::Window primary;
    primary.title = mode.nonempty_control ? "Render layers: nonempty magenta control"
                                          : "Render layers: empty shared mask stays invisible";
    primary.size = {1280, 720};
    app.add_plugins(TaskPoolPlugin{})
        .add_plugins(window::WindowPlugin{.primary_window = primary,
                                         .exit_condition = window::ExitCondition::OnPrimaryClosed})
        .add_plugins(input::InputPlugin{}, time::TimePlugin{}, sdl3::SDL3Plugin{}, sdl3::SDL3RenderPlugin{})
        .add_plugins(transform::TransformPlugin{}, camera::CameraPlugin{}, assets::AssetPlugin{})
        .add_plugins(image::ImagePlugin{}, mesh::MeshPlugin{}, sprite::SpritePlugin{}, render::FrameCountPlugin{})
        .add_plugins(render::RenderPlugin{}, core_graph::CoreGraphPlugin{}, sprite_render::SpriteRenderPlugin{});
    app.add_systems(Startup, into(setup));
    app.add_systems(PostUpdate, into(inspect).after(camera::VisibilitySystems::MarkNewlyHiddenEntitiesInvisible));
    app.run();
}
