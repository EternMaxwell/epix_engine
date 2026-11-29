#include <gtest/gtest.h>

#include <epix/image.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace {
namespace image = epix::image;
constexpr auto rgba = wgpu::TextureFormat::eRGBA8UnormSrgb;

image::Image payload(unsigned width, unsigned height, wgpu::TextureFormat format,
                     std::optional<std::size_t> length, bool sequence = false, unsigned fill = 0xee) {
    auto result = image::Image(wgpu::Extent3D().setWidth(width).setHeight(height).setDepthOrArrayLayers(1),
                              wgpu::TextureDimension::e2D, format, epix::assets::MAIN_WORLD);
    if (length) {
        std::vector<std::byte> bytes(*length, std::byte(fill));
        if (sequence) {
            for (std::size_t i = 0; i < bytes.size(); ++i) bytes[i] = std::byte(i + 1);
        }
        result.set_data(std::move(bytes));
    }
    return result;
}

enum class Failure { None, AtlasAbsent, SourceAbsent, Format, SourceRange, DestinationRange };
struct DynamicCase {
    const char* name;
    std::optional<std::size_t> source;
    std::optional<std::size_t> atlas;
    Failure failure;
    unsigned copied_rows;
    wgpu::TextureFormat format = rgba;
};

// Recorded from public bevy_image0.18.0, including all payload bytes, failure
// priority, layout length and subsequent placement on the same allocator.
constexpr std::array dynamic_cases{
    DynamicCase{"Exact", 16, 64, Failure::None, 2},
    DynamicCase{"SourceAbsent", std::nullopt, 64, Failure::SourceAbsent, 0},
    DynamicCase{"AtlasAbsent", 16, std::nullopt, Failure::AtlasAbsent, 0},
    DynamicCase{"BothAbsent", std::nullopt, std::nullopt, Failure::AtlasAbsent, 0},
    DynamicCase{"SourceEmpty", 0, 64, Failure::SourceRange, 0},
    DynamicCase{"SourceFirstRowShort", 7, 64, Failure::SourceRange, 0},
    DynamicCase{"SourceSecondRowShort", 12, 64, Failure::SourceRange, 1},
    DynamicCase{"AtlasEmpty", 16, 0, Failure::DestinationRange, 0},
    DynamicCase{"AtlasSecondRowShort", 16, 20, Failure::DestinationRange, 1},
    DynamicCase{"BothSecondRowsShort", 12, 20, Failure::DestinationRange, 1},
    DynamicCase{"FormatBeforeAbsence", std::nullopt, std::nullopt, Failure::Format, 0,
                wgpu::TextureFormat::eBC1RGBAUnormSrgb},
};

class DynamicAtlasRows : public testing::TestWithParam<DynamicCase> {};

TEST_P(DynamicAtlasRows, PreservesNativePrefixLayoutAndAllocatorState) {
    const auto& sample = GetParam();
    auto source = payload(2, 2, rgba, sample.source, true);
    auto atlas = payload(4, 4, sample.format, sample.atlas);
    auto layout = image::TextureAtlasLayout::new_empty(glm::uvec2{4, 4});
    image::DynamicTextureAtlasBuilder builder(glm::uvec2{4, 4}, 0);
    const bool range_failure = sample.failure == Failure::SourceRange || sample.failure == Failure::DestinationRange;
    if (range_failure) {
        try {
            (void)builder.add_texture(layout, source, atlas);
            ADD_FAILURE() << "short present row must fail before its copy";
        } catch (const std::out_of_range& error) {
            const auto role = sample.failure == Failure::SourceRange ? "source" : "destination";
            EXPECT_NE(std::string(error.what()).find(role), std::string::npos) << error.what();
        }
    } else {
        const auto result = builder.add_texture(layout, source, atlas);
        if (sample.failure == Failure::None) {
            ASSERT_TRUE(result);
            EXPECT_EQ(*result, 0u);
        } else {
            ASSERT_FALSE(result);
            using Error = image::DynamicTextureAtlasBuilderError;
            if (sample.failure == Failure::AtlasAbsent) {
                EXPECT_EQ(result.error(), Error{image::dynamic_texture_atlas_builder_error::UninitializedAtlas{}});
            } else if (sample.failure == Failure::SourceAbsent) {
                EXPECT_EQ(result.error(), Error{image::dynamic_texture_atlas_builder_error::UninitializedSourceTexture{}});
            } else {
                EXPECT_EQ(result.error(), Error{image::TextureAccessError{
                    image::TextureAccessError::UnsupportedTextureFormat{sample.format}}});
            }
        }
    }
    EXPECT_EQ(layout.textures.size(), sample.failure == Failure::None ? 1u : 0u);
    ASSERT_EQ(atlas.has_data(), sample.atlas.has_value());
    if (sample.atlas) {
        std::vector<std::byte> expected(*sample.atlas, std::byte{0xee});
        for (unsigned row = 0; row < sample.copied_rows; ++row) {
            for (unsigned i = 0; i < 8; ++i) expected.at(row * 16 + i) = std::byte(row * 8 + i + 1);
        }
        EXPECT_EQ(*atlas.data_ref(), expected);
    }

    // Copy failures and typed errors consume their allocated slot, and only a
    // successful copy adds a layout entry. Bevy's next rectangle is0,2..2,4.
    atlas = payload(4, 4, rgba, 64, false, 0);
    auto valid = payload(2, 2, rgba, 16, false, 0x77);
    const auto recovered = builder.add_texture(layout, valid, atlas);
    ASSERT_TRUE(recovered);
    EXPECT_EQ(*recovered, sample.failure == Failure::None ? 1u : 0u);
    EXPECT_EQ(layout.textures[*recovered], (image::URect{{0, 2}, {2, 4}}));
}

INSTANTIATE_TEST_SUITE_P(Bevy018, DynamicAtlasRows, testing::ValuesIn(dynamic_cases),
    [](const testing::TestParamInfo<DynamicCase>& info) { return std::string(info.param.name); });

TEST(DynamicAtlasRows, CopyFailureCanExhaustTheAllocatorWithoutAddingLayoutEntries) {
    auto source = payload(2, 2, rgba, 0);
    auto atlas = payload(2, 2, rgba, 16, false, 0);
    auto layout = image::TextureAtlasLayout::new_empty(glm::uvec2{2, 2});
    image::DynamicTextureAtlasBuilder builder(glm::uvec2{2, 2}, 0);
    EXPECT_THROW(builder.add_texture(layout, source, atlas), std::out_of_range);
    EXPECT_TRUE(layout.textures.empty());
    EXPECT_EQ(*atlas.data_ref(), std::vector<std::byte>(16, std::byte{0}));
    auto valid = payload(2, 2, rgba, 16);
    const auto recovered = builder.add_texture(layout, valid, atlas);
    ASSERT_FALSE(recovered);
    EXPECT_EQ(recovered.error(), (image::DynamicTextureAtlasBuilderError{
        image::dynamic_texture_atlas_builder_error::FailedToAllocateSpace{}}));
    EXPECT_TRUE(layout.textures.empty());
}

struct StaticCase {
    const char* name;
    std::optional<std::size_t> length;
    wgpu::TextureFormat format;
    bool convert;
    bool range_failure;
    bool typed_error;
};
constexpr std::array static_cases{
    StaticCase{"Exact", 16, rgba, false, false, false},
    StaticCase{"Absent", std::nullopt, rgba, false, false, true},
    StaticCase{"Empty", 0, rgba, false, true, false},
    StaticCase{"SecondRowShort", 12, rgba, false, true, false},
    StaticCase{"WrongFormatBeforeEmpty", 0, wgpu::TextureFormat::eR8Unorm, false, false, true},
    StaticCase{"FailedConversionSkipsCopy", 0, wgpu::TextureFormat::eR8Unorm, true, false, false},
};
class StaticAtlasRows : public testing::TestWithParam<StaticCase> {};

TEST_P(StaticAtlasRows, PreservesNativeCopyAndConversionFailurePriority) {
    const auto& sample = GetParam();
    auto source = payload(2, 2, sample.format, sample.length, true);
    image::TextureAtlasBuilder builder;
    builder.initial_size(glm::uvec2{4, 4}).max_size(glm::uvec2{4, 4})
        .auto_format_conversion(sample.convert).add_texture(std::nullopt, source);
    if (sample.range_failure) {
        EXPECT_THROW(builder.build(), std::out_of_range);
        return;
    }
    auto built = builder.build();
    if (sample.typed_error) {
        ASSERT_FALSE(built);
        if (!sample.length) {
            EXPECT_EQ(built.error(), (image::TextureAtlasBuilderError{
                image::texture_atlas_builder_error::UninitializedSourceTexture{}}));
        } else {
            EXPECT_EQ(built.error(), (image::TextureAtlasBuilderError{image::texture_atlas_builder_error::WrongFormat{}}));
        }
        return;
    }
    ASSERT_TRUE(built);
    EXPECT_EQ(std::get<0>(*built).textures, (std::vector{image::URect{{0, 0}, {2, 2}}}));
    std::vector<std::byte> expected(64, std::byte{0});
    if (sample.format == rgba) {
        for (unsigned row = 0; row < 2; ++row) {
            for (unsigned i = 0; i < 8; ++i) expected[row * 16 + i] = std::byte(row * 8 + i + 1);
        }
    }
    EXPECT_EQ(*std::get<2>(*built).data_ref(), expected);
}
INSTANTIATE_TEST_SUITE_P(Bevy018, StaticAtlasRows, testing::ValuesIn(static_cases),
    [](const testing::TestParamInfo<StaticCase>& info) { return std::string(info.param.name); });
}  // namespace
