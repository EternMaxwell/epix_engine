// Reference: pinned Bevy 0.18 / image 0.25.10, image_conversion_contracts.rs.
// The expected containers and conversion bytes were independently checked in Rust.
#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <epix/image.hpp>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

namespace {
using epix::image::Image;
using Format = wgpu::TextureFormat;

struct SourceFormat {
    Format format;
    std::size_t channels;
    const char* name;
    std::vector<std::uint8_t> one_extra;
    std::vector<std::uint8_t> whole_extra;
    std::uint8_t luma;
    std::uint8_t alpha;
};

const std::array formats{
    SourceFormat{Format::eR8Unorm, 1, "R8", {9, 26}, {9, 26}, 9, 255},
    SourceFormat{Format::eRG8Unorm, 2, "Rg8", {9, 26, 43}, {9, 26, 43, 60}, 9, 26},
    SourceFormat{
        Format::eRGBA8UnormSrgb, 4, "Rgba8Srgb", {9, 26, 43, 60, 77}, {9, 26, 43, 60, 77, 94, 111, 128}, 24, 60},
    SourceFormat{Format::eBGRA8Unorm, 4, "Bgra8", {43, 26, 9, 60, 77}, {43, 26, 9, 60, 111, 94, 77, 128}, 28, 60},
    SourceFormat{
        Format::eBGRA8UnormSrgb, 4, "Bgra8Srgb", {43, 26, 9, 60, 77}, {43, 26, 9, 60, 111, 94, 77, 128}, 28, 60},
};

Image image_with_bytes(Format format, std::size_t length) {
    auto image                      = Image::create2d(1, 1, Format::eRGBA8UnormSrgb);
    image.texture_descriptor.format = format;
    std::vector<std::byte> bytes(length);
    for (std::size_t index = 0; index < length; ++index) bytes[index] = static_cast<std::byte>(17 * index + 9);
    image.set_data(std::move(bytes));
    image.set_usage(epix::assets::RENDER_WORLD);
    return image;
}

std::vector<std::uint8_t> dynamic_bytes(const epix::image::DynamicImage& dynamic) {
    using namespace epix::image;
    const auto& value = static_cast<const DynamicImage::Base&>(dynamic);
    if (const auto* bytes = std::get_if<Luma8Image>(&value)) return bytes->data;
    if (const auto* bytes = std::get_if<LumaA8Image>(&value)) return bytes->data;
    if (const auto* bytes = std::get_if<Rgba8Image>(&value)) return bytes->data;
    ADD_FAILURE() << "Expected one of the native try_into_dynamic byte variants";
    return {};
}

class DynamicImageLengths : public ::testing::TestWithParam<SourceFormat> {};

TEST_P(DynamicImageLengths, ExactPayloadRemainsAControl) {
    const auto item    = GetParam();
    auto image         = image_with_bytes(item.format, item.channels);
    const auto dynamic = image.try_into_dynamic();
    ASSERT_TRUE(dynamic);
    EXPECT_EQ(dynamic->width(), 1u);
    EXPECT_EQ(dynamic->height(), 1u);
    EXPECT_EQ(dynamic_bytes(*dynamic).size(), item.channels);
}

TEST_P(DynamicImageLengths, RetainsOneExtraByteAndEveryCompleteTrailingPixel) {
    const auto item = GetParam();
    for (const bool whole : {false, true}) {
        auto image = image_with_bytes(item.format, item.channels + (whole ? item.channels : 1));
        const std::vector original(image.raw_view().begin(), image.raw_view().end());
        const auto dynamic = image.try_into_dynamic();
        ASSERT_TRUE(dynamic) << "Native from_raw accepts a sufficient buffer with trailing bytes";
        EXPECT_EQ(dynamic->width(), 1u);
        EXPECT_EQ(dynamic->height(), 1u);
        EXPECT_EQ(dynamic_bytes(*dynamic), whole ? item.whole_extra : item.one_extra);
        EXPECT_EQ(std::vector(image.raw_view().begin(), image.raw_view().end()), original);
    }
}

TEST_P(DynamicImageLengths, RetainsNonemptyDataForAZeroAreaImage) {
    const auto item                     = GetParam();
    auto image                          = image_with_bytes(item.format, 1);
    image.texture_descriptor.size.width = 0;
    const auto dynamic                  = image.try_into_dynamic();
    ASSERT_TRUE(dynamic);
    EXPECT_EQ(dynamic->width(), 0u);
    EXPECT_EQ(dynamic->height(), 1u);
    EXPECT_EQ(dynamic_bytes(*dynamic), (std::vector<std::uint8_t>{9}));
}

TEST_P(DynamicImageLengths, ShortAndAbsentPayloadsKeepDistinctErrorCategories) {
    using namespace epix::image::into_dynamic_image_error;
    const auto item         = GetParam();
    auto image              = image_with_bytes(item.format, item.channels - 1);
    const auto short_result = image.try_into_dynamic();
    ASSERT_FALSE(short_result);
    EXPECT_TRUE(std::holds_alternative<UnknownConversionError>(short_result.error()));
    image.set_data(std::nullopt);
    const auto absent = image.try_into_dynamic();
    ASSERT_FALSE(absent);
    EXPECT_TRUE(std::holds_alternative<UninitializedImage>(absent.error()));
}

TEST_P(DynamicImageLengths, ConvertAcceptsTrailingBytesAndPreservesAssetUsage) {
    const auto item = GetParam();
    for (const bool whole : {false, true}) {
        const auto image = image_with_bytes(item.format, item.channels + (whole ? item.channels : 1));
        for (const auto target : {Format::eR8Unorm, Format::eRG8Unorm, Format::eRGBA8UnormSrgb}) {
            const auto converted = image.convert(target);
            ASSERT_TRUE(converted);
            EXPECT_EQ(converted->width(), 1u);
            EXPECT_EQ(converted->height(), 1u);
            EXPECT_EQ(converted->usage(), epix::assets::RENDER_WORLD);
            std::vector<std::uint8_t> expected;
            if (target == Format::eRGBA8UnormSrgb) {
                expected = item.channels <= 2 ? std::vector<std::uint8_t>{9, 9, 9, item.alpha}
                                              : (whole ? item.whole_extra : item.one_extra);
                EXPECT_EQ(converted->texture_format(), Format::eRGBA8UnormSrgb);
            } else {
                expected = {item.luma, item.luma, item.luma,
                            target == Format::eR8Unorm ? std::uint8_t{255} : item.alpha};
                EXPECT_EQ(converted->texture_format(), Format::eRGBA8Unorm);
            }
            const auto bytes = converted->raw_view();
            std::vector<std::uint8_t> actual;
            for (const auto byte : bytes) actual.push_back(static_cast<std::uint8_t>(byte));
            EXPECT_EQ(actual, expected);
        }
    }
}

TEST(DynamicImageLengthErrors, UnsupportedLinearRgbaKeepsItsErrorCategory) {
    auto image        = image_with_bytes(Format::eRGBA8Unorm, 8);
    const auto result = image.try_into_dynamic();
    ASSERT_FALSE(result);
    EXPECT_TRUE(std::holds_alternative<epix::image::into_dynamic_image_error::UnsupportedFormat>(result.error()));
}

TEST(DynamicImageLengthErrors, OverflowingByteProductsCannotAcceptAnEmptyBuffer) {
    for (const auto format : {Format::eRGBA8UnormSrgb, Format::eBGRA8Unorm, Format::eBGRA8UnormSrgb}) {
        auto image                           = image_with_bytes(format, 0);
        image.texture_descriptor.size.width  = std::uint32_t{1} << 31;
        image.texture_descriptor.size.height = std::uint32_t{1} << 31;
        // The native checked length rejects this without allocating a large image.
        EXPECT_FALSE(image.try_into_dynamic());
    }
}

TEST(DynamicImageLuma, UsesTheNativeDefaultPrimariesAndRounding) {
    struct Sample {
        std::array<std::uint8_t, 3> rgb;
        std::uint8_t luma;
    };
    const std::array samples{
        Sample{{9, 26, 43}, 24},     Sample{{0, 1, 1}, 1},        Sample{{0, 0, 7}, 1},
        Sample{{0, 3, 0}, 2},        Sample{{0, 0, 0}, 0},        Sample{{255, 255, 255}, 255},
        Sample{{255, 0, 0}, 54},     Sample{{0, 255, 0}, 182},    Sample{{0, 0, 255}, 18},
        Sample{{64, 128, 192}, 119}, Sample{{17, 239, 121}, 183}, Sample{{255, 255, 254}, 255},
    };
    for (const auto& sample : samples) {
        const auto& [r, g, b] = sample.rgb;
        const epix::image::DynamicImage rgb{epix::image::Rgb8Image{1, 1, {r, g, b}}};
        const epix::image::DynamicImage rgba{epix::image::Rgba8Image{1, 1, {r, g, b, 73}}};
        EXPECT_EQ(rgb.into_luma8().data, (std::vector<std::uint8_t>{sample.luma}));
        EXPECT_EQ(rgba.into_luma8().data, (std::vector<std::uint8_t>{sample.luma}));
        EXPECT_EQ(rgb.into_luma_alpha8().data, (std::vector<std::uint8_t>{sample.luma, 255}));
        EXPECT_EQ(rgba.into_luma_alpha8().data, (std::vector<std::uint8_t>{sample.luma, 73}));
    }
}

TEST(DynamicImageLuma, MatchesTheNativeDigestForEveryRgbByteTriplet) {
    // Pinned Bevy0.18/image0.25.10 oracle: red-major RGB cube, varying alpha.
    // Full native output SHA256: D0B72D698EFF6E262BDF4AE8A274EE95A4087BB2EC387243C0C9A2F77867E11D.
    constexpr std::size_t count = 256 * 256 * 256;
    epix::image::Rgba8Image source{256, 65536, std::vector<std::uint8_t>(count * 4)};
    for (std::size_t index = 0; index < count; ++index) {
        source.data[index * 4]     = static_cast<std::uint8_t>(index >> 16);
        source.data[index * 4 + 1] = static_cast<std::uint8_t>(index >> 8);
        source.data[index * 4 + 2] = static_cast<std::uint8_t>(index);
        source.data[index * 4 + 3] = static_cast<std::uint8_t>((index >> 16) ^ (index >> 8) ^ index);
    }
    const epix::image::DynamicImage dynamic{std::move(source)};
    const auto luma       = dynamic.into_luma8();
    const auto luma_alpha = dynamic.into_luma_alpha8();
    ASSERT_EQ(luma.data.size(), count);
    ASSERT_EQ(luma_alpha.data.size(), count * 2);
    std::uint64_t digest = 14695981039346656037ull;
    for (std::size_t index = 0; index < count; ++index) {
        digest           = (digest ^ luma.data[index]) * 1099511628211ull;
        const auto alpha = static_cast<std::uint8_t>((index >> 16) ^ (index >> 8) ^ index);
        if (luma_alpha.data[index * 2] != luma.data[index] || luma_alpha.data[index * 2 + 1] != alpha) {
            FAIL() << "Luma/alpha mismatch at RGB index " << index;
        }
    }
    EXPECT_EQ(digest, 0x51E43C44177D0E9Full);
}

INSTANTIATE_TEST_SUITE_P(Formats,
                         DynamicImageLengths,
                         ::testing::ValuesIn(formats),
                         [](const ::testing::TestParamInfo<SourceFormat>& info) { return info.param.name; });
}  // namespace
