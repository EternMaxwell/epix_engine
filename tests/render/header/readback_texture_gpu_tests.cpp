#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <epix/app.hpp>
#include <epix/image.hpp>
#include <epix/render/gpu_readback.hpp>
#include <string>
#include <tuple>
#include <vector>

namespace {
namespace app      = epix::app;
namespace ecs      = epix::ecs;
namespace image    = epix::image;
namespace render   = epix::render;
namespace readback = render::readback;

void submit_prepared_readbacks(ecs::World& world) {
    auto encoder = world.resource<wgpu::Device>().createCommandEncoder();
    render::submit_readback_commands(world, encoder);
    world.resource<wgpu::Queue>().submit(encoder.finish());
}

struct ReadbackFormatCase {
    enum class Initialization { Bytes, DepthClear, StencilClear };
    wgpu::TextureFormat format;
    std::uint32_t pixel_size;
    bool normalized16;
    const char* name;
    Initialization initialization = Initialization::Bytes;
};

class ScheduledImageReadback : public ::testing::TestWithParam<ReadbackFormatCase> {};

TEST_P(ScheduledImageReadback, PreparesCopiesMapsAndReusesTheTransferBuffer) {
    const auto item = GetParam();
    auto instance   = wgpu::createInstance();
    ASSERT_TRUE(instance);
    auto adapter = instance.requestAdapter(wgpu::RequestAdapterOptions{}.setBackendType(wgpu::BackendType::eVulkan));
    ASSERT_TRUE(adapter);
    std::vector<wgpu::FeatureName> features;
    for (const auto feature : {wgpu::FeatureName::eTextureFormatsTier1, wgpu::FeatureName::eTextureFormat16bitNorm}) {
        if (adapter.hasFeature(feature)) features.push_back(feature);
    }
    if (item.normalized16 && features.empty()) GTEST_SKIP() << "Adapter has no 16-bit normalized texture feature";
    auto device = adapter.requestDevice(wgpu::DeviceDescriptor{}.setRequiredFeatures(features));
    ASSERT_TRUE(device);
    auto queue = device.getQueue();
    ASSERT_TRUE(queue);
    device.pushErrorScope(wgpu::ErrorFilter::eValidation);

    // Use a genuine weak UUID handle and the ordinary render-asset map lookup.
    const auto uuid = uuids::uuid::from_string("e91c92ec-fb08-4261-bdd6-697325bd9001").value();
    const epix::assets::Handle<image::Image> handle{uuid};
    auto source                 = image::Image::create2d(3, 2, item.format);
    const std::size_t row_bytes = 3 * item.pixel_size;
    std::vector<std::byte> pixels(2 * row_bytes);
    for (std::size_t i = 0; i < pixels.size(); ++i) pixels[i] = static_cast<std::byte>((17 * i + 9) % 256);
    if (item.initialization == ReadbackFormatCase::Initialization::Bytes) {
        source.set_data(pixels);
    } else {
        source.set_data(std::nullopt);
        source.texture_descriptor.usage = wgpu::TextureUsage::eRenderAttachment | wgpu::TextureUsage::eCopySrc;
    }
    render::DefaultImageSampler sampler{device.createSampler()};
    const ecs::Tick tick{0};
    const auto ticks  = ecs::Ticks::from_ticks(tick, tick, tick, tick);
    using Preparation = render::RenderAsset<render::texture::GpuImage>;
    auto prepared     = Preparation{}.prepare_asset(
        std::move(source), handle.id(),
        Preparation::Param{ecs::Res<wgpu::Device>{&device, ticks}, ecs::Res<wgpu::Queue>{&queue, ticks},
                           ecs::Res<render::DefaultImageSampler>{&sampler, ticks}},
        nullptr);
    ASSERT_TRUE(prepared);

    // Depth/stencil formats are initialized through their native render-clear
    // path, avoiding unsupported queue writes or made-up copy aspects.
    if (item.initialization != ReadbackFormatCase::Initialization::Bytes) {
        auto attachment = wgpu::RenderPassDepthStencilAttachment{}.setView(prepared->texture_view);
        if (item.initialization == ReadbackFormatCase::Initialization::DepthClear) {
            attachment.setDepthLoadOp(wgpu::LoadOp::eClear)
                .setDepthStoreOp(wgpu::StoreOp::eStore)
                .setDepthClearValue(0.5f)
                .setStencilReadOnly(true);
        } else {
            attachment.setStencilLoadOp(wgpu::LoadOp::eClear)
                .setStencilStoreOp(wgpu::StoreOp::eStore)
                .setStencilClearValue(66)
                .setDepthReadOnly(true);
        }
        auto encoder = device.createCommandEncoder();
        auto pass    = encoder.beginRenderPass(wgpu::RenderPassDescriptor{}.setDepthStencilAttachment(attachment));
        pass.end();
        queue.submit(encoder.finish());
    }

    auto application = app::App::create();
    auto& world      = application.world_mut();
    world.insert_resource(device.clone());
    world.insert_resource(queue.clone());
    world.init_resource<render::RenderAssets<render::texture::GpuImage>>();
    world.resource_mut<render::RenderAssets<render::texture::GpuImage>>().emplace(handle.id(), std::move(*prepared));
    world.init_resource<render::RenderAssets<render::GpuShaderStorageBuffer>>();
    world.init_resource<readback::GpuReadbackBufferPool>();
    world.init_resource<readback::GpuReadbacks>();
    const auto main_entity = world.spawn().id();
    world.spawn(render::sync_world::MainEntity{main_entity}, render::Readback::texture(handle));
    application.add_systems(app::Update,
                            ecs::into(render::prepare_buffers, submit_prepared_readbacks, render::map_buffers).chain());

    ecs::Events<render::ReadbackComplete> completed;
    readback::GpuReadbackMaxUnusedFrames maximum_unused;
    ecs::Tick added{0}, modified{0};
    const auto mutable_ticks = ecs::TicksMut::from_ticks(added, modified, tick, tick);
    wgpu::Buffer previous_buffer;
    for (unsigned frame = 0; frame < 2; ++frame) {
        application.update();
        auto& requests = world.resource_mut<readback::GpuReadbacks>();
        auto& pool     = world.resource_mut<readback::GpuReadbackBufferPool>();
        ASSERT_TRUE(requests.requested.empty());
        ASSERT_EQ(requests.mapped.size(), 1u) << "Scheduled prepare_buffers must not skip a supported format";
        const auto& request = requests.mapped.front();
        EXPECT_EQ(request.entity, main_entity);
        EXPECT_TRUE(request.pooled_buffer);
        EXPECT_EQ(request.buffer.getSize(), 512u);
        if (frame) EXPECT_EQ(request.buffer, previous_buffer);
        previous_buffer = request.buffer;

        // Exercise the real completion consumer and pool return as callbacks arrive.
        for (unsigned attempt = 0; attempt < 1000 && !requests.mapped.empty(); ++attempt) {
            device.poll(wgpu::Bool{true});
            render::sync_readbacks(
                app::Extract<ecs::ResMut<ecs::Events<render::ReadbackComplete>>>{&completed, mutable_ticks},
                ecs::ResMut<readback::GpuReadbackBufferPool>{&pool, mutable_ticks},
                ecs::ResMut<readback::GpuReadbacks>{&requests, mutable_ticks},
                ecs::Res<readback::GpuReadbackMaxUnusedFrames>{&maximum_unused, ticks});
        }
        EXPECT_TRUE(requests.mapped.empty());
        ASSERT_EQ(completed.size(), frame + 1u);
        const auto* event = completed.get(completed.tail() - 1);
        ASSERT_NE(event, nullptr);
        EXPECT_EQ(event->entity, main_entity);
        ASSERT_EQ(event->data.size(), 512u);
        for (std::size_t y = 0; y < 2; ++y) {
            if (item.initialization == ReadbackFormatCase::Initialization::Bytes) {
                for (std::size_t x = 0; x < row_bytes; ++x) {
                    EXPECT_EQ(event->data[y * 256 + x], std::to_integer<std::uint8_t>(pixels[y * row_bytes + x]));
                }
            } else {
                for (std::size_t x = 0; x < 3; ++x) {
                    const auto* bytes = event->data.data() + y * 256 + x * item.pixel_size;
                    if (item.initialization == ReadbackFormatCase::Initialization::StencilClear) {
                        EXPECT_EQ(*bytes, 66u);
                    } else if (item.format == wgpu::TextureFormat::eDepth32Float) {
                        float value{};
                        std::memcpy(&value, bytes, sizeof(value));
                        EXPECT_FLOAT_EQ(value, 0.5f);
                    } else {
                        std::uint16_t value{};
                        std::memcpy(&value, bytes, sizeof(value));
                        EXPECT_NEAR(static_cast<float>(value) / 65535.0f, 0.5f, 1.0f / 65535.0f);
                    }
                }
            }
        }
        ASSERT_EQ(pool.buffers.at(512).size(), 1u);
        EXPECT_FALSE(pool.buffers.at(512).front().taken);
    }

    bool finished     = false;
    auto error        = wgpu::ErrorType::eNoError;
    auto scope_status = wgpu::PopErrorScopeStatus::eError;
    std::string message;
    device.popErrorScope(
        wgpu::PopErrorScopeCallbackInfo{}
            .setMode(wgpu::CallbackMode::eAllowProcessEvents)
            .setCallback([&](wgpu::PopErrorScopeStatus status, wgpu::ErrorType type, wgpu::StringView text) {
                scope_status = status;
                error        = type;
                message      = std::string_view(text);
                finished     = true;
            }));
    for (unsigned attempt = 0; attempt < 1000 && !finished; ++attempt) device.poll(wgpu::Bool{true});
    EXPECT_TRUE(finished);
    EXPECT_EQ(scope_status, wgpu::PopErrorScopeStatus::eSuccess);
    EXPECT_EQ(error, wgpu::ErrorType::eNoError) << message;
}

constexpr ReadbackFormatCase cases[]{
    {wgpu::TextureFormat::eRGBA8Unorm, 4, false, "Rgba8Control"},
    {wgpu::TextureFormat::eR16Unorm, 2, true, "R16Unorm"},
    {wgpu::TextureFormat::eR16Snorm, 2, true, "R16Snorm"},
    {wgpu::TextureFormat::eRG16Unorm, 4, true, "Rg16Unorm"},
    {wgpu::TextureFormat::eRG16Snorm, 4, true, "Rg16Snorm"},
    {wgpu::TextureFormat::eRGBA16Unorm, 8, true, "Rgba16Unorm"},
    {wgpu::TextureFormat::eRGBA16Snorm, 8, true, "Rgba16Snorm"},
    {wgpu::TextureFormat::eRGB9E5Ufloat, 4, false, "Rgb9e5"},
    {wgpu::TextureFormat::eStencil8, 1, false, "Stencil8", ReadbackFormatCase::Initialization::StencilClear},
    {wgpu::TextureFormat::eDepth16Unorm, 2, false, "Depth16", ReadbackFormatCase::Initialization::DepthClear},
    {wgpu::TextureFormat::eDepth32Float, 4, false, "Depth32", ReadbackFormatCase::Initialization::DepthClear}};
INSTANTIATE_TEST_SUITE_P(Formats,
                         ScheduledImageReadback,
                         ::testing::ValuesIn(cases),
                         [](const ::testing::TestParamInfo<ReadbackFormatCase>& info) { return info.param.name; });
}  // namespace
