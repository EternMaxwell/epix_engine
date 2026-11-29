// Focus the window and use the keys printed in the console. Escape closes it.

#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/ecs.hpp>
#include <epix/image.hpp>
#include <epix/input.hpp>
#include <epix/sdl3/core.hpp>
#include <epix/window.hpp>
#include <iostream>

namespace {
using namespace epix;
using namespace epix::ecs;

void control_window(EventReader<input::KeyInput> keys, Query<Item<Mut<window::Window>>> windows, Commands commands) {
    using input::KeyCode;
    using window::WindowMode;

    for (const auto& event : keys.read()) {
        if (!event.pressed || event.repeat) continue;

        auto target = windows.get(event.window);
        if (!target) continue;
        auto& [window] = *target;

        switch (event.key) {
            case KeyCode::KeyF1:
                window->resizable = !window.get().resizable;
                break;
            case KeyCode::KeyF2:
                window->decorations = !window.get().decorations;
                break;
            case KeyCode::KeyF3:
                window->maximized = !window.get().maximized;
                break;
            case KeyCode::KeyF11:
                window->window_mode =
                    window.get().window_mode == WindowMode::Windowed ? WindowMode::BorderlessFullscreen
                                                                    : WindowMode::Windowed;
                break;
            case KeyCode::KeySpace:
                if (window.get().size.first == 640) {
                    window->size = {900, 520};
                } else {
                    window->size = {640, 480};
                }
                break;
            case KeyCode::KeyEscape:
                commands.entity(event.window).despawn();
                return;
            default:
                break;
        }
    }
}
}  // namespace

int main() {
    auto app = app::App::create();
    const window::Window primary{.size = {640, 480}, .title = "Epix SDL3 window controls"};
    app.add_plugins(app::TaskPoolPlugin{}, assets::AssetPlugin{}, image::ImagePlugin{},
                    window::WindowPlugin{.primary_window = primary}, input::InputPlugin{}, sdl3::SDL3Plugin{});
    app.add_systems(app::Update, into(control_window));

    std::cout << "F1: toggle resize   F2: toggle decorations   F3: toggle maximized\n"
                 "F11: toggle fullscreen   Space: resize   Escape: close\n";
    app.run();
}
