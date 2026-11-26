// Run examples_header_render_f_camera_windows on a desktop with a WebGPU adapter.
// The primary window is blue with an orange inset. The second window is green.
// Resize either window independently. Close both windows to exit.

#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/camera.hpp>
#include <epix/color.hpp>
#include <epix/image.hpp>
#include <epix/input.hpp>
#include <epix/mesh.hpp>
#include <epix/render.hpp>
#include <epix/sdl3/core.hpp>
#include <epix/sdl3/render.hpp>
#include <epix/time.hpp>
#include <epix/transform.hpp>
#include <epix/window.hpp>

#include "../support/clear_color_graph.hpp"

namespace {
using namespace epix;
using namespace epix::ecs;

enum class Graph { ClearColor };
const render::camera::CameraRenderGraph route{Graph::ClearColor};

void spawn_cameras(Commands commands) {
    window::Window second;
    second.title            = "F camera windows | green";
    second.size             = {350, 250};
    second.pos_type         = window::PosType::TopLeft;
    second.pos              = {630, 80};
    second.present_mode     = window::PresentMode::AutoVsync;
    const auto green_window = commands.spawn(second).id();

    camera::Camera blue;
    blue.clear_color = color::Color::linear_rgba(0.012f, 0.12f, 0.50f, 1.f);
    commands.spawn(camera::Camera2d{}, blue, route, render::view::Msaa::Off);

    camera::Camera orange;
    orange.order       = 1;  // Draw after the full-window camera.
    orange.viewport    = camera::Viewport{{36, 30}, {220, 140}};
    orange.clear_color = color::Color::linear_rgba(0.93f, 0.25f, 0.025f, 1.f);
    commands.spawn(camera::Camera2d{}, orange, route, render::view::Msaa::Off);

    camera::Camera green;
    green.clear_color = color::Color::linear_rgba(0.025f, 0.47f, 0.14f, 1.f);
    commands.spawn(camera::Camera2d{}, green, camera::RenderTarget::from_window(green_window), route,
                   render::view::Msaa::Off);
}
}  // namespace

int main() {
    auto app = app::App::create();
    window::Window primary;
    primary.title        = "F camera windows | blue + orange";
    primary.size         = {540, 340};
    primary.pos_type     = window::PosType::TopLeft;
    primary.pos          = {50, 80};
    primary.present_mode = window::PresentMode::AutoVsync;

    app.add_plugins(
        app::TaskPoolPlugin{},
        window::WindowPlugin{.primary_window = primary, .exit_condition = window::ExitCondition::OnAllClosed},
        input::InputPlugin{}, time::TimePlugin{}, sdl3::SDL3Plugin{}, sdl3::SDL3RenderPlugin{}, assets::AssetPlugin{},
        transform::TransformPlugin{}, camera::CameraPlugin{});

    // Camera visibility and SDL's window icon handling read these asset stores.
    app.world_mut().init_resource<assets::Assets<mesh::Mesh>>();
    app.world_mut().init_resource<assets::Assets<image::Image>>();
    app.add_plugins(render::RenderPlugin{});

    camera_windows::install_clear_color_graph(app, Graph::ClearColor);
    app.add_systems(app::Startup, into(spawn_cameras));
    app.run();
}
