#include <gtest/gtest.h>

#include <array>
#include <epix/image.hpp>
#include <optional>
#include <stdexcept>
#include <variant>

#include "texture_format_reference.hpp"

namespace {
using epix::test::FormatCase;
class ImageFormatMetadata : public ::testing::TestWithParam<FormatCase> {};
TEST(ImageFormatComponents, SignedNormalizedAndPlanarFormatsMatchNativeComponents) {
    EXPECT_EQ(epix::image::texture_format_components(wgpu::TextureFormat::eR16Snorm), 1u);
    EXPECT_EQ(epix::image::texture_format_components(wgpu::TextureFormat::eRG16Snorm), 2u);
    EXPECT_EQ(epix::image::texture_format_components(wgpu::TextureFormat::eRGBA16Snorm), 4u);
    EXPECT_EQ(epix::image::texture_format_components(wgpu::TextureFormat::eNV12), 3u);
    EXPECT_EQ(epix::image::texture_format_components(wgpu::TextureFormat::eP010), 3u);
}

TEST_P(ImageFormatMetadata, PixelSizeMatchesPinnedNativeFormatMetadata) {
    const auto& item = GetParam();
    if (item.block_width != 1 || item.block_height != 1) {
        const auto result = epix::image::texture_format_pixel_size(item.format);
        ASSERT_FALSE(result.has_value());
        const auto* error =
            std::get_if<epix::image::TextureAccessError::UnsupportedTextureFormat>(&result.error().value);
        ASSERT_NE(error, nullptr);
        EXPECT_EQ(error->format, item.format);
    } else if (!item.bytes) {
        EXPECT_THROW(static_cast<void>(epix::image::texture_format_pixel_size(item.format)), std::runtime_error);
    } else {
        const auto result = epix::image::texture_format_pixel_size(item.format);
        ASSERT_TRUE(result.has_value());
        EXPECT_EQ(*result, *item.bytes);
    }
}
INSTANTIATE_TEST_SUITE_P(NativeFormats,
                         ImageFormatMetadata,
                         ::testing::ValuesIn(epix::test::texture_format_cases),
                         [](const ::testing::TestParamInfo<FormatCase>& info) { return info.param.name; });
}  // namespace
