#include <gtest/gtest.h>
#include <epix/image/image.hpp>
#include <limits>

namespace {

TEST(ImageVolume, MatchesBevyExtentProduct) {
    EXPECT_EQ(epix::image::volume(wgpu::Extent3D{2, 3, 4}), 24u);
    EXPECT_EQ(epix::image::volume(wgpu::Extent3D{0, 3, 4}), 0u);
}

TEST(ImageVolume, MultipliesAtNativeExtentWidthBeforeTheSizeConversion) {
    constexpr auto maximum = std::numeric_limits<std::uint32_t>::max();
    const auto expected = static_cast<std::uint32_t>(maximum * 2u);
    EXPECT_EQ(epix::image::volume(wgpu::Extent3D{maximum, 2, 1}),
              static_cast<std::size_t>(expected));
}

}  // namespace
