#include <gtest/gtest.h>

#include <array>
#include <epix/image.hpp>
#include <optional>
#include <stdexcept>
#include <variant>

#include "texture_format_reference.hpp"
#include "texture_sample_type_reference.hpp"

namespace {
using epix::test::FormatCase;

TEST(ImageFormatSampleType, EveryAvailableNativeFormatMatchesTheExecutedReference) {
    const std::array<std::optional<wgpu::TextureAspect>, 4> aspects{
        std::nullopt, wgpu::TextureAspect::eAll, wgpu::TextureAspect::eDepthOnly, wgpu::TextureAspect::eStencilOnly};
    const std::array feature{wgpu::FeatureName::eFloat32Filterable};
    for (const auto& item : epix::test::native_sample_types) {
        ASSERT_EQ(item.codes.size(), 8u);
        for (unsigned filtering = 0; filtering < 2; ++filtering) {
            for (unsigned aspect = 0; aspect < aspects.size(); ++aspect) {
                const auto result = epix::image::texture_format_sample_type(
                    item.format, aspects[aspect], filtering ? std::span<const wgpu::FeatureName>{feature}
                                                           : std::span<const wgpu::FeatureName>{});
                const char actual = !result ? 'N' : *result == wgpu::TextureSampleType::eFloat ? 'F'
                    : *result == wgpu::TextureSampleType::eUnfilterableFloat ? 'U'
                    : *result == wgpu::TextureSampleType::eDepth ? 'D'
                    : *result == wgpu::TextureSampleType::eUint ? 'I'
                    : *result == wgpu::TextureSampleType::eSint ? 'S' : '?';
                EXPECT_EQ(actual, item.codes[filtering * 4 + aspect])
                    << wgpu::to_string(item.format) << " aspect=" << aspect << " filtering=" << filtering;
            }
        }
    }
    EXPECT_EQ(std::size(epix::test::native_sample_types), std::size(epix::test::texture_format_cases));
}

TEST(ImageFormatSampleType, InvalidFormatsHaveNoSampleTypeAndUnrelatedFeaturesDoNotEnableFiltering) {
    for (const auto format : {wgpu::TextureFormat::eUndefined, wgpu::TextureFormat::eForce32,
                               static_cast<wgpu::TextureFormat>(0x12345678)})
        EXPECT_FALSE(epix::image::texture_format_sample_type(format));
    const std::array features{wgpu::FeatureName::eTextureBindingArray};
    EXPECT_EQ(epix::image::texture_format_sample_type(wgpu::TextureFormat::eRGBA32Float, std::nullopt, features),
              wgpu::TextureSampleType::eUnfilterableFloat);
}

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
