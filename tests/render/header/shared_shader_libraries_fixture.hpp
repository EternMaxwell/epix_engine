#pragma once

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
#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <span>
#include <thread>
#include <vector>

namespace shared_shader_test {
namespace render = epix::render;
namespace assets = epix::assets;
namespace shader = epix::shader;

class Graphics : public testing::Test {
   protected:
    epix::app::App app = epix::app::App::create();
    wgpu::Device device;
    wgpu::Queue queue;
    std::vector<std::array<float, 4>> pixels;

    void initialize(render::Backends backend, bool partially_bound = true) {
        epix::task::IoTaskPool::get_or_init(epix::task::TaskPoolBuilder{}.num_threads(4).build());
        app.add_events<epix::window::WindowClosed>();
        app.add_plugins(epix::time::TimePlugin{}, epix::transform::TransformPlugin{},
                        epix::camera::CameraPlugin{}, assets::AssetPlugin{}, epix::image::ImagePlugin{},
                        epix::mesh::MeshPlugin{}, shader::ShaderPlugin{}, render::FrameCountPlugin{});
        render::WgpuSettings settings;
        settings.backends = backend;
        if (!partially_bound) settings.disabled_features.emplace(
            std::initializer_list<wgpu::FeatureName>{wgpu::FeatureName::ePartiallyBoundBindingArray});
        ASSERT_NO_THROW(app.add_plugins(render::RenderPlugin{
            .render_creation = render::RenderCreation::automatic(std::move(settings)),
            .synchronous_pipeline_compilation = true}));
        device = app.resource<wgpu::Device>();
        queue = app.resource<wgpu::Queue>();
        device.pushErrorScope(wgpu::ErrorFilter::eValidation);
    }

    void tick() {
        app.run_schedule(epix::app::PreUpdate);
        app.run_schedule(epix::app::PostUpdate);
        app.run_schedule(epix::app::Last);
    }

    void draw(shader::Shader source, std::vector<render::BindGroupLayoutDescriptor> layouts,
              std::span<const wgpu::BindGroup> groups, std::uint32_t width, std::uint32_t height,
              shader::ShaderSpecializations specialization = {}) {
        pixels.clear();
        ASSERT_TRUE(device);
        const auto handle = app.resource_mut<assets::Assets<shader::Shader>>().emplace(std::move(source));
        auto& server = app.resource<render::PipelineServer>();
        const auto id = server.queue_render_pipeline(render::RenderPipelineDescriptor{
            .label = "shared render shader consumer",
            .layouts = std::move(layouts),
            .vertex = render::VertexState{.shader = handle, .specialization = specialization,
                                          .entry_point = std::string("vertex")},
            .primitive = wgpu::PrimitiveState{}.setTopology(wgpu::PrimitiveTopology::eTriangleList),
            .fragment = render::FragmentState{.shader = handle, .specialization = std::move(specialization),
                .entry_point = std::string("fragment"),
                .targets = {wgpu::ColorTargetState{}.setFormat(wgpu::TextureFormat::eRGBA32Float)}}});
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        while (!server.get_render_pipeline(id) && std::chrono::steady_clock::now() < deadline) {
            tick();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const auto pipeline = server.get_render_pipeline(id);
        ASSERT_TRUE(pipeline) << "Shared shader consumer did not create a graphics pipeline";
        const auto output = device.createTexture(wgpu::TextureDescriptor{}.setSize({width, height, 1})
            .setFormat(wgpu::TextureFormat::eRGBA32Float)
            .setUsage(wgpu::TextureUsage::eRenderAttachment | wgpu::TextureUsage::eCopySrc));
        const auto row_bytes = ((width * 16u + 255u) / 256u) * 256u;
        const auto buffer_size = std::uint64_t(row_bytes) * height;
        const auto readback = device.createBuffer(wgpu::BufferDescriptor{}.setSize(buffer_size)
            .setUsage(wgpu::BufferUsage::eCopyDst | wgpu::BufferUsage::eMapRead));
        const auto encoder = device.createCommandEncoder();
        const auto view = output.createView();
        const std::array attachments{wgpu::RenderPassColorAttachment{}.setView(view)
            .setLoadOp(wgpu::LoadOp::eClear).setStoreOp(wgpu::StoreOp::eStore)};
        {
            const auto pass = encoder.beginRenderPass(wgpu::RenderPassDescriptor{}.setColorAttachments(attachments));
            pass.setPipeline(pipeline->get().pipeline());
            for (std::uint32_t i = 0; i < groups.size(); ++i)
                pass.setBindGroup(i, groups[i], std::span<const std::uint32_t>{});
            pass.draw(3, 1, 0, 0);
            pass.end();
        }
        encoder.copyTextureToBuffer(wgpu::TexelCopyTextureInfo{}.setTexture(output),
            wgpu::TexelCopyBufferInfo{}.setBuffer(readback).setLayout(
                wgpu::TexelCopyBufferLayout{}.setBytesPerRow(row_bytes).setRowsPerImage(height)), {width, height, 1});
        queue.submit(encoder.finish());
        struct Read { std::atomic<bool> done{false}; bool mapped = false; std::vector<std::array<float, 4>> pixels; };
        const auto result = std::make_shared<Read>();
        readback.mapAsync(wgpu::MapMode::eRead, 0, buffer_size, wgpu::BufferMapCallbackInfo{}
            .setMode(wgpu::CallbackMode::eAllowProcessEvents)
            .setCallback([result, readback, width, height, row_bytes, buffer_size](wgpu::MapAsyncStatus status, wgpu::StringView) {
                if (status == wgpu::MapAsyncStatus::eSuccess) {
                    const auto* bytes = static_cast<const std::byte*>(readback.getConstMappedRange(0, buffer_size));
                    result->pixels.resize(width * height);
                    for (std::uint32_t y = 0; y < height; ++y)
                        std::memcpy(result->pixels.data() + y * width, bytes + y * row_bytes, width * 16u);
                    readback.unmap();
                    result->mapped = true;
                }
                result->done.store(true);
            }));
        for (unsigned i = 0; i < 1000 && !result->done.load(); ++i) device.poll(wgpu::Bool{true});
        ASSERT_TRUE(result->done.load());
        ASSERT_TRUE(result->mapped);
        pixels = std::move(result->pixels);
    }

    void TearDown() override {
        if (!device) return;
        struct Error { std::atomic<bool> done{false}; wgpu::ErrorType type{}; std::string message; };
        const auto result = std::make_shared<Error>();
        device.popErrorScope(wgpu::PopErrorScopeCallbackInfo{}.setMode(wgpu::CallbackMode::eAllowProcessEvents)
            .setCallback([result](wgpu::PopErrorScopeStatus status, wgpu::ErrorType type, wgpu::StringView message) {
                EXPECT_EQ(status, wgpu::PopErrorScopeStatus::eSuccess);
                result->type = type; result->message = std::string(std::string_view(message)); result->done.store(true);
            }));
        for (unsigned i = 0; i < 1000 && !result->done.load(); ++i) device.poll(wgpu::Bool{true});
        EXPECT_TRUE(result->done.load());
        EXPECT_EQ(result->type, wgpu::ErrorType::eNoError) << result->message;
    }
};
}  // namespace shared_shader_test
