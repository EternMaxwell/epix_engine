#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/core_graph.hpp>
#include <epix/sdl3/core.hpp>
#include <epix/sdl3/render.hpp>
#include <epix/image.hpp>
#include <epix/input.hpp>
#include <epix/mesh.hpp>
#include <epix/render.hpp>
#include <epix/sprite.hpp>
#include <epix/sprite_render.hpp>
#include <epix/time.hpp>
#include <epix/transform.hpp>
#include <epix/window.hpp>
#include <glm/glm.hpp>
#include <array>
#include <print>
#include <stdexcept>
#include <utility>

using namespace epix;

namespace {
struct PrimitiveBuildersExamplePlugin {
    void ready(app::App& app) {
        auto& world       = app.world_mut();
        auto& mesh_assets = world.resource_mut<assets::Assets<mesh::Mesh>>();
        auto& materials   = world.resource_mut<assets::Assets<sprite_render::ColorMaterial>>();

        mesh::Mesh circle    = mesh::Circle{80.0f};
        mesh::Mesh ellipse   = mesh::Ellipse{105.0f, 70.0f}.mesh().with_resolution(48);
        mesh::Mesh hexagon   = mesh::RegularPolygon{85.0f, 6};
        mesh::Mesh rectangle = mesh::Rectangle{170.0f, 120.0f};

        mesh::MeshVertexBufferLayouts layouts;
        const auto actual_layout = rectangle.get_mesh_vertex_buffer_layout(layouts);
        const auto dense_layout = mesh::VertexBufferLayout::from_vertex_formats(wgpu::VertexStepMode::eVertex,
            std::array{wgpu::VertexFormat::eFloat32x3, wgpu::VertexFormat::eFloat32x3, wgpu::VertexFormat::eFloat32x2});
        if (dense_layout != actual_layout.value->layout()) throw std::runtime_error("Primitive layout differs");
        const auto shifted = mesh::VertexBufferLayout{dense_layout}.offset_locations_by(5);
        if (shifted.attributes[2].shader_location != 7 || mesh::INDEX_BUFFER_ASSET_INDEX != 0 ||
            mesh::VERTEX_ATTRIBUTE_BUFFER_ID != 10) throw std::runtime_error("Mesh layout API contract differs");
        std::println("[mesh-layout-contract] formats=3 stride=32 locations=5,6,7 constants=0,10 scene=unchanged");

        using BaseKey = mesh::BaseMeshPipelineKey;
        auto key = BaseKey::from_primitive_topology(rectangle.primitive_topology());
        const auto original_bits = key.bits();
        key.insert(BaseKey::MORPH_TARGETS);
        auto names = key.iter_names();
        const auto named = names.next();
        if (!named || named->first != "MORPH_TARGETS" || names.next() ||
            names.remaining().bits() != original_bits || BaseKey::from_iter(key.iter()) != key)
            throw std::runtime_error("Mesh key iteration contract differs");
        key.remove(BaseKey::MORPH_TARGETS);
        if (key.bits() != original_bits || key.primitive_topology() != rectangle.primitive_topology())
            throw std::runtime_error("Mesh key topology changed");
        std::println("[mesh-key-contract] named=1 roundtrip=true topology=unchanged scene=unchanged");

        std::println("Primitive builders: circle={} ellipse={} hexagon={} rectangle={} vertices",
                     circle.count_vertices(), ellipse.count_vertices(), hexagon.count_vertices(),
                     rectangle.count_vertices());

        const auto circle_handle    = mesh_assets.emplace(std::move(circle));
        const auto ellipse_handle   = mesh_assets.emplace(std::move(ellipse));
        const auto hexagon_handle   = mesh_assets.emplace(std::move(hexagon));
        const auto rectangle_handle = mesh_assets.emplace(std::move(rectangle));

        world.spawn(camera::Camera2d{}, transform::Transform{});
        world.spawn(mesh::Mesh2d{circle_handle},
                    sprite_render::MeshMaterial2d<sprite_render::ColorMaterial>{
                        materials.emplace(sprite_render::ColorMaterial{
                            .color = ::epix::color::Color::linear_rgba(0.98f, 0.43f, 0.36f, 1.0f),
                            .mode = sprite_render::AlphaMode2dOpaque{}})},
                    transform::Transform{.translation = {-390.0f, 0.0f, 0.0f}});
        world.spawn(mesh::Mesh2d{ellipse_handle},
                    sprite_render::MeshMaterial2d<sprite_render::ColorMaterial>{
                        materials.emplace(sprite_render::ColorMaterial{
                            .color = ::epix::color::Color::linear_rgba(0.98f, 0.72f, 0.27f, 1.0f),
                            .mode = sprite_render::AlphaMode2dOpaque{}})},
                    transform::Transform{.translation = {-130.0f, 0.0f, 0.0f}});
        world.spawn(mesh::Mesh2d{hexagon_handle},
                    sprite_render::MeshMaterial2d<sprite_render::ColorMaterial>{
                        materials.emplace(sprite_render::ColorMaterial{
                            .color = ::epix::color::Color::linear_rgba(0.30f, 0.82f, 0.58f, 1.0f),
                            .mode = sprite_render::AlphaMode2dOpaque{}})},
                    transform::Transform{.translation = {130.0f, 0.0f, 0.0f}});
        world.spawn(mesh::Mesh2d{rectangle_handle},
                    sprite_render::MeshMaterial2d<sprite_render::ColorMaterial>{
                        materials.emplace(sprite_render::ColorMaterial{
                            .color = ::epix::color::Color::linear_rgba(0.36f, 0.61f, 0.96f, 1.0f),
                            .mode = sprite_render::AlphaMode2dOpaque{}})},
                    transform::Transform{.translation = {390.0f, 0.0f, 0.0f}});
    }
};
}  // namespace

int main() {
    auto app = app::App::create();

    window::Window primary_window;
    primary_window.title = "Bevy Primitive Builders | circle | ellipse | hexagon | rectangle";
    primary_window.size  = {1100, 600};

    app.add_plugins(app::TaskPoolPlugin{})
        .add_plugins(window::WindowPlugin{
            .primary_window = primary_window,
            .exit_condition = window::ExitCondition::OnPrimaryClosed,
        })
        .add_plugins(input::InputPlugin{})
        .add_plugins(time::TimePlugin{})
        .add_plugins(sdl3::SDL3Plugin{})
        .add_plugins(sdl3::SDL3RenderPlugin{})
        .add_plugins(transform::TransformPlugin{})
        .add_plugins(render::FrameCountPlugin{})
        .add_plugins(camera::CameraPlugin{})
        .add_plugins(assets::AssetPlugin{})
        .add_plugins(image::ImagePlugin{})
        .add_plugins(render::RenderPlugin{})
        .add_plugins(core_graph::CoreGraphPlugin{})
        .add_plugins(mesh::MeshPlugin{})
        .add_plugins(sprite::SpritePlugin{})
        .add_plugins(sprite_render::Mesh2dRenderPlugin{})
        .add_plugins(sprite_render::ColorMaterialPlugin{})
        .add_plugins(PrimitiveBuildersExamplePlugin{});

    app.run();
}
