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

#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>

namespace {
struct IoTaskPoolInit {
    IoTaskPoolInit() {
        epix::task::IoTaskPool::get_or_init(epix::task::TaskPoolBuilder{}.num_threads(4).build());
    }
} io_task_pool_init;

struct BorderCase {
    epix::image::ImageSamplerBorderColor color;
    std::array<std::uint8_t, 4> rgba;
};

class ImageSamplerBorders : public testing::TestWithParam<BorderCase> {};

// A graphics-only sampling oracle: inside texels stay green, while out-of-range
// samples carry the selected border RGBA, including its alpha channel.
TEST_P(ImageSamplerBorders, ActualSamplerReturnsItsBorderAndPreservesInteriorTexels) {
    namespace render = epix::render;
    auto app = epix::app::App::create();
    app.add_events<epix::window::WindowClosed>();
    app.add_plugins(epix::time::TimePlugin{}, epix::camera::CameraPlugin{}, epix::assets::AssetPlugin{},
                    epix::image::ImagePlugin{}, epix::mesh::MeshPlugin{}, epix::shader::ShaderPlugin{},
                    render::FrameCountPlugin{});
    ASSERT_NO_THROW(app.add_plugins(render::RenderPlugin{}));
    const auto& world = app.get_sub_app_mut(render::Render)->get().world();
    const auto& device = world.resource<wgpu::Device>();
    const auto& queue = world.resource<wgpu::Queue>();
    if (!device.hasFeature(wgpu::FeatureName(wgpu::NativeFeature::eAddressModeClampToBorder))) {
        GTEST_SKIP() << "Adapter lacks native clamp-to-border sampling";
    }
    device.pushErrorScope(wgpu::ErrorFilter::eValidation);
    epix::image::ImageSamplerDescriptor descriptor;
    descriptor.set_address_mode(epix::image::ImageAddressMode::ClampToBorder);
    descriptor.border_color = GetParam().color;
    const auto sampler = device.createSampler(descriptor.as_wgpu());
    const auto texture = device.createTexture(wgpu::TextureDescriptor{}.setSize({1, 1, 1})
        .setFormat(wgpu::TextureFormat::eRGBA8Unorm)
        .setUsage(wgpu::TextureUsage::eTextureBinding | wgpu::TextureUsage::eCopyDst));
    const std::array<std::uint8_t, 4> green{0, 255, 0, 255};
    queue.writeTexture(wgpu::TexelCopyTextureInfo{}.setTexture(texture), green.data(), green.size(),
        wgpu::TexelCopyBufferLayout{}.setBytesPerRow(4).setRowsPerImage(1), {1, 1, 1});
    // Descriptor handles are borrowed; retain each owning view through its API call.
    const auto texture_view = texture.createView();
    const std::array entries{
        wgpu::BindGroupLayoutEntry{}.setBinding(0).setVisibility(wgpu::ShaderStage::eFragment)
            .setTexture(wgpu::TextureBindingLayout{}.setSampleType(wgpu::TextureSampleType::eFloat)
                .setViewDimension(wgpu::TextureViewDimension::e2D)),
        wgpu::BindGroupLayoutEntry{}.setBinding(1).setVisibility(wgpu::ShaderStage::eFragment)
            .setSampler(wgpu::SamplerBindingLayout{}.setType(wgpu::SamplerBindingType::eFiltering))};
    const auto layout = device.createBindGroupLayout(wgpu::BindGroupLayoutDescriptor{}.setEntries(entries));
    const std::array resources{
        wgpu::BindGroupEntry{}.setBinding(0).setTextureView(texture_view),
        wgpu::BindGroupEntry{}.setBinding(1).setSampler(sampler)};
    const auto group = device.createBindGroup(wgpu::BindGroupDescriptor{}.setLayout(layout).setEntries(resources));
    const auto pipeline_layout = device.createPipelineLayout(
        wgpu::PipelineLayoutDescriptor{}.setBindGroupLayouts(std::array{layout}));
    constexpr auto shader_source = R"wgsl(
@group(0) @binding(0) var image: texture_2d<f32>;
@group(0) @binding(1) var image_sampler: sampler;
@vertex fn vertex(@builtin(vertex_index) index: u32) -> @builtin(position) vec4<f32> {
    let positions = array(vec2(-1.0,-1.0), vec2(3.0,-1.0), vec2(-1.0,3.0));
    return vec4(positions[index],0.0,1.0);
}
@fragment fn fragment(@builtin(position) position: vec4<f32>) -> @location(0) vec4<f32> {
    let uv = select(vec2(0.5,0.5),vec2(2.0,0.5),position.x >= 4.0);
    return textureSampleLevel(image,image_sampler,uv,0.0);
}
)wgsl";
    const auto shader = device.createShaderModule(wgpu::ShaderModuleDescriptor{}.setNextInChain(
        wgpu::ShaderSourceWGSL{}.setCode(shader_source)));
    const std::array targets{wgpu::ColorTargetState{}.setFormat(wgpu::TextureFormat::eRGBA8Unorm)};
    const auto pipeline = device.createRenderPipeline(wgpu::RenderPipelineDescriptor{}.setLayout(pipeline_layout)
        .setVertex(wgpu::VertexState{}.setModule(shader).setEntryPoint("vertex"))
        .setFragment(wgpu::FragmentState{}.setModule(shader).setEntryPoint("fragment").setTargets(targets))
        .setPrimitive(wgpu::PrimitiveState{}.setTopology(wgpu::PrimitiveTopology::eTriangleList)));
    const auto output = device.createTexture(wgpu::TextureDescriptor{}.setSize({8, 1, 1})
        .setFormat(wgpu::TextureFormat::eRGBA8Unorm)
        .setUsage(wgpu::TextureUsage::eRenderAttachment | wgpu::TextureUsage::eCopySrc));
    const auto readback = device.createBuffer(wgpu::BufferDescriptor{}.setSize(256)
        .setUsage(wgpu::BufferUsage::eCopyDst | wgpu::BufferUsage::eMapRead));
    const auto encoder = device.createCommandEncoder();
    const auto output_view = output.createView();
    const std::array attachments{wgpu::RenderPassColorAttachment{}.setView(output_view)
        .setLoadOp(wgpu::LoadOp::eClear).setStoreOp(wgpu::StoreOp::eStore)};
    {
        const auto pass = encoder.beginRenderPass(wgpu::RenderPassDescriptor{}.setColorAttachments(attachments));
        pass.setPipeline(pipeline);
        pass.setBindGroup(0, group, std::span<const std::uint32_t>{});
        pass.draw(3, 1, 0, 0);
        pass.end();
    }
    encoder.copyTextureToBuffer(wgpu::TexelCopyTextureInfo{}.setTexture(output),
        wgpu::TexelCopyBufferInfo{}.setBuffer(readback).setLayout(
            wgpu::TexelCopyBufferLayout{}.setBytesPerRow(256).setRowsPerImage(1)), {8, 1, 1});
    queue.submit(encoder.finish());
    struct Result { bool done=false, mapped=false; std::array<std::uint8_t, 32> pixels{}; };
    auto result = std::make_shared<Result>();
    readback.mapAsync(wgpu::MapMode::eRead, 0, 256, wgpu::BufferMapCallbackInfo{}
        .setMode(wgpu::CallbackMode::eAllowProcessEvents)
        .setCallback([result, readback](wgpu::MapAsyncStatus status, wgpu::StringView) {
            if (status == wgpu::MapAsyncStatus::eSuccess) {
                std::memcpy(result->pixels.data(), readback.getConstMappedRange(0, 256), result->pixels.size());
                readback.unmap(); result->mapped=true;
            }
            result->done=true;
        }));
    for (unsigned attempt=0; attempt<1000 && !result->done; ++attempt) device.poll(wgpu::Bool{true});
    ASSERT_TRUE(result->mapped);
    for (std::size_t pixel=0; pixel<8; ++pixel) {
        const auto& expected = pixel<4 ? green : GetParam().rgba;
        for (std::size_t channel=0; channel<4; ++channel) {
            EXPECT_EQ(result->pixels[pixel*4+channel], expected[channel]) << pixel << ':' << channel;
        }
    }
    struct Validation { bool done=false; wgpu::ErrorType error=wgpu::ErrorType::eNoError; };
    auto validation = std::make_shared<Validation>();
    device.popErrorScope(wgpu::PopErrorScopeCallbackInfo{}.setMode(wgpu::CallbackMode::eAllowProcessEvents)
        .setCallback([validation](wgpu::PopErrorScopeStatus status, wgpu::ErrorType error, wgpu::StringView message) {
            EXPECT_EQ(status, wgpu::PopErrorScopeStatus::eSuccess);
            EXPECT_EQ(error, wgpu::ErrorType::eNoError) << std::string_view(message);
            validation->error=error; validation->done=true;
        }));
    for (unsigned attempt=0; attempt<1000 && !validation->done; ++attempt) device.poll(wgpu::Bool{true});
    EXPECT_TRUE(validation->done);
    EXPECT_EQ(validation->error, wgpu::ErrorType::eNoError);
}

// Zero's feature-gated Metal behaviour is covered by the public/native conversion
// test. These three colours are the clamp-to-border graphics contract on Vulkan/DX12.
INSTANTIATE_TEST_SUITE_P(Native, ImageSamplerBorders, testing::Values(
    BorderCase{epix::image::ImageSamplerBorderColor::TransparentBlack,{0,0,0,0}},
    BorderCase{epix::image::ImageSamplerBorderColor::OpaqueBlack,{0,0,0,255}},
    BorderCase{epix::image::ImageSamplerBorderColor::OpaqueWhite,{255,255,255,255}}));
}  // namespace
