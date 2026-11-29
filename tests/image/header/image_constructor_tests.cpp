#include <gtest/gtest.h>

#include <epix/image.hpp>

#include <algorithm>
#include <array>
#include <stdexcept>
#include <vector>

namespace {
using epix::image::Image;
constexpr auto default_asset_usage = static_cast<epix::assets::RenderAssetUsages>(
    epix::assets::MAIN_WORLD | epix::assets::RENDER_WORLD);

TEST(ImageConstructors, DefaultUninitKeepsDefaultMetadataWithoutAnOpaqueWhitePayload) {
    auto image = Image::default_uninit();
    EXPECT_EQ(image.width(), 1u);
    EXPECT_EQ(image.height(), 1u);
    EXPECT_EQ(image.depth_or_layers(), 1u);
    EXPECT_EQ(image.texture_descriptor.dimension, wgpu::TextureDimension::e2D);
    EXPECT_EQ(image.texture_format(), wgpu::TextureFormat::eRGBA8UnormSrgb);
    EXPECT_EQ(image.usage(), default_asset_usage);
    EXPECT_FALSE(image.has_data());
    EXPECT_EQ(image.data_ref(), nullptr);
    EXPECT_TRUE(image.sampler().is_default());
    EXPECT_FALSE(image.texture_view_descriptor.has_value());
    EXPECT_FALSE(image.copy_on_resize());
    EXPECT_EQ(image.data_order, epix::image::TextureDataOrder::LayerMajor);
    EXPECT_TRUE(Image{}.has_data());
    image.resize({2,3,1});
    EXPECT_EQ(image.width(), 2u);
    EXPECT_FALSE(image.has_data());
    EXPECT_FALSE(Image::default_uninit().take_data().has_data());
}

TEST(ImageConstructors, FillCyclesAWholeMultiTexelPatternAndTruncatesItsFinalCycle) {
    const std::array pattern{std::byte{1},std::byte{2},std::byte{3},std::byte{4},
                             std::byte{5},std::byte{6},std::byte{7},std::byte{8}};
    const auto image = Image::new_fill({3,1,1},wgpu::TextureDimension::e2D,pattern,
        wgpu::TextureFormat::eRGBA8Unorm,epix::assets::RENDER_WORLD);
    const std::vector expected{std::byte{1},std::byte{2},std::byte{3},std::byte{4},
                               std::byte{5},std::byte{6},std::byte{7},std::byte{8},
                               std::byte{1},std::byte{2},std::byte{3},std::byte{4}};
    ASSERT_NE(image.data_ref(), nullptr);
    EXPECT_EQ(*image.data_ref(), expected);
    EXPECT_EQ(image.usage(), epix::assets::RENDER_WORLD);
    EXPECT_FALSE(image.copy_on_resize());
}

TEST(ImageConstructors, FillUsesAllExtentDimensionsAndPreservesTheRequestedDimension) {
    const std::array pixel{std::byte{23}};
    for (const auto dimension : {wgpu::TextureDimension::e1D,wgpu::TextureDimension::e2D,wgpu::TextureDimension::e3D}) {
        const auto image = Image::new_fill({2,3,4},dimension,pixel,
            wgpu::TextureFormat::eR8Unorm,epix::assets::MAIN_WORLD);
        ASSERT_NE(image.data_ref(), nullptr);
        EXPECT_EQ(image.data_ref()->size(), 24u);
        EXPECT_TRUE(std::ranges::all_of(*image.data_ref(),[](std::byte b){return b==std::byte{23};}));
        EXPECT_EQ(image.texture_descriptor.dimension, dimension);
        EXPECT_EQ(image.usage(), epix::assets::MAIN_WORLD);
    }
}

TEST(ImageConstructors, EmptyFillIsPresentEmptyWhileUnknownPixelSizeStaysAbsent) {
    const auto empty = Image::new_fill({2,3,1},wgpu::TextureDimension::e2D,{},
        wgpu::TextureFormat::eRGBA8Unorm,default_asset_usage);
    ASSERT_NE(empty.data_ref(), nullptr);
    EXPECT_TRUE(empty.data_ref()->empty());
    const std::array pixel{std::byte{1}};
    const auto compressed = Image::new_fill({4,4,1},wgpu::TextureDimension::e2D,pixel,
        wgpu::TextureFormat::eBC1RGBAUnorm,default_asset_usage);
    EXPECT_FALSE(compressed.has_data());
    EXPECT_EQ(compressed.data_ref(), nullptr);
    const auto zero_extent = Image::new_fill({0,3,1},wgpu::TextureDimension::e2D,{},
        wgpu::TextureFormat::eRGBA8Unorm,default_asset_usage);
    EXPECT_TRUE(zero_extent.has_data());
    EXPECT_TRUE(zero_extent.raw_view().empty());
}

TEST(ImageConstructors, FillPatternPreconditionsFollowTheLibraryBuildMode) {
    const std::array partial{std::byte{1},std::byte{2},std::byte{3}};
    const std::array oversized{std::byte{1},std::byte{2},std::byte{3},std::byte{4},
                               std::byte{5},std::byte{6},std::byte{7},std::byte{8}};
#ifndef NDEBUG
    EXPECT_THROW((void)Image::new_fill({2,1,1},wgpu::TextureDimension::e2D,partial,
        wgpu::TextureFormat::eRGBA8Unorm,default_asset_usage),std::invalid_argument);
    EXPECT_THROW((void)Image::new_fill({1,1,1},wgpu::TextureDimension::e2D,oversized,
        wgpu::TextureFormat::eRGBA8Unorm,default_asset_usage),std::invalid_argument);
#else
    const auto cycled = Image::new_fill({2,1,1},wgpu::TextureDimension::e2D,partial,
        wgpu::TextureFormat::eRGBA8Unorm,default_asset_usage);
    EXPECT_EQ(*cycled.data_ref(), (std::vector{std::byte{1},std::byte{2},std::byte{3},std::byte{1},
                                              std::byte{2},std::byte{3},std::byte{1},std::byte{2}}));
    const auto truncated = Image::new_fill({1,1,1},wgpu::TextureDimension::e2D,oversized,
        wgpu::TextureFormat::eRGBA8Unorm,default_asset_usage);
    EXPECT_EQ(*truncated.data_ref(), (std::vector{std::byte{1},std::byte{2},std::byte{3},std::byte{4}}));
#endif
}

TEST(ImageConstructors, TargetTextureHasExactUsageAndZeroPayload) {
    const auto image = Image::new_target_texture(2,3,wgpu::TextureFormat::eRGBA16Float);
    EXPECT_EQ(image.texture_descriptor.dimension, wgpu::TextureDimension::e2D);
    EXPECT_EQ(image.texture_descriptor.size.width, 2u);
    EXPECT_EQ(image.texture_descriptor.size.height, 3u);
    EXPECT_EQ(image.texture_descriptor.size.depthOrArrayLayers, 1u);
    EXPECT_EQ(image.texture_descriptor.mipLevelCount, 1u);
    EXPECT_EQ(image.texture_descriptor.sampleCount, 1u);
    EXPECT_EQ(image.texture_descriptor.usage, static_cast<wgpu::TextureUsage>(
        wgpu::TextureUsage::eTextureBinding|wgpu::TextureUsage::eCopySrc|wgpu::TextureUsage::eCopyDst|
        wgpu::TextureUsage::eRenderAttachment));
    EXPECT_EQ(image.usage(), default_asset_usage);
    EXPECT_TRUE(image.sampler().is_default());
    EXPECT_EQ(image.data_order, epix::image::TextureDataOrder::LayerMajor);
    EXPECT_TRUE(image.copy_on_resize());
    EXPECT_FALSE(image.texture_view_descriptor.has_value());
    EXPECT_TRUE(image.texture_descriptor.viewFormats.empty());
    ASSERT_NE(image.data_ref(), nullptr);
    EXPECT_EQ(image.data_ref()->size(), 48u);
    EXPECT_TRUE(std::ranges::all_of(*image.data_ref(),[](std::byte b){return b==std::byte{0};}));
}

TEST(ImageConstructors, TargetViewOverrideUsesTheBaseFormatsSrgbAlternates) {
    const auto linear = Image::new_target_texture(1,1,wgpu::TextureFormat::eRGBA8Unorm,
        wgpu::TextureFormat::eRGBA8UnormSrgb);
    ASSERT_TRUE(linear.texture_view_descriptor.has_value());
    EXPECT_EQ(linear.texture_view_descriptor->format, wgpu::TextureFormat::eRGBA8UnormSrgb);
    ASSERT_EQ(linear.texture_descriptor.viewFormats.size(), 1u);
    EXPECT_EQ(linear.texture_descriptor.viewFormats[0], wgpu::TextureFormat::eRGBA8UnormSrgb);
    // Bevy bases the alternate list on the base format, not the override value.
    const auto srgb = Image::new_target_texture(1,1,wgpu::TextureFormat::eRGBA8UnormSrgb,
        wgpu::TextureFormat::eRGBA8Unorm);
    EXPECT_TRUE(srgb.texture_descriptor.viewFormats.empty());
    ASSERT_TRUE(srgb.texture_view_descriptor.has_value());
    EXPECT_EQ(srgb.texture_view_descriptor->format, wgpu::TextureFormat::eRGBA8Unorm);
    const auto floating = Image::new_target_texture(1,1,wgpu::TextureFormat::eRGBA16Float,
        wgpu::TextureFormat::eRGBA16Float);
    EXPECT_TRUE(floating.texture_descriptor.viewFormats.empty());
    EXPECT_EQ(floating.texture_view_descriptor->format, wgpu::TextureFormat::eRGBA16Float);
}

TEST(ImageConstructors, TargetTextureRejectsUnknownPixelSizeAndPreservesPresentZeroExtent) {
    EXPECT_THROW((void)Image::new_target_texture(4,4,wgpu::TextureFormat::eBC1RGBAUnorm),std::invalid_argument);
    const auto empty = Image::new_target_texture(0,3,wgpu::TextureFormat::eRGBA8Unorm);
    EXPECT_TRUE(empty.has_data());
    EXPECT_TRUE(empty.raw_view().empty());
    EXPECT_TRUE(empty.copy_on_resize());
}
}  // namespace
