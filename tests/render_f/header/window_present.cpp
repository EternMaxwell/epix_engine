#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <epix/assets.hpp>
#include <epix/camera.hpp>
#include <epix/extract.hpp>
#include <epix/input.hpp>
#include <epix/mesh.hpp>
#include <epix/render.hpp>
#include <epix/render/schedule.hpp>
#include <epix/render/window.hpp>
#include <epix/sdl3/core.hpp>
#include <epix/sdl3/render.hpp>
#include <epix/time.hpp>
#include <expected>
#include <optional>
#include <span>
#include <system_error>
#include <utility>

namespace {
using namespace epix;
using namespace epix::ecs;

// These tests need an SDL video driver that can create a WebGPU surface.
TEST(CameraRenderPlugin, hidden_sdl_window_redirects_resizes_and_presents_native_output) {
    namespace graph = render::graph;
    enum class Scene { Window };
    struct ClearOutput final : graph::Node {
        const bool& reject;

        explicit ClearOutput(const bool& reject) : reject(reject) {}

        STDEXEC::task<std::expected<void, graph::RunError>> run(
            graph::GraphContext&, graph::RenderContext& ctx, const World& world, std::optional<Entity> view) const override {
            if (!view) co_return std::unexpected(graph::RunError{graph::NodeRunError::MissingView{}});
            if (const auto target = world.entity(*view).get<render::view::ViewTarget>()) {
                const auto color = target->get().output().color_attachment(glm::vec4(0, 1, 0, 1));
                ctx.command_encoder()
                    .beginRenderPass(wgpu::RenderPassDescriptor{}.setColorAttachments(std::span{&color, 1}))
                    .end();
                if (reject) {
                    co_return std::unexpected(graph::RunError{graph::NodeRunError::Custom{
                        std::make_error_code(std::errc::operation_canceled), "discard window output"}});
                }
            }
            co_return std::expected<void, graph::RunError>{};
        }
    };
    std::atomic_uint presented{0};
    std::atomic_bool checked_redirect{false};
    std::atomic_bool resized_presented{false};
    bool reject_output = false;
    bool checked_rejection = false;
    bool redirecting = false;
    glm::ivec2 redirected_extent{};
    auto main = app::App::create();
    window::Window win;
    win.visible = false;
    win.size    = {64, 48};
    win.title   = "F camera test";
    main.add_plugins(app::TaskPoolPlugin{}, window::WindowPlugin{.primary_window = win}, input::InputPlugin{},
                     time::TimePlugin{}, sdl3::SDL3Plugin{}, sdl3::SDL3RenderPlugin{}, assets::AssetPlugin{},
                     transform::TransformPlugin{}, camera::CameraPlugin{});
    main.world_mut().init_resource<assets::Assets<mesh::Mesh>>();
    main.world_mut().init_resource<assets::Assets<image::Image>>();
    main.add_plugins(render::RenderPlugin{});
    main.world_mut().spawn(camera::Camera2d{}, render::camera::CameraRenderGraph{Scene::Window});
    auto& target = main.sub_app_mut(render::Render);
    auto& root = target.world_mut().resource_mut<graph::FrameGraph>();
    auto scene = root.add_sub_graph(Scene::Window);
    ASSERT_TRUE(scene);
    ASSERT_TRUE(scene->get().add_node<ClearOutput>(render::camera::CameraNode::Output, reject_output));
    target.add_systems(
        render::Render,
        into([&](Res<render::window::ExtractedWindows> windows, Res<wgpu::Device> device,
                 ResMut<render::view::ViewTargetAttachments> outputs) {
            reject_output = presented.load() == 1 && !checked_rejection;
            if (reject_output) return;
            if (presented.load() != 1 || checked_redirect.load()) return;
            ASSERT_TRUE(windows->primary);
            const auto& window = windows->windows.at(*windows->primary);
            ASSERT_TRUE(window.has_swapchain_texture());
            redirected_extent  = {window.physical_width, window.physical_height};
            const auto native_format = window.swapchain_texture.texture.getFormat();
            EXPECT_EQ(window.swapchain_texture_format, native_format);
            const auto format  = window.swapchain_texture_view_format;
            const auto texture = device->createTexture(wgpu::TextureDescriptor{}
                                                           .setSize({static_cast<uint32_t>(redirected_extent.x),
                                                                     static_cast<uint32_t>(redirected_extent.y), 1})
                                                           .setFormat(format)
                                                           .setUsage(wgpu::TextureUsage::eRenderAttachment));
            const auto id = camera::NormalizedRenderTarget{epix::window::NormalizedWindowRef{window.entity}}.identity();
            outputs->attachments.insert_or_assign(id,
                                                  render::view::OutputColorAttachment{texture.createView(), format});
            redirecting = true;
        }).in_set(render::RenderSystems::Create));
    target.add_systems(
        render::Render,
        into([&](Res<render::window::ExtractedWindows> windows, Query<const render::view::ViewTarget&> targets) {
            if (!windows->primary) return;
            const auto& window = windows->windows.at(*windows->primary);
            for (const auto& view : targets.iter()) {
                if (!view.output().was_written()) continue;
                if (reject_output) {
                    EXPECT_FALSE(window.has_swapchain_texture());
                    checked_rejection = true;
                } else if (redirecting) {
                    EXPECT_TRUE(window.has_swapchain_texture());
                    EXPECT_NE(window.swapchain_texture_view.raw(), view.output().view().raw());
                    checked_redirect.store(true);
                    redirecting = false;
                } else if (!window.needs_initial_present && !window.has_swapchain_texture()) {
                    ++presented;
                    if (checked_redirect.load() &&
                        glm::ivec2(window.physical_width, window.physical_height) != redirected_extent) {
                        EXPECT_EQ(view.main_texture().getWidth(), static_cast<unsigned>(window.physical_width));
                        EXPECT_EQ(view.main_texture().getHeight(), static_cast<unsigned>(window.physical_height));
                        resized_presented.store(true);
                    }
                }
            }
        }).after(render::RenderSystems::Cleanup));
    unsigned frames       = 0;
    bool requested_resize = false;
    main.add_systems(app::Update, into([&](Query<Mut<window::Window>, With<window::PrimaryWindow>> windows,
                                           EventWriter<app::AppExit> exit) {
                         if (!requested_resize && checked_redirect.load()) {
                             for (auto window : windows.iter()) {
                                 const auto [width, height] = window.get().size;
                                 window->size               = {width + 128, height + 96};
                             }
                             requested_resize = true;
                         }
                         if (++frames == 80 || resized_presented.load()) exit.write(app::AppExit{});
                     }));
    main.run();
    EXPECT_GE(presented.load(), 2u);
    EXPECT_TRUE(checked_rejection);
    EXPECT_TRUE(checked_redirect.load());
    EXPECT_TRUE(resized_presented.load());
}

enum class CameraResizeChange { Retarget, Deactivate };

class WindowResizeWithUnpresentedImage : public ::testing::TestWithParam<CameraResizeChange> {};

TEST_P(WindowResizeWithUnpresentedImage, reacquires_the_resized_surface_when_the_camera_leaves) {
    enum class Stage { HoldImage, RequestResize, WaitForResize, Verify, Done };
    std::atomic<Stage> stage{Stage::HoldImage};
    const bool retarget = GetParam() == CameraResizeChange::Retarget;

    auto main = app::App::create();
    window::Window win;
    win.visible = false;
    win.size    = {64, 48};
    win.title   = "F window resize test";
    auto old_extent = win.physical_size;
    main.add_plugins(app::TaskPoolPlugin{}, window::WindowPlugin{.primary_window = win}, input::InputPlugin{},
                     time::TimePlugin{}, sdl3::SDL3Plugin{}, sdl3::SDL3RenderPlugin{}, assets::AssetPlugin{},
                     transform::TransformPlugin{}, camera::CameraPlugin{});
    auto& source = main.world_mut();
    source.init_resource<assets::Assets<mesh::Mesh>>();
    source.init_resource<assets::Assets<image::Image>>();
    main.add_plugins(render::RenderPlugin{});
    const auto other_window  = source.spawn(win).id();
    const auto source_camera = source.spawn(camera::Camera2d{}).id();
    auto& target = main.sub_app_mut(render::Render);
    using ViewTarget = render::view::ViewTarget;
    target.add_systems(
        render::Render,
        into([&](Res<render::window::ExtractedWindows> windows,
                 Query<Item<extract::SourceEntity, Opt<const ViewTarget&>>> peers) {
            const auto current = stage.load();
            if (current != Stage::HoldImage && current != Stage::Verify) return;
            if (!windows->primary) return;
            const auto& resized = windows->windows.at(*windows->primary);
            for (auto&& [mapping, view] : peers.iter()) {
                if (mapping.id() != source_camera) continue;
                if (current == Stage::HoldImage) {
                    // With no graph route, only the window's initial image is presented.
                    // Wait for the camera to hold the subsequent, unpresented attachment.
                    if (!resized.needs_initial_present && resized.has_swapchain_texture() && view &&
                        view->get().output().view().raw() == resized.swapchain_texture_view.raw())
                        stage.store(Stage::RequestResize);
                    return;
                }
                // SDL's Main update can overlap the preceding Render update.
                if (old_extent == std::pair{resized.physical_width, resized.physical_height}) return;
                ASSERT_TRUE(resized.has_swapchain_texture());
                EXPECT_EQ(resized.swapchain_texture.texture.getWidth(), static_cast<unsigned>(resized.physical_width));
                EXPECT_EQ(resized.swapchain_texture.texture.getHeight(), static_cast<unsigned>(resized.physical_height));
                if (retarget) {
                    ASSERT_TRUE(view);
                    const auto& other = windows->windows.at(other_window);
                    ASSERT_TRUE(other.has_swapchain_texture());
                    EXPECT_EQ(view->get().output().view().raw(), other.swapchain_texture_view.raw());
                } else {
                    EXPECT_FALSE(view);
                }
                stage.store(Stage::Done);
                return;
            }
        }).after(render::RenderSystems::Cleanup));

    unsigned frames = 0;
    main.add_systems(app::Update, into([&](Query<Mut<window::Window>, With<window::PrimaryWindow>> windows,
                                           Query<Mut<camera::Camera>> cameras,
                                           Commands commands,
                                           EventWriter<app::AppExit> exit) {
                         const auto current = stage.load();
                         if (++frames == 80 || current == Stage::Done) {
                             exit.write(app::AppExit{});
                             return;
                         }
                         if (current != Stage::RequestResize && current != Stage::WaitForResize) return;

                         auto primary = windows.single();
                         ASSERT_TRUE(primary);
                         if (current == Stage::RequestResize) {
                             old_extent = primary->get().physical_size;
                             const auto [width, height] = primary->get().size;
                             primary->get_mut().size = {width + 128, height + 96};
                             stage.store(Stage::WaitForResize);
                         } else if (primary->get().physical_size != old_extent) {
                             // Change the camera in the same Main update that first sees the resize.
                             if (retarget)
                                 commands.entity(source_camera).insert(camera::RenderTarget::from_window(other_window));
                             else
                                 cameras.get(source_camera).value()->is_active = false;
                             stage.store(Stage::Verify);
                         }
                     }));

    main.run();
    EXPECT_EQ(stage.load(), Stage::Done);
}

INSTANTIATE_TEST_SUITE_P(CameraLeavesWindow,
                         WindowResizeWithUnpresentedImage,
                         ::testing::Values(CameraResizeChange::Retarget, CameraResizeChange::Deactivate),
                         [](const auto& info) {
                             return info.param == CameraResizeChange::Retarget ? "Retarget" : "Deactivate";
                         });
}  // namespace
