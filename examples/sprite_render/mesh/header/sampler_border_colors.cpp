// Three unchanged stock ColorMaterial pipelines sample a green image outside its
// normalized UV range. Left-to-right borders: transparent black, black, white.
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
#include <array>

using namespace epix;
using namespace epix::app;
using namespace epix::ecs;

namespace {
void spawn_scene(Commands commands, ResMut<assets::Assets<image::Image>> images,
                 ResMut<assets::Assets<mesh::Mesh>> meshes,
                 ResMut<assets::Assets<sprite_render::ColorMaterial>> materials) {
    auto projection = camera::OrthographicProjection::default_2d();
    projection.scaling_mode = camera::ScalingMode::FixedVertical{4.0f};
    commands.spawn(camera::Camera2d{}, camera::Projection::orthographic(projection),
                   transform::Transform{}, core_graph::Tonemapping::None, render::view::Msaa::Off);
    auto rectangle = mesh::Rectangle(1.6f,1.6f).mesh().build();
    auto& uvs = *rectangle.attribute_mut(mesh::Mesh::ATTRIBUTE_UV_0)->get()
        .get_if<mesh::VertexAttributeValues::Float32x2>();
    for (auto& uv : uvs) uv = {uv[0]*2.0f-0.5f, uv[1]*2.0f-0.5f};
    const auto quad = meshes->emplace(std::move(rectangle));
    const std::array colors{image::ImageSamplerBorderColor::TransparentBlack,
                            image::ImageSamplerBorderColor::OpaqueBlack,
                            image::ImageSamplerBorderColor::OpaqueWhite};
    for (std::size_t index=0; index<colors.size(); ++index) {
        const std::array green{std::byte{0},std::byte{255},std::byte{0},std::byte{255}};
        auto texture_image = image::Image::new_fill({1,1,1},wgpu::TextureDimension::e2D,green,
            wgpu::TextureFormat::eRGBA8Unorm,
            static_cast<assets::RenderAssetUsages>(assets::MAIN_WORLD|assets::RENDER_WORLD));
        image::ImageSamplerDescriptor sampler;
        sampler.set_address_mode(image::ImageAddressMode::ClampToBorder);
        sampler.border_color = colors[index];
        texture_image.set_sampler_descriptor(sampler);
        sprite_render::ColorMaterial material;
        material.texture = images->emplace(std::move(texture_image));
        commands.spawn(mesh::Mesh2d{quad},
            sprite_render::MeshMaterial2d<sprite_render::ColorMaterial>{materials->emplace(std::move(material))},
            transform::Transform::from_xyz((static_cast<float>(index)-1.0f)*2.2f,0.0f,0.0f));
    }
}
}  // namespace

int main() {
    App app=App::create();
    window::Window primary;
    primary.title="Sampler borders: transparent | black | white";
    primary.size={1280,720};
    app.add_plugins(TaskPoolPlugin{})
        .add_plugins(window::WindowPlugin{.primary_window=primary,.exit_condition=window::ExitCondition::OnPrimaryClosed})
        .add_plugins(input::InputPlugin{},time::TimePlugin{},sdl3::SDL3Plugin{},sdl3::SDL3RenderPlugin{})
        .add_plugins(transform::TransformPlugin{},camera::CameraPlugin{},assets::AssetPlugin{})
        .add_plugins(image::ImagePlugin{},mesh::MeshPlugin{},sprite::SpritePlugin{},render::FrameCountPlugin{})
        .add_plugins(render::RenderPlugin{},core_graph::CoreGraphPlugin{},sprite_render::SpriteRenderPlugin{});
    app.world_mut().insert_resource(camera::ClearColor{color::Color::linear_rgba(0.12f,0.12f,0.12f,1.0f)});
    app.add_systems(Startup,into(spawn_scene));
    app.run();
}
