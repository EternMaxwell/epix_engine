// A stock ColorMaterial samples a prepared Image::new_target_texture. A graphics
// clear writes its sRGB view before the ordinary material draw each frame.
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
#include <utility>

using namespace epix;
using namespace epix::app;
using namespace epix::ecs;

int main() {
    App app = App::create();
    window::Window primary;
    primary.title = "Image target texture: sRGB attachment and material sampling";
    primary.size = {1280,720};
    app.add_plugins(TaskPoolPlugin{})
        .add_plugins(window::WindowPlugin{.primary_window=primary,.exit_condition=window::ExitCondition::OnPrimaryClosed})
        .add_plugins(input::InputPlugin{},time::TimePlugin{},sdl3::SDL3Plugin{},sdl3::SDL3RenderPlugin{})
        .add_plugins(transform::TransformPlugin{},camera::CameraPlugin{},assets::AssetPlugin{})
        .add_plugins(image::ImagePlugin{},mesh::MeshPlugin{},sprite::SpritePlugin{},render::FrameCountPlugin{})
        .add_plugins(render::RenderPlugin{},core_graph::CoreGraphPlugin{},sprite_render::SpriteRenderPlugin{});
    app.world_mut().insert_resource(camera::ClearColor{color::Color::linear_rgba(0.12f,0.12f,0.12f,1.0f)});
    const auto target = app.resource_mut<assets::Assets<image::Image>>().emplace(
        image::Image::new_target_texture(2,2,wgpu::TextureFormat::eRGBA8Unorm,wgpu::TextureFormat::eRGBA8UnormSrgb));
    app.add_systems(Startup,into([target](Commands commands,ResMut<assets::Assets<mesh::Mesh>> meshes,
                                       ResMut<assets::Assets<sprite_render::ColorMaterial>> materials) {
        auto projection = camera::OrthographicProjection::default_2d();
        projection.scaling_mode = camera::ScalingMode::FixedVertical{4.0f};
        commands.spawn(camera::Camera2d{},camera::Projection::orthographic(projection),
            transform::Transform{},core_graph::Tonemapping::None,render::view::Msaa::Off);
        sprite_render::ColorMaterial material;
        material.texture = target;
        commands.spawn(mesh::Mesh2d{meshes->emplace(mesh::Rectangle(2.0f,2.0f).mesh().build())},
            sprite_render::MeshMaterial2d<sprite_render::ColorMaterial>{materials->emplace(std::move(material))},
            transform::Transform{});
    }));
    app.get_sub_app_mut(render::Render)->get().add_systems(render::Render,
        into([id=target.id()](Res<wgpu::Device> device,Res<wgpu::Queue> queue,
                            Res<render::RenderAssets<render::texture::GpuImage>> images) {
            const auto* prepared = images->get(id);
            if (!prepared) return;
            auto encoder = device->createCommandEncoder();
            {
                auto pass = encoder.beginRenderPass(wgpu::RenderPassDescriptor{}.setColorAttachments(std::array{
                    wgpu::RenderPassColorAttachment{}.setView(prepared->texture_view)
                        .setLoadOp(wgpu::LoadOp::eClear).setStoreOp(wgpu::StoreOp::eStore)
                        .setClearValue({0.5,0.25,0.75,1.0})}));
                pass.end();
            }
            queue->submit(encoder.finish());
        }).in_set(render::RenderSystems::PrepareResources));
    app.run();
}
