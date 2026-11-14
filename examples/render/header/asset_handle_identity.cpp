// The first two sprites use independently acquired owners of one replaced
// image. The third is UUID-backed and survives an attempted strong acquisition
// and event drain. The fourth is an independent indexed-image control.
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

#include <array>
#include <cstdint>
#include <stdexcept>
#include <unordered_set>

using namespace epix;
using namespace epix::app;
using namespace epix::ecs;

namespace {
image::Image solid(std::array<std::uint8_t, 4> rgba) {
    return image::Image::create2d(1, 1, wgpu::TextureFormat::eRGBA8UnormSrgb, rgba).value();
}

void setup(Commands commands, ResMut<assets::Assets<image::Image>> images) {
    const auto before = images->len();
    const auto first = images->emplace(solid({255, 0, 0, 255}));
    const auto duplicate = images->get_strong_handle(first.id()).value();
    for (int i = 0; i < 4; ++i) (void)images->insert(first.id(), solid({0, 255, 255, 255})).value();
    const assets::Handle<image::Image> uuid(
        uuids::uuid::from_string("6435c143-66f3-4f0a-b794-f893a66422ad").value());
    (void)images->insert(uuid.id(), solid({255, 0, 255, 255})).value();
    const auto control = images->emplace(solid({255, 255, 0, 255}));
    bool refused;
    { refused = !images->get_strong_handle(uuid.id()); }
    images->handle_events_manual();
    const std::unordered_set<assets::Handle<image::Image>> identities{first, duplicate, first.weak(), uuid, control};
    if (first != duplicate || (first <=> duplicate) != 0 || identities.size() != 3 || !refused ||
        !images->get(uuid) || images->len() != before + 3) {
        throw std::runtime_error("Asset handle identity/storage contract failed");
    }
    commands.spawn(camera::Camera2d{}, transform::Transform{}, core_graph::Tonemapping::None);
    const std::array handles{first, duplicate, uuid, control};
    for (std::size_t i = 0; i < handles.size(); ++i) {
        auto panel = sprite::Sprite::from_image(handles[i]);
        panel.custom_size = glm::vec2(192.0f, 192.0f);
        commands.spawn(std::move(panel), transform::Transform::from_xyz(-432.0f + i * 288.0f, 0.0f, 0.0f));
    }
    spdlog::info("[asset-identity] owners_equal=true unique_ids={} uuid_refused={} live_delta={}",
                 identities.size(), refused, images->len() - before);
}
}  // namespace

int main() {
    auto app = App::create();
    app.world_mut().insert_resource(camera::ClearColor{color::Color::BLACK});
    window::Window primary;
    primary.title = "Asset identity: shared / independent owner / UUID / distinct image";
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
