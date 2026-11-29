#include <gtest/gtest.h>
#include <epix/image.hpp>
#include <epix/image/detail/atlas_allocator.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>

namespace {
namespace image = epix::image;
struct Case {
    const char* name;
    bool public_api;
    std::int64_t width, height;
    std::int32_t ax, ay, small, large;
    bool exercise;
    const char* invariant;
    std::optional<image::detail::AtlasRectangle> rectangle;
};
// Recorded public Bevy0.18.0 and locked guillotiere0.6.2 release controls.
// Invalid baseline configurations are never used for allocation.
const std::array cases{
    Case{"PublicZeroWidth", true, 0ll, 4ll, 1, 1, 32, 256, false, "size.width", std::nullopt},
    Case{"PublicZeroHeight", true, 4ll, 0ll, 1, 1, 32, 256, false, "size.height", std::nullopt},
    Case{"PublicBothZero", true, 0ll, 0ll, 1, 1, 32, 256, false, "size.width", std::nullopt},
    Case{"PublicWidthOverI32", true, 2147483648ll, 4ll, 1, 1, 32, 256, false, "size.width", std::nullopt},
    Case{"PublicHeightOverI32", true, 4ll, 2147483648ll, 1, 1, 32, 256, false, "size.height", std::nullopt},
    Case{"PublicU32MaxWidth", true, 4294967295ll, 4ll, 1, 1, 32, 256, false, "size.width", std::nullopt},
    Case{"PublicU32MaxHeight", true, 4ll, 4294967295ll, 1, 1, 32, 256, false, "size.height", std::nullopt},
    Case{"PublicPositive", true, 4ll, 4ll, 1, 1, 32, 256, false, "", std::nullopt},
    Case{"PublicI32MaxWidth", true, 2147483647ll, 1ll, 1, 1, 32, 256, false, "", std::nullopt},
    Case{"PublicI32MaxHeight", true, 1ll, 2147483647ll, 1, 1, 32, 256, false, "", std::nullopt},
    Case{"AlignmentWidthZero", false, 4ll, 4ll, 0, 1, 32, 256, false, "options.alignment.width", std::nullopt},
    Case{"AlignmentHeightZero", false, 4ll, 4ll, 1, 0, 32, 256, false, "options.alignment.height", std::nullopt},
    Case{"AlignmentWidthNegative", false, 4ll, 4ll, -1, 1, 32, 256, false, "options.alignment.width", std::nullopt},
    Case{"AlignmentHeightNegative", false, 4ll, 4ll, 1, -1, 32, 256, false, "options.alignment.height", std::nullopt},
    Case{"CoreWidthZero", false, 0ll, 4ll, 1, 1, 32, 256, false, "size.width", std::nullopt},
    Case{"CoreHeightZero", false, 4ll, 0ll, 1, 1, 32, 256, false, "size.height", std::nullopt},
    Case{"CoreWidthNegative", false, -1ll, 4ll, 1, 1, 32, 256, false, "size.width", std::nullopt},
    Case{"CoreHeightNegative", false, 4ll, -1ll, 1, 1, 32, 256, false, "size.height", std::nullopt},
    Case{"ThresholdsReversed", false, 4ll, 4ll, 1, 1, 32, 31, false, "options.large_size_threshold", std::nullopt},
    Case{"PriorityAlignmentWidth", false, 0ll, 0ll, 0, 0, 32, 31, false, "options.alignment.width", std::nullopt},
    Case{"PriorityAlignmentHeight", false, 0ll, 0ll, 1, 0, 32, 31, false, "options.alignment.height", std::nullopt},
    Case{"PrioritySizeWidth", false, 0ll, 0ll, 1, 1, 32, 31, false, "size.width", std::nullopt},
    Case{"PrioritySizeHeight", false, 4ll, 0ll, 1, 1, 32, 31, false, "size.height", std::nullopt},
    Case{"NegativeOrderedThresholds", false, 4ll, 4ll, 1, 1, -64, -32, true, "", image::detail::AtlasRectangle{{0, 0}, {1, 1}}},
    Case{"ZeroEqualThresholds", false, 4ll, 4ll, 1, 1, 0, 0, true, "", image::detail::AtlasRectangle{{0, 0}, {1, 1}}},
    Case{"EqualThresholds", false, 4ll, 4ll, 1, 1, 32, 32, true, "", image::detail::AtlasRectangle{{0, 0}, {1, 1}}},
    Case{"AlignedAllocation", false, 6ll, 6ll, 2, 3, 32, 256, true, "", image::detail::AtlasRectangle{{0, 0}, {2, 3}}},
    Case{"AlignmentExceedsAtlas", false, 4ll, 4ll, 8, 8, 32, 256, true, "", std::nullopt},
    Case{"OrdinaryAllocation", false, 4ll, 4ll, 1, 1, 32, 256, true, "", image::detail::AtlasRectangle{{0, 0}, {1, 1}}},
};

std::optional<image::detail::AtlasRectangle> construct(const Case& sample) {
    if (sample.public_api) {
        image::DynamicTextureAtlasBuilder builder(glm::uvec2{static_cast<std::uint32_t>(sample.width),
                                                            static_cast<std::uint32_t>(sample.height)}, 0);
        return std::nullopt;
    }
    image::detail::AtlasAllocatorOptions options;
    options.alignment = {sample.ax, sample.ay};
    options.small_size_threshold = sample.small;
    options.large_size_threshold = sample.large;
    const image::detail::AtlasSize size{static_cast<std::int32_t>(sample.width), static_cast<std::int32_t>(sample.height)};
    image::detail::AtlasAllocator allocator(size, options);
    EXPECT_EQ(allocator.size(), size);
    if (!sample.exercise) return std::nullopt;
    if (const auto allocation = allocator.allocate({1, 1})) return allocation->rectangle;
    return std::nullopt;
}
class AtlasAllocatorInitialization : public testing::TestWithParam<Case> {};
TEST_P(AtlasAllocatorInitialization, PreservesNativeReleaseValidationAndPriority) {
    const auto& sample = GetParam();
    if (*sample.invariant) {
        try {
            (void)construct(sample);
            ADD_FAILURE() << "invalid constructor input must be rejected in every build configuration";
        } catch (const std::invalid_argument& error) {
            EXPECT_NE(std::string(error.what()).find(sample.invariant), std::string::npos) << error.what();
        }
    } else {
        EXPECT_EQ(construct(sample), sample.rectangle);
    }
}
INSTANTIATE_TEST_SUITE_P(Bevy018, AtlasAllocatorInitialization, testing::ValuesIn(cases),
    [](const testing::TestParamInfo<Case>& info) { return std::string(info.param.name); });
}  // namespace
