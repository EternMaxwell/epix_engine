#include <gtest/gtest.h>

#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/camera.hpp>
#include <epix/core_graph.hpp>
#include <epix/image.hpp>
#include <epix/mesh.hpp>
#include <epix/pbr/pbr_plugin.hpp>
#include <epix/render.hpp>
#include <epix/shader.hpp>
#include <epix/task.hpp>
#include <epix/time.hpp>
#include <epix/transform.hpp>
#include <epix/window.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <optional>
#include <thread>

TEST(PbrShaderLibraries, EveryAppRetainsLibrariesWithoutConsumerHandles) {
    namespace assets = epix::assets;
    namespace shader = epix::shader;
    namespace render = epix::render;
    epix::task::IoTaskPool::get_or_init(epix::task::TaskPoolBuilder{}.num_threads(4).build());
    constexpr std::array paths{"embedded://pbr/utils.slang", "embedded://pbr/clustered_forward.slang",
                               "embedded://pbr/light_probe.slang", "embedded://pbr/shadow_sampling.slang",
                               "embedded://pbr/shadows.slang", "embedded://pbr/rgb9e5.slang"};
    for (int generation = 0; generation < 3; ++generation) {
        SCOPED_TRACE(generation);
        auto app = epix::app::App::create();
        app.add_events<epix::window::WindowClosed>();
        app.add_plugins(epix::time::TimePlugin{}, epix::camera::CameraPlugin{}, assets::AssetPlugin{},
                        epix::image::ImagePlugin{}, epix::mesh::MeshPlugin{}, epix::transform::TransformPlugin{},
                        shader::ShaderPlugin{}, render::FrameCountPlugin{});
        render::WgpuSettings settings;
        settings.backends = render::Backends::Dx12;
        app.add_plugins(render::RenderPlugin{
            .render_creation = render::RenderCreation::automatic(std::move(settings)),
            .synchronous_pipeline_compilation = true});
        app.add_plugins(epix::core_graph::CoreGraphPlugin{}, epix::pbr::PbrPlugin{});
        app.resource_scope([&](epix::app::internal::Plugins& plugins) { plugins.ready_all(app); });
        const auto& server = app.resource<assets::AssetServer>();
        std::array<std::optional<assets::UntypedAssetId>, paths.size()> ids;
        for (std::size_t index = 0; index < paths.size(); ++index) {
            // Query weak identities: retaining test-owned handles would hide a
            // missing plugin owner or a first-App static ownership defect.
            ids[index] = server.get_path_id(assets::AssetPath{paths[index]});
            EXPECT_TRUE(ids[index]) << paths[index];
        }
        const auto pump = [&] {
            app.run_schedule(epix::app::PreUpdate);
            app.run_schedule(epix::app::PostUpdate);
            app.run_schedule(epix::app::Last);
            std::this_thread::yield();
        };
        const auto loaded = [&] {
            return std::ranges::all_of(ids, [&](const auto& id) {
                return !id || server.is_loaded_with_dependencies(*id);
            });
        };
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!loaded() && std::chrono::steady_clock::now() < deadline) pump();
        for (int frame = 0; frame < 64; ++frame) pump();
        const auto& shaders = app.resource<assets::Assets<shader::Shader>>();
        for (std::size_t index = 0; index < paths.size(); ++index) {
            SCOPED_TRACE(paths[index]);
            if (!ids[index]) continue;
            EXPECT_TRUE(server.is_loaded_with_dependencies(*ids[index]));
            EXPECT_TRUE(shaders.get(ids[index]->typed<shader::Shader>()));
        }
    }
}
