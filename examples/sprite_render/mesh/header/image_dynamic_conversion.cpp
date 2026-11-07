// Five stock materials sample converted images with a trailing byte in each source.
// Left to right: R8, RG8, sRGB RGBA8, linear BGRA8 and sRGB BGRA8.
// Top: sRGB colour conversion. Bottom: R8 conversion, widened to linear RGBA.
#include <array>
#include <cstddef>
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
#include <stdexcept>
#include <utility>
#include <vector>

using namespace epix;
using namespace epix::app;
using namespace epix::ecs;

namespace {
void spawn_scene(Commands commands,
                 ResMut<assets::Assets<image::Image>> images,
                 ResMut<assets::Assets<mesh::Mesh>> meshes,
                 ResMut<assets::Assets<sprite_render::ColorMaterial>> materials) {
    auto projection         = camera::OrthographicProjection::default_2d();
    projection.scaling_mode = camera::ScalingMode::FixedVertical{4.0f};
    commands.spawn(camera::Camera2d{}, camera::Projection::orthographic(projection), transform::Transform{},
                   core_graph::Tonemapping::None, render::view::Msaa::Off);
    const auto quad = meshes->emplace(mesh::Rectangle(0.9f, 0.9f).mesh().build());
    struct Source {
        wgpu::TextureFormat format;
        std::vector<std::byte> bytes;
    };
    const std::array sources{
        Source{wgpu::TextureFormat::eR8Unorm, {std::byte{64}, std::byte{7}}},
        Source{wgpu::TextureFormat::eRG8Unorm, {std::byte{64}, std::byte{255}, std::byte{7}}},
        Source{wgpu::TextureFormat::eRGBA8UnormSrgb,
               {std::byte{64}, std::byte{128}, std::byte{192}, std::byte{255}, std::byte{7}}},
        Source{wgpu::TextureFormat::eBGRA8Unorm,
               {std::byte{64}, std::byte{128}, std::byte{192}, std::byte{255}, std::byte{7}}},
        Source{wgpu::TextureFormat::eBGRA8UnormSrgb,
               {std::byte{64}, std::byte{128}, std::byte{192}, std::byte{255}, std::byte{7}}},
    };
    for (std::size_t index = 0; index < sources.size(); ++index) {
        auto source                      = image::Image::default_uninit();
        source.texture_descriptor.format = sources[index].format;
        source.set_data(sources[index].bytes);
        const std::array targets{wgpu::TextureFormat::eRGBA8UnormSrgb, wgpu::TextureFormat::eR8Unorm};
        for (std::size_t row = 0; row < targets.size(); ++row) {
            auto converted = source.convert(targets[row]);
            if (!converted) throw std::runtime_error("Image conversion rejected a sufficient source payload.");
            sprite_render::ColorMaterial material;
            material.texture = images->emplace(std::move(*converted));
            commands.spawn(
                mesh::Mesh2d{quad},
                sprite_render::MeshMaterial2d<sprite_render::ColorMaterial>{materials->emplace(std::move(material))},
                transform::Transform::from_xyz((static_cast<float>(index) - 2.0f) * 1.2f, row == 0 ? 0.7f : -0.7f,
                                               0.0f));
        }
    }
}
}  // namespace

int main() {
    App app = App::create();
    window::Window primary;
    primary.title = "Image conversion: colour and luminance | R8, RG8, RGBA8, BGRA8, BGRA8 sRGB";
    primary.size  = {1280, 720};
    app.add_plugins(TaskPoolPlugin{})
        .add_plugins(
            window::WindowPlugin{.primary_window = primary, .exit_condition = window::ExitCondition::OnPrimaryClosed})
        .add_plugins(input::InputPlugin{}, time::TimePlugin{}, sdl3::SDL3Plugin{}, sdl3::SDL3RenderPlugin{})
        .add_plugins(transform::TransformPlugin{}, camera::CameraPlugin{}, assets::AssetPlugin{})
        .add_plugins(image::ImagePlugin{}, mesh::MeshPlugin{}, sprite::SpritePlugin{}, render::FrameCountPlugin{})
        .add_plugins(render::RenderPlugin{}, core_graph::CoreGraphPlugin{}, sprite_render::SpriteRenderPlugin{});
    app.world_mut().insert_resource(camera::ClearColor{color::Color::linear_rgba(0.12f, 0.12f, 0.12f, 1.0f)});
    app.add_systems(Startup, into(spawn_scene));
    app.run();
}
