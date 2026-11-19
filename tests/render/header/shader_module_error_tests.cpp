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
#include <epix/transform.hpp>
#include <epix/window.hpp>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <future>
#include <memory>
#include <string>
#include <thread>
#include <tuple>
#include <variant>
#include <vector>

namespace {
namespace assets = epix::assets;
namespace render = epix::render;
namespace shader = epix::shader;

// Minimal compute module assembled for Vulkan1.1 and checked with spirv-val.
// The invalid variant changes only OpFunctionEnd's opcode, exercising native
// SPIR-V parsing after the asset and shader-cache layers have accepted bytes.
shader::Shader spirv(bool valid, shader::ValidateShader validation) {
    std::array words{
        0x07230203u, 0x00010300u, 0x00070000u, 0x00000005u, 0x00000000u,
        0x00020011u, 0x00000001u, 0x0003000eu, 0x00000000u, 0x00000001u,
        0x0005000fu, 0x00000005u, 0x00000001u, 0x6e69616du, 0x00000000u,
        0x00060010u, 0x00000001u, 0x00000011u, 0x00000001u, 0x00000001u,
        0x00000001u, 0x00020013u, 0x00000002u, 0x00030021u, 0x00000003u,
        0x00000002u, 0x00050036u, 0x00000002u, 0x00000001u, 0x00000000u,
        0x00000003u, 0x000200f8u, 0x00000004u, 0x000100fdu, 0x00010038u,
    };
    if (!valid) words.back() = 0x0001ffffu;
    std::vector<std::uint8_t> bytes(sizeof(words));
    std::memcpy(bytes.data(), words.data(), bytes.size());
    auto result = shader::Shader::from_spirv(std::move(bytes), assets::AssetPath{"module-errors/compute.spv"});
    result.validate_shader = validation;
    return result;
}

class ShaderModuleErrors : public testing::TestWithParam<std::tuple<bool, shader::ValidateShader>> {
   protected:
    epix::app::App app = epix::app::App::create();

    void SetUp() override {
        epix::task::IoTaskPool::get_or_init(epix::task::TaskPoolBuilder{}.num_threads(4).build());
        app.add_events<epix::window::WindowClosed>();
        app.add_plugins(epix::time::TimePlugin{}, epix::transform::TransformPlugin{}, epix::camera::CameraPlugin{}, assets::AssetPlugin{},
                        epix::image::ImagePlugin{}, epix::mesh::MeshPlugin{}, shader::ShaderPlugin{},
                        render::FrameCountPlugin{});
        ASSERT_NO_THROW(app.add_plugins(render::RenderPlugin{
            .synchronous_pipeline_compilation = std::get<0>(GetParam())}));
    }

    void tick() {
        app.run_schedule(epix::app::PreUpdate);
        app.run_schedule(epix::app::PostUpdate);
        app.run_schedule(epix::app::Last);
    }

    bool wait(render::CachedComputePipelineId id) {
        const auto& server = app.resource<render::PipelineServer>();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        tick();
        do {
            // Asset replacement must be extracted before inspecting a state
            // that may still describe the shader's previous version.
            tick();
            const auto state = server.get_compute_pipeline_state(id);
            if (state && (std::holds_alternative<render::Pipeline>(state->get()) ||
                          std::holds_alternative<render::PipelineServerError>(state->get()))) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    }

    void expect_module_error(render::CachedComputePipelineId id) {
        const auto result = app.resource<render::PipelineServer>().get_compute_pipeline(id);
        ASSERT_FALSE(result.has_value()) << "a non-null invalid native handle must not become a ready pipeline";
        const auto* pipeline_error = std::get_if<render::PipelineServerError>(&result.error());
        ASSERT_NE(pipeline_error, nullptr);
        const auto* shader_error = std::get_if<shader::ShaderCacheError>(pipeline_error);
        ASSERT_NE(shader_error, nullptr);
        const auto* module_error = std::get_if<shader::ShaderCacheError::CreateShaderModule>(&shader_error->data);
        ASSERT_NE(module_error, nullptr) << shader_error->message();
        EXPECT_FALSE(module_error->wgpu_message.empty());
        EXPECT_FALSE(shader_error->is_recoverable());
    }

    void expect_outer_scope_clean() {
        auto result = std::make_shared<std::promise<std::pair<wgpu::ErrorType, std::string>>>();
        auto future = result->get_future();
        const auto& device = app.resource<wgpu::Device>();
        device.popErrorScope(wgpu::PopErrorScopeCallbackInfo()
            .setMode(wgpu::CallbackMode::eAllowSpontaneous)
            .setCallback(wgpu::PopErrorScopeCallback(
                [result](wgpu::PopErrorScopeStatus status, wgpu::ErrorType type, wgpu::StringView message) {
                    EXPECT_EQ(status, wgpu::PopErrorScopeStatus::eSuccess);
                    result->set_value({type, std::string(std::string_view(message))});
                })));
        ASSERT_EQ(future.wait_for(std::chrono::seconds(5)), std::future_status::ready);
        const auto [type, message] = future.get();
        EXPECT_EQ(type, wgpu::ErrorType::eNoError) << message;
    }

    void dispatch_valid_pipeline(render::CachedComputePipelineId id) {
        const auto pipeline = app.resource<render::PipelineServer>().get_compute_pipeline(id);
        ASSERT_TRUE(pipeline.has_value());
        const auto& device = app.resource<wgpu::Device>();
        device.pushErrorScope(wgpu::ErrorFilter::eValidation);
        const auto encoder = device.createCommandEncoder();
        const auto pass = encoder.beginComputePass();
        pass.setPipeline(pipeline->get().pipeline());
        pass.dispatchWorkgroups(1, 1, 1);
        pass.end();
        device.getQueue().submit(encoder.finish());
        device.poll(wgpu::Bool(true));
        expect_outer_scope_clean();
    }
};

TEST_P(ShaderModuleErrors, RejectionAndAssetReplacementPreservePipelineState) {
    const auto validation = std::get<1>(GetParam());
    auto& shaders = app.resource_mut<assets::Assets<shader::Shader>>();
    const auto handle = shaders.emplace(spirv(false, validation));
    auto& server = app.resource<render::PipelineServer>();
    const auto id = server.queue_compute_pipeline({.label = "module error and recovery", .shader = handle,
                                                   .entry_point = std::string("main")});

    // A module error must be collected by the loader without leaking to the
    // caller's scope. No invalid pipeline is dispatched or submitted here.
    // The old loader aborts even in pipeline creation: an outer native scope
    // cannot catch its Rust ABI panic, so that baseline must run in isolation.
    app.resource<wgpu::Device>().pushErrorScope(wgpu::ErrorFilter::eValidation);
    EXPECT_TRUE(wait(id));
    expect_module_error(id);
    expect_outer_scope_clean();

    ASSERT_TRUE(shaders.insert(handle.id(), spirv(true, validation)));
    EXPECT_TRUE(wait(id));
    EXPECT_TRUE(server.get_compute_pipeline(id).has_value());
    dispatch_valid_pipeline(id);

    ASSERT_TRUE(shaders.insert(handle.id(), spirv(false, validation)));
    app.resource<wgpu::Device>().pushErrorScope(wgpu::ErrorFilter::eValidation);
    EXPECT_TRUE(wait(id));
    expect_module_error(id);
    expect_outer_scope_clean();

    auto wgsl = shader::Shader::from_wgsl("@compute @workgroup_size(1) fn main() {}",
                                          assets::AssetPath{"module-errors/compute.wgsl"});
    wgsl.validate_shader = validation;
    ASSERT_TRUE(shaders.insert(handle.id(), std::move(wgsl)));
    EXPECT_TRUE(wait(id));
    EXPECT_TRUE(server.get_compute_pipeline(id).has_value());
    dispatch_valid_pipeline(id);
}

INSTANTIATE_TEST_SUITE_P(CompilationModes, ShaderModuleErrors,
    testing::Combine(testing::Bool(), testing::Values(shader::ValidateShader::Enabled, shader::ValidateShader::Disabled)));
}  // namespace
