#include <gtest/gtest.h>

#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/camera.hpp>
#include <epix/image.hpp>
#include <epix/mesh.hpp>
#include <epix/render.hpp>
#include <epix/shader.hpp>
#include <epix/task.hpp>
#include <epix/time.hpp>
#include <epix/window.hpp>

#include <cstdlib>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
namespace render = epix::render;

void set_env(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value) setenv(name, value, 1);
    else unsetenv(name);
#endif
}

// Each test owns and restores its environment. Actual selected adapter info is
// asserted; setting WGPU_BACKEND by itself is not backend execution evidence.
class RendererBackendSettings : public testing::Test {
    std::vector<std::pair<std::string, std::optional<std::string>>> saved_env;

   protected:
    void SetUp() override {
        epix::task::IoTaskPool::get_or_init(epix::task::TaskPoolBuilder{}.num_threads(4).build());
        for (const char* name : {"WGPU_BACKEND", "WGPU_ADAPTER_NAME", "WGPU_FORCE_FALLBACK_ADAPTER",
                                 "WGPU_SETTINGS_PRIO", "WGPU_DX12_COMPILER"}) {
            const char* value = std::getenv(name);
            saved_env.emplace_back(name, value ? std::optional<std::string>{value} : std::nullopt);
            set_env(name, nullptr);
        }
    }
    void TearDown() override {
        for (const auto& [name, value] : saved_env) set_env(name.c_str(), value ? value->c_str() : nullptr);
    }
    void expect_backend(render::WgpuSettings settings, wgpu::BackendType expected) {
        // A baseline device suffices to test instance and adapter selection.
        settings.priority = render::WgpuSettingsPriority::Compatibility;
        auto app = epix::app::App::create();
        app.add_events<epix::window::WindowClosed>();
        app.add_plugins(epix::time::TimePlugin{}, epix::camera::CameraPlugin{}, epix::assets::AssetPlugin{},
                        epix::image::ImagePlugin{}, epix::mesh::MeshPlugin{}, epix::shader::ShaderPlugin{},
                        render::FrameCountPlugin{});
        ASSERT_NO_THROW(app.add_plugins(render::RenderPlugin{
            .render_creation = render::RenderCreation::automatic(std::move(settings)),
            .synchronous_pipeline_compilation = true}));
        const auto& info = app.resource<render::RenderAdapterInfo>();
        EXPECT_EQ(info.backend_type, expected) << "Selected device: " << info.device;
        const auto& adapter = app.resource<wgpu::Adapter>();
        wgpu::AdapterInfo native;
        ASSERT_EQ(adapter.getInfo(&native), wgpu::Status::eSuccess);
        EXPECT_EQ(native.backendType, expected);
    }

    void expect_no_backend(render::Backends backends) {
        render::WgpuSettings settings;
        settings.backends = backends;
        auto app = epix::app::App::create();
        app.add_events<epix::window::WindowClosed>();
        app.add_plugins(epix::time::TimePlugin{}, epix::camera::CameraPlugin{}, epix::assets::AssetPlugin{},
                        epix::image::ImagePlugin{}, epix::mesh::MeshPlugin{}, epix::shader::ShaderPlugin{},
                        render::FrameCountPlugin{});
        EXPECT_THROW(app.add_plugins(render::RenderPlugin{
            .render_creation = render::RenderCreation::automatic(std::move(settings))}), std::runtime_error);
        EXPECT_FALSE(app.world().get_resource<wgpu::Instance>());
        EXPECT_FALSE(app.world().get_resource<wgpu::Adapter>());
    }
};

TEST_F(RendererBackendSettings, VulkanMaskSelectsVulkan) {
    render::WgpuSettings settings;
    settings.backends = render::Backends::Vulkan;
    expect_backend(std::move(settings), wgpu::BackendType::eVulkan);
}

TEST_F(RendererBackendSettings, EmptyMaskDoesNotEnableAllNativeBackends) {
    expect_no_backend(render::Backends::empty());
}

TEST_F(RendererBackendSettings, NoopOnlyMaskDoesNotEnableHardwareBackends) {
    expect_no_backend(render::Backends::Noop);
}

#ifdef _WIN32
TEST_F(RendererBackendSettings, Dx12MaskSelectsDx12) {
    render::WgpuSettings settings;
    settings.backends = render::Backends::Dx12;
    expect_backend(std::move(settings), wgpu::BackendType::eD3D12);
}

TEST_F(RendererBackendSettings, NamedSelectionObeysDx12Mask) {
    render::WgpuSettings settings;
    settings.backends = render::Backends::Dx12;
    settings.adapter_name = ""; // Every name matches: the instance mask must still be respected.
    expect_backend(std::move(settings), wgpu::BackendType::eD3D12);
}

TEST_F(RendererBackendSettings, UnmatchedNameFallsBackWithinDx12Mask) {
    render::WgpuSettings settings;
    settings.backends = render::Backends::Dx12;
    settings.adapter_name = "epix-intentionally-unmatched-adapter-name";
    expect_backend(std::move(settings), wgpu::BackendType::eD3D12);
}

TEST_F(RendererBackendSettings, EnvironmentBackendReachesNativeSelection) {
    set_env("WGPU_BACKEND", "dx12");
    expect_backend(render::WgpuSettings{}, wgpu::BackendType::eD3D12);
}
#endif
} // namespace
