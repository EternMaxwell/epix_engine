#include <gtest/gtest.h>

#include <array>
#include <epix/render/gpu_readback.hpp>
#include <stdexcept>

#include "../../image/header/texture_format_reference.hpp"

namespace {
namespace readback = epix::render::readback;
using epix::test::FormatCase;

class ReadbackFormatMetadata : public ::testing::TestWithParam<FormatCase> {};

TEST_P(ReadbackFormatMetadata, UsesThePinnedImagePixelSizeContract) {
    const auto& item = GetParam();
    if (item.block_width != 1 || item.block_height != 1) {
        EXPECT_EQ(readback::texture_format_pixel_size(item.format), 0u);
    } else if (!item.bytes) {
        EXPECT_THROW(static_cast<void>(readback::texture_format_pixel_size(item.format)), std::runtime_error);
    } else {
        EXPECT_EQ(readback::texture_format_pixel_size(item.format), *item.bytes);
    }
}

INSTANTIATE_TEST_SUITE_P(NativeFormats,
                         ReadbackFormatMetadata,
                         ::testing::ValuesIn(epix::test::texture_format_cases),
                         [](const ::testing::TestParamInfo<FormatCase>& info) { return info.param.name; });

TEST(ReadbackLayout, NormalizedPackedAndDepthFormatsUseAlignedRows) {
    constexpr std::array cases{
        std::pair{wgpu::TextureFormat::eR16Unorm, 256u},     std::pair{wgpu::TextureFormat::eR16Snorm, 256u},
        std::pair{wgpu::TextureFormat::eRG16Unorm, 512u},    std::pair{wgpu::TextureFormat::eRG16Snorm, 512u},
        std::pair{wgpu::TextureFormat::eRGBA16Unorm, 768u},  std::pair{wgpu::TextureFormat::eRGBA16Snorm, 768u},
        std::pair{wgpu::TextureFormat::eRGB9E5Ufloat, 512u}, std::pair{wgpu::TextureFormat::eStencil8, 256u},
        std::pair{wgpu::TextureFormat::eDepth16Unorm, 256u}, std::pair{wgpu::TextureFormat::eDepth32Float, 512u}};
    for (const auto [format, row_bytes] : cases) {
        SCOPED_TRACE(static_cast<unsigned>(format));
        const auto layout = readback::layout_data({65, 3, 2}, format);
        EXPECT_EQ(layout.offset, 0u);
        EXPECT_EQ(layout.bytesPerRow, row_bytes);
        EXPECT_EQ(layout.rowsPerImage, 3u);
    }
}

TEST(ReadbackLayout, CompressedLayersUseBlockRowsEvenThoughTheProducerSkipsThem) {
    constexpr std::array cases{
        std::pair{wgpu::TextureFormat::eBC1RGBAUnorm, 4u}, std::pair{wgpu::TextureFormat::eBC3RGBAUnorm, 4u},
        std::pair{wgpu::TextureFormat::eETC2RGBA8Unorm, 4u}, std::pair{wgpu::TextureFormat::eASTC6x5Unorm, 5u},
        std::pair{wgpu::TextureFormat::eASTC12x12Unorm, 12u}};
    for (const auto [format, block_height] : cases) {
        SCOPED_TRACE(static_cast<unsigned>(format));
        const auto layout = readback::layout_data({24, 24, 2}, format);
        EXPECT_EQ(layout.bytesPerRow, WGPU_COPY_STRIDE_UNDEFINED);
        EXPECT_EQ(layout.rowsPerImage, 24u / block_height);
    }
}

TEST(ReadbackLayout, SingleRowDoesNotAskForAnUnavailableAllAspectPixelSize) {
    for (const auto format :
         {wgpu::TextureFormat::eDepth24Plus, wgpu::TextureFormat::eDepth24PlusStencil8,
          wgpu::TextureFormat::eDepth32FloatStencil8, wgpu::TextureFormat::eNV12, wgpu::TextureFormat::eP010}) {
        const auto layout = readback::layout_data({4, 1, 1}, format);
        EXPECT_EQ(layout.bytesPerRow, WGPU_COPY_STRIDE_UNDEFINED);
        EXPECT_EQ(layout.rowsPerImage, WGPU_COPY_STRIDE_UNDEFINED);
        EXPECT_THROW(static_cast<void>(readback::layout_data({4, 2, 1}, format)), std::runtime_error);
    }
}
}  // namespace
