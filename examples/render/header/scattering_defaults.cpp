// Diagnostic CPU LUTs, not an atmosphere-renderer substitute. Left is default
// construction; right is explicit earthlike(256,256)/Mie(0.8). Rows show density,
// scattering and the phase curve. --empty-control makes only the left side empty
// with an isotropic phase, demonstrating that the comparison is data-sensitive.
#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/camera.hpp>
#include <epix/core_graph.hpp>
#include <epix/ecs.hpp>
#include <epix/image.hpp>
#include <epix/input.hpp>
#include <epix/mesh.hpp>
#include <epix/pbr/scattering_medium.hpp>
#include <epix/render.hpp>
#include <epix/sdl3/core.hpp>
#include <epix/sdl3/render.hpp>
#include <epix/sprite.hpp>
#include <epix/sprite_render.hpp>
#include <epix/time.hpp>
#include <epix/transform.hpp>
#include <epix/window.hpp>
#include <spdlog/spdlog.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

using namespace epix;
using namespace epix::app;
using namespace epix::ecs;

namespace {
struct SceneMode { bool empty_control = false; };

image::Image lut_image(std::span<const glm::vec4> values, std::uint32_t width, std::uint32_t height) {
    std::vector<std::uint8_t> pixels(values.size() * 4);
    for (std::size_t i = 0; i < values.size(); ++i) {
        for (int channel = 0; channel < 3; ++channel) {
            const float intensity = std::clamp(std::log1p(values[i][channel] * 1.0e6f) / std::log(41.0f), 0.0f, 1.0f);
            pixels[4 * i + channel] = static_cast<std::uint8_t>(std::lround(intensity * 255.0f));
        }
        pixels[4 * i + 3] = 255;
    }
    return image::Image::create2d(width, height, wgpu::TextureFormat::eRGBA8UnormSrgb, pixels).value();
}

image::Image phase_image(const pbr::PhaseFunction& phase) {
    constexpr std::uint32_t width = 256, height = 96;
    std::vector<std::uint8_t> pixels(width * height * 4);
    for (std::uint32_t x = 0; x < width; ++x) {
        const float direction = 2.0f * (static_cast<float>(x) + 0.5f) / width - 1.0f;
        const float value = std::clamp(std::log1p(phase.sample(direction) * 10.0f) / std::log(41.0f), 0.0f, 1.0f);
        const int curve_y = static_cast<int>(std::lround((height - 1) * (1.0f - value)));
        for (std::uint32_t y = 0; y < height; ++y) {
            const bool curve = std::abs(static_cast<int>(y) - curve_y) <= 1;
            const auto offset = (y * width + x) * 4;
            pixels[offset] = curve ? 50 : 12;
            pixels[offset + 1] = curve ? 240 : 18;
            pixels[offset + 2] = curve ? 170 : 28;
            pixels[offset + 3] = 255;
        }
    }
    return image::Image::create2d(width, height, wgpu::TextureFormat::eRGBA8UnormSrgb, pixels).value();
}

void setup(Commands commands, Res<SceneMode> mode, ResMut<assets::Assets<image::Image>> images) {
    auto projection = camera::OrthographicProjection::default_2d();
    projection.scaling_mode = camera::ScalingMode::FixedVertical{720.0f};
    commands.spawn(camera::Camera2d{}, camera::Projection::orthographic(projection),
                   transform::Transform{}, core_graph::Tonemapping::None);
    const auto left = mode->empty_control ? pbr::ScatteringMedium::make(256, 256, {}) : pbr::ScatteringMedium{};
    const auto right = pbr::ScatteringMedium::earthlike(256, 256);
    const auto left_phase = mode->empty_control ? pbr::PhaseFunction::mie(0.0f) : pbr::PhaseFunction{};
    const auto draw = [&](image::Image image, float x, float y, float height) {
        auto panel = sprite::Sprite::from_image(images->emplace(std::move(image)));
        panel.custom_size = glm::vec2(512.0f, height);
        commands.spawn(std::move(panel), transform::Transform::from_xyz(x, y, 0.0f));
    };
    for (int side = 0; side < 2; ++side) {
        const float x = side == 0 ? -288.0f : 288.0f;
        const auto& medium = side == 0 ? left : right;
        draw(lut_image(medium.density_lut(), 256, 2), x, 220.0f, 96.0f);
        draw(lut_image(medium.scattering_lut(), 256, 256), x, 20.0f, 256.0f);
        draw(phase_image(side == 0 ? left_phase : pbr::PhaseFunction::mie(0.8f)), x, -220.0f, 96.0f);
    }
    spdlog::info("[scattering-defaults] empty_control={} left_terms={} right_terms={} resolution={}x{} asymmetry={}",
                 mode->empty_control, left.terms.size(), right.terms.size(), left.falloff_resolution,
                 left.phase_resolution, left_phase.asymmetry);
}
}  // namespace

int main(int argc, char** argv) {
    SceneMode mode;
    for (int i = 1; i < argc; ++i) mode.empty_control |= std::string_view(argv[i]) == "--empty-control";
    auto app = App::create();
    app.world_mut().insert_resource(mode);
    app.world_mut().insert_resource(camera::ClearColor{color::Color::BLACK});
    window::Window primary;
    primary.title = "Scattering defaults: default / explicit earthlike; density / scattering / phase";
    primary.size = {1280, 720};
    app.add_plugins(TaskPoolPlugin{})
        .add_plugins(window::WindowPlugin{.primary_window = primary,
                                         .exit_condition = window::ExitCondition::OnPrimaryClosed})
        .add_plugins(input::InputPlugin{}, time::TimePlugin{}, sdl3::SDL3Plugin{}, sdl3::SDL3RenderPlugin{})
        .add_plugins(transform::TransformPlugin{}, camera::CameraPlugin{}, assets::AssetPlugin{})
        .add_plugins(image::ImagePlugin::default_nearest(), mesh::MeshPlugin{}, sprite::SpritePlugin{}, render::FrameCountPlugin{})
        .add_plugins(render::RenderPlugin{}, core_graph::CoreGraphPlugin{}, sprite_render::SpriteRenderPlugin{});
    app.add_systems(Startup, into(setup));
    app.run();
}
