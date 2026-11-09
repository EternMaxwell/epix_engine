// Complete atlas / failed second row / recovery on the same allocator.
// The failed source contains one full row and half of its second row. That
// entire second row stays unwritten, and recovery uses the next allocated slot.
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

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <spdlog/spdlog.h>
#include <stdexcept>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

using namespace epix;
using namespace epix::app;
using namespace epix::ecs;

namespace {
// Exercise the native bucket-selection sequence through the public builder.
// These CPU images are discarded; the displayed row-copy scene stays unchanged.
void check_atlas_selection() {
    constexpr auto format = wgpu::TextureFormat::eRGBA8UnormSrgb;
    const std::array<glm::uvec2, 13> sizes{{
        {300, 20}, {40, 40}, {16, 16}, {200, 100}, {250, 250}, {600, 600},
        {64, 64}, {32, 32}, {8, 300}, {128, 12}, {48, 48}, {256, 256}, {1, 1},
    }};
    const std::array<std::optional<image::URect>, 13> expected{{
        image::URect{{0, 0}, {300, 20}}, image::URect{{0, 20}, {40, 60}},
        image::URect{{300, 0}, {316, 16}}, image::URect{{40, 20}, {240, 120}},
        image::URect{{40, 120}, {290, 370}}, std::nullopt,
        image::URect{{40, 370}, {104, 434}}, image::URect{{40, 434}, {72, 466}},
        image::URect{{290, 120}, {298, 420}}, image::URect{{316, 0}, {444, 12}},
        image::URect{{104, 370}, {152, 418}}, std::nullopt,
        image::URect{{300, 16}, {301, 17}},
    }};
    auto atlas = image::Image::create2d(512, 512, format);
    auto layout = image::TextureAtlasLayout::new_empty(glm::uvec2{512, 512});
    image::DynamicTextureAtlasBuilder builder(glm::uvec2{512, 512}, 0);
    std::size_t inserted = 0;
    for (std::size_t i = 0; i < sizes.size(); ++i) {
        auto source = image::Image::create2d(sizes[i].x, sizes[i].y, format);
        const auto result = builder.add_texture(layout, source, atlas);
        if (expected[i]) {
            if (!result || *result != inserted || layout.textures[*result] != *expected[i]) {
                throw std::runtime_error("atlas allocation differs from the native bucket sequence");
            }
            ++inserted;
        } else if (result || !std::holds_alternative<image::dynamic_texture_atlas_builder_error::FailedToAllocateSpace>(result.error())) {
            throw std::runtime_error("atlas allocation did not report exhausted space");
        }
        if (layout.len() != inserted) throw std::runtime_error("atlas layout changed after rejected allocation");
    }
}

void setup(Commands commands, ResMut<assets::Assets<image::Image>> images) {
    check_atlas_selection();
    constexpr auto format = wgpu::TextureFormat::eRGBA8UnormSrgb;
    auto source = image::Image::create2d(2, 2, format);
    constexpr std::array<std::uint8_t, 16> colors{
        255, 0, 0, 255, 0, 255, 0, 255,
        0, 0, 255, 255, 255, 255, 0, 255,
    };
    for (std::size_t i = 0; i < colors.size(); ++i) source.raw_view_mut()[i] = std::byte(colors[i]);
    image::TextureAtlasBuilder complete_builder;
    complete_builder.initial_size(glm::uvec2{4, 4}).max_size(glm::uvec2{4, 4})
        .add_texture(std::nullopt, source);
    auto complete = complete_builder.build();
    if (!complete) throw std::runtime_error("complete atlas construction failed");

    bool construction_rejected = false;
    try {
        image::DynamicTextureAtlasBuilder invalid_builder(glm::uvec2{0, 4}, 0);
    } catch (const std::invalid_argument&) {
        construction_rejected = true;
    }
    if (!construction_rejected) throw std::runtime_error("atlas construction did not reject an empty size");

    auto oversized = image::Image(wgpu::Extent3D()
        .setWidth(static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max()) + 1u)
        .setHeight(1).setDepthOrArrayLayers(1), wgpu::TextureDimension::e2D, format, assets::MAIN_WORLD);
    auto dimension_atlas = image::Image::create2d(4, 4, format);
    auto dimension_layout = image::TextureAtlasLayout::new_empty(glm::uvec2{4, 4});
    image::DynamicTextureAtlasBuilder dimension_builder(glm::uvec2{4, 4}, 0);
    bool conversion_rejected = false;
    try {
        (void)dimension_builder.add_texture(dimension_layout, oversized, dimension_atlas);
    } catch (const std::out_of_range&) {
        conversion_rejected = true;
    }
    if (!conversion_rejected || !dimension_layout.is_empty()) {
        throw std::runtime_error("atlas dimension conversion did not reject before allocation");
    }
    const auto first_slot = dimension_builder.add_texture(dimension_layout, source, dimension_atlas);
    if (!first_slot || *first_slot != 0 || dimension_layout.textures[*first_slot] != image::URect{{0, 0}, {2, 2}} ||
        *dimension_atlas.data_ref() != *std::get<2>(*complete).data_ref()) {
        throw std::runtime_error("atlas dimension rejection changed the first recoverable slot or image");
    }

    auto short_source = source;
    auto bytes = *source.data_ref();
    bytes.resize(12);
    short_source.set_data(std::move(bytes));
    auto atlas = image::Image::create2d(4, 4, format);
    auto layout = image::TextureAtlasLayout::new_empty(glm::uvec2{4, 4});
    image::DynamicTextureAtlasBuilder builder(glm::uvec2{4, 4}, 0);
    bool failed = false;
    try {
        (void)builder.add_texture(layout, short_source, atlas);
    } catch (const std::out_of_range&) {
        failed = true;
    }
    const auto partial = atlas.raw_view();
    const auto original = source.raw_view();
    if (!failed || !layout.is_empty() || !std::equal(partial.begin(), partial.begin() + 8, original.begin()) ||
        !std::all_of(partial.begin() + 8, partial.end(), [](std::byte value) { return value == std::byte{0}; })) {
        throw std::runtime_error("failed atlas copy did not preserve the completed-row prefix");
    }
    auto failed_snapshot = atlas;
    const auto recovered = builder.add_texture(layout, source, atlas);
    if (!recovered || *recovered != 0 || layout.textures[*recovered] != image::URect{{0, 2}, {2, 4}}) {
        throw std::runtime_error("atlas recovery did not retain the consumed allocation");
    }

    commands.spawn(camera::Camera2d{}, transform::Transform{}, core_graph::Tonemapping::None, render::view::Msaa::Off);
    std::array panels{std::move(dimension_atlas), std::move(failed_snapshot), std::move(atlas)};
    for (std::size_t i = 0; i < panels.size(); ++i) {
        auto sprite = sprite::Sprite::from_image(images->emplace(std::move(panels[i])));
        sprite.custom_size = glm::vec2{256, 256};
        commands.spawn(std::move(sprite), transform::Transform::from_xyz(float(i) * 400.0f - 400.0f, 0, 0));
    }
    spdlog::info("[atlas-rows] CPU_READY: selection checks=13; construction checks=1; conversion checks=1; retained rows=1; layout before recovery=0; recovery rectangle=(0,2)-(2,4)");
}
}  // namespace

int main() {
    auto app = App::create();
    window::Window primary;
    primary.title = "Atlas rows: complete | failed second row | recovered allocator slot";
    primary.size = {1280, 720};
    app.add_plugins(TaskPoolPlugin{})
        .add_plugins(window::WindowPlugin{.primary_window = primary, .exit_condition = window::ExitCondition::OnPrimaryClosed})
        .add_plugins(input::InputPlugin{}, time::TimePlugin{}, sdl3::SDL3Plugin{}, sdl3::SDL3RenderPlugin{})
        .add_plugins(transform::TransformPlugin{}, camera::CameraPlugin{}, assets::AssetPlugin{})
        .add_plugins(image::ImagePlugin::default_nearest(), mesh::MeshPlugin{}, sprite::SpritePlugin{}, render::FrameCountPlugin{})
        .add_plugins(render::RenderPlugin{}, core_graph::CoreGraphPlugin{}, sprite_render::SpriteRenderPlugin{});
    app.world_mut().insert_resource(camera::ClearColor{color::Color::linear_rgba(0.12f, 0.12f, 0.12f, 1)});
    app.add_systems(Startup, into(setup));
    app.run();
}
