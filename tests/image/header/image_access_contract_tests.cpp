#include <gtest/gtest.h>

#include <array>
#include <cstdlib>
#include <epix/image.hpp>
#include <stdexcept>
#include <utility>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif

namespace {
using epix::image::Image;

Image image_with_bytes(std::size_t size = 16) {
    auto image = Image::create2d(2, 2, wgpu::TextureFormat::eRGBA8Unorm);
    std::vector<std::byte> data(size);
    for (std::size_t i = 0; i < size; ++i) data[i] = static_cast<std::byte>(i);
    image.set_data(std::move(data));
    return image;
}

class ImageAccessContract : public ::testing::Test {
   protected:
    void SetUp() override {
#ifdef _WIN32
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
#ifdef _MSC_VER
        _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif
#endif
    }
};

TEST_F(ImageAccessContract, PixelMethodsPermitNativeFailurePropagation) {
    EXPECT_FALSE(noexcept(std::declval<const Image&>().pixel_data_offset(glm::uvec3{})));
    EXPECT_FALSE(noexcept(std::declval<const Image&>().pixel_bytes(glm::uvec3{})));
    EXPECT_FALSE(noexcept(std::declval<Image&>().pixel_bytes_mut(glm::uvec3{})));
}

TEST_F(ImageAccessContract, ExactPayloadAndCoordinateBoundsRetainTheirContracts) {
    auto image = image_with_bytes();
    auto bytes = image.pixel_bytes({1, 1, 0});
    ASSERT_TRUE(bytes);
    ASSERT_EQ(bytes->size(), 4u);
    EXPECT_EQ((*bytes)[0], std::byte{12});
    EXPECT_FALSE(image.pixel_bytes({2, 0, 0}));
    EXPECT_FALSE(image.pixel_bytes_mut({0, 2, 0}));
    image.set_data(std::nullopt);
    EXPECT_FALSE(image.pixel_bytes({0, 0, 0}));
    EXPECT_FALSE(image.pixel_bytes_mut({0, 0, 0}));
}

TEST_F(ImageAccessContract, PresentEmptyAndShortPayloadsThrowInsteadOfReportingMissingPixels) {
    for (const auto size : {0u, 3u}) {
        auto image = image_with_bytes(size);
        EXPECT_THROW(static_cast<void>(image.pixel_bytes({0, 0, 0})), std::out_of_range);
        EXPECT_THROW(static_cast<void>(image.pixel_bytes_mut({0, 0, 0})), std::out_of_range);
        EXPECT_FALSE(image.pixel_bytes({2, 0, 0}));
    }
}

TEST_F(ImageAccessContract, ShortPayloadFailuresReachTheColorAccessors) {
    auto image = image_with_bytes(3);
    EXPECT_THROW(static_cast<void>(image.get_color_at(0, 0)), std::out_of_range);
    EXPECT_THROW(static_cast<void>(image.set_color_at(0, 0, epix::color::Color::srgba(1, 0, 0, 1))), std::out_of_range);
}

TEST_F(ImageAccessContract, NoCopySizeErrorsUnwindAndReleaseStackObjects) {
    struct Guard {
        bool* destroyed;
        ~Guard() { *destroyed = true; }
    };
    for (const auto format :
         {wgpu::TextureFormat::eDepth24Plus, wgpu::TextureFormat::eDepth24PlusStencil8,
          wgpu::TextureFormat::eDepth32FloatStencil8, wgpu::TextureFormat::eNV12, wgpu::TextureFormat::eP010}) {
        for (const bool has_data : {false, true}) {
            for (unsigned operation = 0; operation < 3; ++operation) {
                auto image = image_with_bytes();
                if (!has_data) image.set_data(std::nullopt);
                image.texture_descriptor.format = format;
                bool destroyed                  = false;
                const auto access               = [&] {
                    Guard guard{&destroyed};
                    if (operation == 0)
                        static_cast<void>(image.pixel_data_offset({0, 0, 0}));
                    else if (operation == 1)
                        static_cast<void>(image.pixel_bytes({0, 0, 0}));
                    else
                        static_cast<void>(image.pixel_bytes_mut({0, 0, 0}));
                };
                EXPECT_THROW(access(), std::runtime_error);
                EXPECT_TRUE(destroyed);
            }
        }
    }
}

TEST_F(ImageAccessContract, ResizeRejectsShortSourceAndRetainsOriginalBytes) {
    for (const auto size : {3u, 8u}) {
        auto image = image_with_bytes(size);
        const std::vector<std::byte> original(image.raw_view().begin(), image.raw_view().end());
        EXPECT_THROW(image.resize_in_place({3, 2, 1}), std::out_of_range);
        // Bevy updates the descriptor before checking each source row, but only
        // replaces its old Vec after every copy succeeds.
        EXPECT_EQ(image.width(), 3u);
        EXPECT_EQ(image.height(), 2u);
        EXPECT_EQ(std::vector<std::byte>(image.raw_view().begin(), image.raw_view().end()), original);
    }
}

TEST_F(ImageAccessContract, ResizeWithoutCpuDataRetainsTheGpuCopyRequest) {
    auto image = image_with_bytes();
    image.set_data(std::nullopt);
    EXPECT_NO_THROW(image.resize_in_place({3, 2, 1}));
    EXPECT_FALSE(image.has_data());
    EXPECT_TRUE(image.copy_on_resize());
    EXPECT_EQ(image.width(), 3u);
}

TEST_F(ImageAccessContract, ClearUpdatesCompleteChunksBeforeRejectingThePartialTail) {
    auto image = image_with_bytes(6);
    const std::array pixel{std::byte{9}, std::byte{8}, std::byte{7}, std::byte{6}};
    EXPECT_THROW(image.clear(pixel), std::invalid_argument);
    const std::vector expected{std::byte{9}, std::byte{8}, std::byte{7}, std::byte{6}, std::byte{4}, std::byte{5}};
    EXPECT_EQ(std::vector<std::byte>(image.raw_view().begin(), image.raw_view().end()), expected);
}

TEST_F(ImageAccessContract, EmptyPresentPayloadHasNoChunksToClear) {
    auto image = image_with_bytes(0);
    EXPECT_NO_THROW(image.clear(std::span<const std::byte>{}));
    EXPECT_TRUE(image.has_data());
    EXPECT_TRUE(image.raw_view().empty());
#ifdef NDEBUG
    EXPECT_NO_THROW(image.clear(std::array{std::byte{1}}));
#else
    EXPECT_THROW(image.clear(std::array{std::byte{1}}), std::invalid_argument);
#endif
}

TEST_F(ImageAccessContract, ClearRejectsMismatchedNonemptyChunksWithoutWritingThem) {
    auto image = image_with_bytes();
    const std::vector<std::byte> original(image.raw_view().begin(), image.raw_view().end());
    EXPECT_THROW(image.clear(std::array{std::byte{1}, std::byte{2}}), std::invalid_argument);
    EXPECT_EQ(std::vector<std::byte>(image.raw_view().begin(), image.raw_view().end()), original);
}

TEST_F(ImageAccessContract, ReleaseClearCanCopyASingleMatchingPartialChunk) {
    auto image = image_with_bytes(2);
    const std::array pixel{std::byte{9}, std::byte{8}};
#ifdef NDEBUG
    EXPECT_NO_THROW(image.clear(pixel));
    EXPECT_EQ(std::vector<std::byte>(image.raw_view().begin(), image.raw_view().end()),
              (std::vector<std::byte>{std::byte{9}, std::byte{8}}));
#else
    EXPECT_THROW(image.clear(pixel), std::invalid_argument);
#endif
}
}  // namespace
