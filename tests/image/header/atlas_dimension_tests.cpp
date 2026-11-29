#include <gtest/gtest.h>
#include <epix/image.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
namespace image = epix::image;
constexpr auto rgba = wgpu::TextureFormat::eRGBA8UnormSrgb;

enum class Outcome { Conversion, Usage, Allocation, SourceAbsent };
struct Case {
    const char* name;
    std::uint32_t width, height, padding;
    bool main_world;
    Outcome outcome;
    std::optional<image::URect> recovery;
};

// Executed public bevy_image0.18.0 release reference: conversion/presence/
// allocation priority, u32 addition wrap, and recovery on the same allocator.
const std::array cases{
    Case{"I32MaxWidth", 2147483647u, 1u, 0u, true, Outcome::Allocation, image::URect{{0, 0}, {1, 1}}},
    Case{"I32MaxHeight", 1u, 2147483647u, 0u, true, Outcome::Allocation, image::URect{{0, 0}, {1, 1}}},
    Case{"WidthOverI32", 2147483648u, 1u, 0u, true, Outcome::Conversion, image::URect{{0, 0}, {1, 1}}},
    Case{"HeightOverI32", 1u, 2147483648u, 0u, true, Outcome::Conversion, image::URect{{0, 0}, {1, 1}}},
    Case{"BothOverI32", 2147483648u, 2147483648u, 0u, true, Outcome::Conversion, image::URect{{0, 0}, {1, 1}}},
    Case{"ZeroWidthHeightOver", 0u, 2147483648u, 0u, true, Outcome::Conversion, image::URect{{0, 0}, {1, 1}}},
    Case{"WidthOverZeroHeight", 2147483648u, 0u, 0u, true, Outcome::Conversion, image::URect{{0, 0}, {1, 1}}},
    Case{"U32MaxWidth", 4294967295u, 1u, 0u, true, Outcome::Conversion, image::URect{{0, 0}, {1, 1}}},
    Case{"U32MaxHeight", 1u, 4294967295u, 0u, true, Outcome::Conversion, image::URect{{0, 0}, {1, 1}}},
    Case{"PaddingCrossesWidth", 2147483647u, 1u, 1u, true, Outcome::Conversion, image::URect{{0, 0}, {1, 1}}},
    Case{"PaddingCrossesHeight", 1u, 2147483647u, 1u, true, Outcome::Conversion, image::URect{{0, 0}, {1, 1}}},
    Case{"WrapWidthToZero", 4294967295u, 1u, 1u, true, Outcome::Allocation, image::URect{{0, 0}, {1, 1}}},
    Case{"WrapHeightToZero", 1u, 4294967295u, 1u, true, Outcome::Allocation, image::URect{{0, 0}, {1, 1}}},
    Case{"WrapBothToZero", 4294967295u, 4294967295u, 1u, true, Outcome::Allocation, image::URect{{0, 0}, {1, 1}}},
    Case{"WrapBothToSmall", 4294967295u, 4294967295u, 2u, true, Outcome::SourceAbsent, image::URect{{0, 1}, {1, 2}}},
    Case{"LargePaddingWraps", 2u, 2u, 4294967295u, true, Outcome::SourceAbsent, std::nullopt},
    Case{"ZeroBoth", 0u, 0u, 0u, true, Outcome::Allocation, image::URect{{0, 0}, {1, 1}}},
    Case{"ZeroWidth", 0u, 1u, 0u, true, Outcome::Allocation, image::URect{{0, 0}, {1, 1}}},
    Case{"ZeroHeight", 1u, 0u, 0u, true, Outcome::Allocation, image::URect{{0, 0}, {1, 1}}},
    Case{"OrdinaryAbsent", 1u, 1u, 0u, true, Outcome::SourceAbsent, image::URect{{1, 0}, {2, 1}}},
    Case{"PaddedAbsent", 1u, 1u, 1u, true, Outcome::SourceAbsent, image::URect{{0, 2}, {1, 3}}},
    Case{"OrdinaryUsage", 2u, 2u, 0u, false, Outcome::Usage, image::URect{{0, 2}, {1, 3}}},
    Case{"ConversionBeforeUsage", 2147483648u, 1u, 0u, false, Outcome::Conversion, image::URect{{0, 0}, {1, 1}}},
};

image::Image uninitialized(std::uint32_t width, std::uint32_t height) {
    return image::Image(wgpu::Extent3D().setWidth(width).setHeight(height).setDepthOrArrayLayers(1),
                        wgpu::TextureDimension::e2D, rgba, epix::assets::MAIN_WORLD);
}
class AtlasDimensions : public testing::TestWithParam<Case> {};

TEST_P(AtlasDimensions, PreservesConversionOrderAndAllocatorState) {
    const auto& sample = GetParam();
    auto source = uninitialized(sample.width, sample.height);
    auto atlas = image::Image::create2d(4, 4, rgba);
    if (!sample.main_world) atlas.set_usage(epix::assets::RENDER_WORLD);
    auto layout = image::TextureAtlasLayout::new_empty(glm::uvec2{4, 4});
    image::DynamicTextureAtlasBuilder builder(glm::uvec2{4, 4}, sample.padding);
    if (sample.outcome == Outcome::Conversion) {
        EXPECT_THROW((void)builder.add_texture(layout, source, atlas), std::out_of_range);
    } else if (sample.outcome == Outcome::Usage) {
        EXPECT_THROW((void)builder.add_texture(layout, source, atlas), std::invalid_argument);
    } else {
        const auto result = builder.add_texture(layout, source, atlas);
        ASSERT_FALSE(result);
        using Error = image::DynamicTextureAtlasBuilderError;
        if (sample.outcome == Outcome::Allocation) {
            EXPECT_EQ(result.error(), Error{image::dynamic_texture_atlas_builder_error::FailedToAllocateSpace{}});
        } else {
            EXPECT_EQ(result.error(), Error{image::dynamic_texture_atlas_builder_error::UninitializedSourceTexture{}});
        }
    }
    EXPECT_TRUE(layout.textures.empty());
    EXPECT_EQ(*atlas.data_ref(), std::vector<std::byte>(64, std::byte{0}));

    atlas.set_usage(epix::assets::MAIN_WORLD);
    auto valid = uninitialized(1, 1);
    valid.set_data(std::vector{std::byte{17}, std::byte{34}, std::byte{51}, std::byte{255}});
    const auto recovered = builder.add_texture(layout, valid, atlas);
    std::vector<std::byte> expected(64, std::byte{0});
    if (sample.recovery) {
        ASSERT_TRUE(recovered);
        EXPECT_EQ(*recovered, 0u);
        EXPECT_EQ(layout.textures, std::vector{*sample.recovery});
        const auto offset = (sample.recovery->min.y * 4u + sample.recovery->min.x) * 4u;
        for (unsigned i = 0; i < 4; ++i) expected.at(offset + i) = valid.raw_view()[i];
    } else {
        ASSERT_FALSE(recovered);
        EXPECT_EQ(recovered.error(), (image::DynamicTextureAtlasBuilderError{
            image::dynamic_texture_atlas_builder_error::FailedToAllocateSpace{}}));
        EXPECT_TRUE(layout.textures.empty());
    }
    EXPECT_EQ(*atlas.data_ref(), expected);
}

INSTANTIATE_TEST_SUITE_P(Bevy018Release, AtlasDimensions, testing::ValuesIn(cases),
    [](const testing::TestParamInfo<Case>& info) { return std::string(info.param.name); });
}  // namespace
