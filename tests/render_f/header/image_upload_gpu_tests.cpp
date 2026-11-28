#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <epix/image.hpp>
#include <epix/render/fallback_image.hpp>
#include <string>
#include <tuple>
#include <vector>

namespace {

namespace image   = epix::image;
namespace render  = epix::render;
using Preparation = render::RenderAsset<render::texture::GpuImage>;

std::vector<std::byte> upload_payload(std::size_t size) {
    std::vector<std::byte> result(size);
    for (std::size_t i = 0; i < size; ++i) result[i] = static_cast<std::byte>(i % 256);
    return result;
}

class ImageUploadGpu : public ::testing::Test {
   protected:
    wgpu::Instance instance;
    wgpu::Adapter adapter;
    wgpu::Device device;
    wgpu::Queue queue;
    render::DefaultImageSampler default_sampler;
    bool supports_bc = false;

    void SetUp() override {
        instance = wgpu::createInstance();
        if (!instance) GTEST_SKIP() << "WebGPU instance is unavailable";
        adapter = instance.requestAdapter(wgpu::RequestAdapterOptions{});
        if (!adapter) GTEST_SKIP() << "WebGPU adapter is unavailable";
        supports_bc = adapter.hasFeature(wgpu::FeatureName::eTextureCompressionBC);
        auto desc   = wgpu::DeviceDescriptor{};
        const std::array features{wgpu::FeatureName::eTextureCompressionBC};
        if (supports_bc) desc.setRequiredFeatures(features);
        device = adapter.requestDevice(desc);
        ASSERT_TRUE(device);
        queue = device.getQueue();
        ASSERT_TRUE(queue);
        default_sampler.sampler = device.createSampler();
        ASSERT_TRUE(default_sampler.sampler);
        device.pushErrorScope(wgpu::ErrorFilter::eValidation);
    }

    void TearDown() override {
        if (!device || !default_sampler.sampler) return;
        bool completed = false;
        auto error     = wgpu::ErrorType::eNoError;
        auto status    = wgpu::PopErrorScopeStatus::eError;
        std::string message;
        device.popErrorScope(
            wgpu::PopErrorScopeCallbackInfo{}
                .setMode(wgpu::CallbackMode::eAllowProcessEvents)
                .setCallback([&](wgpu::PopErrorScopeStatus result, wgpu::ErrorType type, wgpu::StringView text) {
                    status    = result;
                    error     = type;
                    message   = std::string_view(text);
                    completed = true;
                }));
        for (unsigned i = 0; i < 1000 && !completed; ++i) device.poll(wgpu::Bool{true});
        EXPECT_TRUE(completed);
        EXPECT_EQ(status, wgpu::PopErrorScopeStatus::eSuccess);
        EXPECT_EQ(error, wgpu::ErrorType::eNoError) << message;
    }

    auto prepare(image::Image& asset, const render::texture::GpuImage* previous = nullptr) {
        const epix::ecs::Tick tick{0};
        const auto ticks = epix::ecs::Ticks::from_ticks(tick, tick, tick, tick);
        Preparation::Param params{epix::ecs::Res<wgpu::Device>{&device, ticks},
                                  epix::ecs::Res<wgpu::Queue>{&queue, ticks},
                                  epix::ecs::Res<render::DefaultImageSampler>{&default_sampler, ticks}};
        return Preparation{}.prepare_asset(std::move(asset), epix::assets::AssetId<image::Image>::invalid(), params,
                                           previous);
    }

    // Buffer-command copies still require 256-byte rows. Unpad only the copied
    // region to compare the actual GPU subresource with the original upload.
    std::vector<std::byte> read(const wgpu::Texture& texture,
                                std::uint32_t mip,
                                std::uint32_t layer,
                                wgpu::Extent3D extent,
                                std::uint32_t row_bytes,
                                std::uint32_t block_rows) {
        const auto bytes = std::uint64_t{256} * block_rows * extent.depthOrArrayLayers;
        auto buffer      = device.createBuffer(wgpu::BufferDescriptor{}.setSize(bytes).setUsage(
            wgpu::BufferUsage::eCopyDst | wgpu::BufferUsage::eMapRead));
        auto encoder     = device.createCommandEncoder();
        encoder.copyTextureToBuffer(wgpu::TexelCopyTextureInfo{}
                                        .setTexture(texture)
                                        .setMipLevel(mip)
                                        .setOrigin({0, 0, layer})
                                        .setAspect(wgpu::TextureAspect::eAll),
                                    wgpu::TexelCopyBufferInfo{}.setBuffer(buffer).setLayout(
                                        wgpu::TexelCopyBufferLayout{}.setBytesPerRow(256).setRowsPerImage(block_rows)),
                                    extent);
        queue.submit(encoder.finish());
        bool completed = false;
        std::vector<std::byte> result;
        buffer.mapAsync(wgpu::MapMode::eRead, 0, bytes,
                        wgpu::BufferMapCallbackInfo{}
                            .setMode(wgpu::CallbackMode::eAllowProcessEvents)
                            .setCallback([&](wgpu::MapAsyncStatus status, wgpu::StringView) {
                                if (status == wgpu::MapAsyncStatus::eSuccess) {
                                    const auto* source =
                                        static_cast<const std::byte*>(buffer.getConstMappedRange(0, bytes));
                                    if (source) {
                                        const auto rows = std::size_t{block_rows} * extent.depthOrArrayLayers;
                                        result.resize(rows * row_bytes);
                                        for (std::size_t row = 0; row < rows; ++row) {
                                            std::memcpy(result.data() + row * row_bytes, source + row * 256, row_bytes);
                                        }
                                    }
                                    buffer.unmap();
                                }
                                completed = true;
                            }));
        for (unsigned i = 0; i < 1000 && !completed; ++i) device.poll(wgpu::Bool{true});
        EXPECT_TRUE(completed);
        return result;
    }
};

TEST_F(ImageUploadGpu, InitializedDataAddsCopyDstWithoutChangingTheSourceDescriptor) {
    auto asset                     = image::Image::create2d(2, 2, wgpu::TextureFormat::eRGBA8Unorm);
    asset.texture_descriptor.usage = wgpu::TextureUsage::eTextureBinding | wgpu::TextureUsage::eCopySrc;
    const auto declared_usage      = asset.texture_descriptor.usage;
    const auto data                = upload_payload(16);
    asset.set_data(data);
    auto prepared = prepare(asset);
    ASSERT_TRUE(prepared);
    EXPECT_EQ(asset.texture_descriptor.usage, declared_usage);
    EXPECT_EQ(prepared->texture.getUsage(), declared_usage | wgpu::TextureUsage::eCopyDst);
    EXPECT_TRUE(prepared->had_data);
    EXPECT_EQ(read(prepared->texture, 0, 0, {2, 2, 1}, 8, 2), data);
}

TEST_F(ImageUploadGpu, AbsentDataRetainsTheDeclaredUsage) {
    auto asset = image::Image::create2d(2, 2, wgpu::TextureFormat::eRGBA8Unorm);
    asset.set_data(std::nullopt);
    asset.texture_descriptor.usage = wgpu::TextureUsage::eTextureBinding;
    auto prepared                  = prepare(asset);
    ASSERT_TRUE(prepared);
    EXPECT_EQ(prepared->texture.getUsage(), wgpu::TextureUsage::eTextureBinding);
    EXPECT_FALSE(prepared->had_data);
}

TEST_F(ImageUploadGpu, ResizeWithNoDataCopiesThePreviousTexture) {
    auto asset = image::Image::create2d(2, 2, wgpu::TextureFormat::eRGBA8Unorm);
    asset.texture_descriptor.usage = wgpu::TextureUsage::eTextureBinding | wgpu::TextureUsage::eCopySrc |
                                     wgpu::TextureUsage::eCopyDst;
    const auto data = upload_payload(16);
    asset.set_data(data);
    auto original = prepare(asset);
    ASSERT_TRUE(original);

    asset.set_data(std::nullopt);
    asset.resize({3, 3, 1});
    asset.set_copy_on_resize(true);
    auto resized = prepare(asset, &*original);
    ASSERT_TRUE(resized);
    EXPECT_EQ(resized->size_2d(), glm::uvec2(3, 3));
    EXPECT_EQ(read(resized->texture, 0, 0, {2, 2, 1}, 8, 2), data);
}

TEST_F(ImageUploadGpu, DefaultTargetTexturePreservesContentsOnResize) {
    auto asset = image::Image::new_target_texture(2, 2, wgpu::TextureFormat::eRGBA8Unorm);
    const auto data = upload_payload(16);
    asset.set_data(data);
    auto original = prepare(asset);
    ASSERT_TRUE(original);

    asset.set_data(std::nullopt);
    asset.resize({3, 3, 1});
    auto resized = prepare(asset, &*original);
    ASSERT_TRUE(resized);
    EXPECT_EQ(resized->size_2d(), glm::uvec2(3, 3));
    EXPECT_EQ(read(resized->texture, 0, 0, {2, 2, 1}, 8, 2), data);
}

TEST_F(ImageUploadGpu, ExactAndTrailingDataUploadTheSameDeclaredTexels) {
    for (const auto count : {16u, 20u}) {
        auto asset = image::Image::create2d(2, 2, wgpu::TextureFormat::eRGBA8Unorm);
        asset.set_data(upload_payload(count));
        auto prepared = prepare(asset);
        ASSERT_TRUE(prepared);
        EXPECT_EQ(read(prepared->texture, 0, 0, {2, 2, 1}, 8, 2), upload_payload(16));
    }
}

TEST_F(ImageUploadGpu, EmptyAndShortPayloadsThrowWithBothNarrowAndAlignedRows) {
    for (const auto [width, height, count] : {std::tuple{2u, 2u, 0u}, {2u, 2u, 15u}, {64u, 1u, 0u}, {64u, 1u, 255u}}) {
        auto asset = image::Image::create2d(width, height, wgpu::TextureFormat::eRGBA8Unorm);
        asset.set_data(upload_payload(count));
        EXPECT_THROW(static_cast<void>(prepare(asset)), std::out_of_range);
    }
}

TEST_F(ImageUploadGpu, ShortLaterMipAndLayerThrowAfterTheValidPrefix) {
    for (const bool later_layer : {false, true}) {
        auto asset = image::Image::create2d_array(2, 2, later_layer ? 2u : 1u, wgpu::TextureFormat::eRGBA8Unorm);
        asset.texture_descriptor.mipLevelCount = later_layer ? 1u : 2u;
        asset.set_data(upload_payload(16));
        EXPECT_THROW(static_cast<void>(prepare(asset)), std::out_of_range);
    }
}

TEST_F(ImageUploadGpu, ShortUploadIsRejectedBeforeCreatingAnInvalidViewOrSampler) {
    auto asset = image::Image::create2d(2, 2, wgpu::TextureFormat::eRGBA8Unorm);
    asset.set_data(std::vector<std::byte>{});
    asset.texture_view_descriptor                        = wgpu::TextureViewDescriptor{}.setBaseMipLevel(7);
    asset.get_or_init_sampler_descriptor().lod_min_clamp = -1.0f;
    EXPECT_THROW(static_cast<void>(prepare(asset)), std::out_of_range);
    // TearDown's clean error scope proves neither invalid descriptor was used.
}

class CompressedImageUploadGpu
    : public ImageUploadGpu,
      public ::testing::WithParamInterface<std::tuple<wgpu::TextureFormat, image::TextureDataOrder>> {};

TEST_P(CompressedImageUploadGpu, EveryPhysicalMipAndLayerPreservesItsSourceBytes) {
    if (!supports_bc) GTEST_SKIP() << "Adapter does not support BC textures";
    const auto [format, order]             = GetParam();
    const auto block_size                  = format == wgpu::TextureFormat::eBC1RGBAUnorm ? 8u : 16u;
    const auto data                        = upload_payload(10 * block_size);
    auto asset                             = image::Image::create2d_array(8, 4, 2, format);
    asset.texture_descriptor.mipLevelCount = 4;
    asset.texture_descriptor.usage         = wgpu::TextureUsage::eTextureBinding | wgpu::TextureUsage::eCopySrc;
    asset.data_order                       = order;
    asset.set_data(data);
    auto prepared = prepare(asset);
    ASSERT_TRUE(prepared);
    // Independently recorded native block offsets, in units of one BC block.
    const std::array layer_major_offsets{0u, 2u, 3u, 4u, 5u, 7u, 8u, 9u};
    const std::array mip_major_offsets{0u, 4u, 6u, 8u, 2u, 5u, 7u, 9u};
    const auto& offsets = order == image::TextureDataOrder::LayerMajor ? layer_major_offsets : mip_major_offsets;
    for (std::uint32_t layer = 0; layer < 2; ++layer) {
        for (std::uint32_t mip = 0; mip < 4; ++mip) {
            const auto row_bytes = (mip == 0 ? 2u : 1u) * block_size;
            const auto offset    = offsets[layer * 4 + mip] * block_size;
            const std::vector<std::byte> expected(data.begin() + offset, data.begin() + offset + row_bytes);
            EXPECT_EQ(read(prepared->texture, mip, layer, {mip == 0 ? 8u : 4u, 4, 1}, row_bytes, 1), expected)
                << "layer=" << layer << " mip=" << mip;
        }
    }
}

INSTANTIATE_TEST_SUITE_P(
    BcFormatsAndOrders,
    CompressedImageUploadGpu,
    ::testing::Combine(::testing::Values(wgpu::TextureFormat::eBC1RGBAUnorm, wgpu::TextureFormat::eBC3RGBAUnorm),
                       ::testing::Values(image::TextureDataOrder::LayerMajor, image::TextureDataOrder::MipMajor)));

TEST_F(ImageUploadGpu, VolumeMipsUploadAllDepthSlices) {
    auto asset                             = image::Image::create3d(2, 3, 4, wgpu::TextureFormat::eR8Unorm);
    asset.texture_descriptor.mipLevelCount = 2;
    const auto data                        = upload_payload(26);
    asset.set_data(data);
    auto prepared = prepare(asset);
    ASSERT_TRUE(prepared);
    EXPECT_EQ(read(prepared->texture, 0, 0, {2, 3, 4}, 2, 3), std::vector<std::byte>(data.begin(), data.begin() + 24));
    EXPECT_EQ(read(prepared->texture, 1, 0, {1, 1, 2}, 1, 1), std::vector<std::byte>(data.begin() + 24, data.end()));
}

}  // namespace
