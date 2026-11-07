#include <gtest/gtest.h>

#include <vector>

#include "../../../epix_engine/render/render/src/texture_upload.hpp"

namespace {

using epix::render::detail::for_each_texture_upload;
using epix::render::detail::texture_copy_block;
using epix::render::detail::TextureUpload;
using Format = wgpu::TextureFormat;

wgpu::TextureDescriptor descriptor(Format format       = Format::eRGBA8Unorm,
                                   wgpu::Extent3D size = {2, 2, 1},
                                   std::uint32_t mips  = 1) {
    return wgpu::TextureDescriptor{}.setFormat(format).setSize(size).setMipLevelCount(mips).setDimension(
        wgpu::TextureDimension::e2D);
}

std::vector<std::byte> payload(std::size_t size) {
    std::vector<std::byte> result(size);
    for (std::size_t i = 0; i < size; ++i) result[i] = static_cast<std::byte>(i % 256);
    return result;
}

// The expected sizes/offsets below come from the executed pinned wgpu27 utility
// recorder, not a second implementation of the C++ layout calculation.
void expect_upload(const TextureUpload& actual,
                   std::uint32_t layer,
                   std::uint32_t mip,
                   wgpu::Extent3D extent,
                   std::uint32_t row,
                   std::uint32_t rows,
                   std::span<const std::byte> data,
                   std::size_t offset,
                   std::size_t size) {
    EXPECT_EQ(actual.layer, layer);
    EXPECT_EQ(actual.mip, mip);
    EXPECT_EQ(actual.extent.width, extent.width);
    EXPECT_EQ(actual.extent.height, extent.height);
    EXPECT_EQ(actual.extent.depthOrArrayLayers, extent.depthOrArrayLayers);
    EXPECT_EQ(actual.layout.offset, 0u);
    EXPECT_EQ(actual.layout.bytesPerRow, row);
    EXPECT_EQ(actual.layout.rowsPerImage, rows);
    EXPECT_EQ(actual.data.size(), size);
    EXPECT_EQ(actual.data.data(), data.data() + offset);
}

TEST(ImageUploadLayout, ExactAndTrailingRgbaUseTightlyPackedSourceRows) {
    for (const auto count : {16u, 20u}) {
        const auto data    = payload(count);
        std::size_t writes = 0;
        for_each_texture_upload(descriptor(), false, data, [&](const TextureUpload& upload) {
            expect_upload(upload, 0, 0, {2, 2, 1}, 8, 2, data, 0, 16);
            ++writes;
        });
        EXPECT_EQ(writes, 1u);
    }
}

TEST(ImageUploadLayout, EmptyAndTruncatedInputsAreRejectedBeforeAnyWrite) {
    for (const auto width : {2u, 64u}) {
        for (const auto length : {0u, width * 4 - 1}) {
            const auto data    = payload(length);
            std::size_t writes = 0;
            EXPECT_THROW(for_each_texture_upload(descriptor(Format::eRGBA8Unorm, {width, 1, 1}), false, data,
                                                 [&](const TextureUpload&) { ++writes; }),
                         std::out_of_range);
            EXPECT_EQ(writes, 0u);
        }
    }
}

TEST(ImageUploadLayout, LaterShortMipPreservesOnlyThePrecedingWrite) {
    const auto data    = payload(16);
    std::size_t writes = 0;
    EXPECT_THROW(for_each_texture_upload(descriptor(Format::eRGBA8Unorm, {2, 2, 1}, 2), false, data,
                                         [&](const TextureUpload& upload) {
                                             expect_upload(upload, 0, 0, {2, 2, 1}, 8, 2, data, 0, 16);
                                             ++writes;
                                         }),
                 std::out_of_range);
    EXPECT_EQ(writes, 1u);
}

TEST(ImageUploadLayout, LaterShortLayerPreservesOnlyThePrecedingWrite) {
    const auto data    = payload(16);
    std::size_t writes = 0;
    EXPECT_THROW(for_each_texture_upload(descriptor(Format::eRGBA8Unorm, {2, 2, 2}), false, data,
                                         [&](const TextureUpload& upload) {
                                             expect_upload(upload, 0, 0, {2, 2, 1}, 8, 2, data, 0, 16);
                                             ++writes;
                                         }),
                 std::out_of_range);
    EXPECT_EQ(writes, 1u);
}

TEST(ImageUploadLayout, LayerMajorVisitsAllMipsBeforeTheNextLayer) {
    const auto data = payload(40);
    std::vector<TextureUpload> writes;
    for_each_texture_upload(descriptor(Format::eRGBA8Unorm, {2, 2, 2}, 2), false, data,
                            [&](const TextureUpload& upload) { writes.push_back(upload); });
    ASSERT_EQ(writes.size(), 4u);
    expect_upload(writes[0], 0, 0, {2, 2, 1}, 8, 2, data, 0, 16);
    expect_upload(writes[1], 0, 1, {1, 1, 1}, 4, 1, data, 16, 4);
    expect_upload(writes[2], 1, 0, {2, 2, 1}, 8, 2, data, 20, 16);
    expect_upload(writes[3], 1, 1, {1, 1, 1}, 4, 1, data, 36, 4);
}

TEST(ImageUploadLayout, MipMajorVisitsAllLayersBeforeTheNextMip) {
    const auto data = payload(40);
    std::vector<TextureUpload> writes;
    for_each_texture_upload(descriptor(Format::eRGBA8Unorm, {2, 2, 2}, 2), true, data,
                            [&](const TextureUpload& upload) { writes.push_back(upload); });
    ASSERT_EQ(writes.size(), 4u);
    expect_upload(writes[0], 0, 0, {2, 2, 1}, 8, 2, data, 0, 16);
    expect_upload(writes[1], 1, 0, {2, 2, 1}, 8, 2, data, 16, 16);
    expect_upload(writes[2], 0, 1, {1, 1, 1}, 4, 1, data, 32, 4);
    expect_upload(writes[3], 1, 1, {1, 1, 1}, 4, 1, data, 36, 4);
}

TEST(ImageUploadLayout, VolumeDepthShrinksWithItsMips) {
    const auto data = payload(26);
    auto desc       = descriptor(Format::eR8Unorm, {2, 3, 4}, 2);
    desc.dimension  = wgpu::TextureDimension::e3D;
    std::vector<TextureUpload> writes;
    for_each_texture_upload(desc, false, data, [&](const TextureUpload& upload) { writes.push_back(upload); });
    ASSERT_EQ(writes.size(), 2u);
    expect_upload(writes[0], 0, 0, {2, 3, 4}, 2, 3, data, 0, 24);
    expect_upload(writes[1], 0, 1, {1, 1, 2}, 1, 1, data, 24, 2);
}

TEST(ImageUploadLayout, Bc1SmallMipsRetainWholePhysicalBlocksPerLayer) {
    const auto data = payload(80);
    std::vector<TextureUpload> writes;
    for_each_texture_upload(descriptor(Format::eBC1RGBAUnorm, {8, 4, 2}, 4), false, data,
                            [&](const TextureUpload& upload) { writes.push_back(upload); });
    ASSERT_EQ(writes.size(), 8u);
    expect_upload(writes[0], 0, 0, {8, 4, 1}, 16, 1, data, 0, 16);
    expect_upload(writes[1], 0, 1, {4, 4, 1}, 8, 1, data, 16, 8);
    expect_upload(writes[2], 0, 2, {4, 4, 1}, 8, 1, data, 24, 8);
    expect_upload(writes[3], 0, 3, {4, 4, 1}, 8, 1, data, 32, 8);
    expect_upload(writes[4], 1, 0, {8, 4, 1}, 16, 1, data, 40, 16);
    expect_upload(writes[5], 1, 1, {4, 4, 1}, 8, 1, data, 56, 8);
    expect_upload(writes[6], 1, 2, {4, 4, 1}, 8, 1, data, 64, 8);
    expect_upload(writes[7], 1, 3, {4, 4, 1}, 8, 1, data, 72, 8);
}

TEST(ImageUploadLayout, Bc3UsesSixteenByteBlocks) {
    const auto data = payload(80);
    std::vector<TextureUpload> writes;
    for_each_texture_upload(descriptor(Format::eBC3RGBAUnorm, {8, 4, 1}, 4), false, data,
                            [&](const TextureUpload& upload) { writes.push_back(upload); });
    ASSERT_EQ(writes.size(), 4u);
    expect_upload(writes[0], 0, 0, {8, 4, 1}, 32, 1, data, 0, 32);
    expect_upload(writes[1], 0, 1, {4, 4, 1}, 16, 1, data, 32, 16);
    expect_upload(writes[2], 0, 2, {4, 4, 1}, 16, 1, data, 48, 16);
    expect_upload(writes[3], 0, 3, {4, 4, 1}, 16, 1, data, 64, 16);
}

TEST(ImageUploadLayout, AstcUsesBlockRowsAndRoundsBothPhysicalDimensions) {
    const auto data = payload(192);
    std::vector<TextureUpload> writes;
    for_each_texture_upload(descriptor(Format::eASTC6x5Unorm, {12, 10, 2}, 3), true, data,
                            [&](const TextureUpload& upload) { writes.push_back(upload); });
    ASSERT_EQ(writes.size(), 6u);
    expect_upload(writes[0], 0, 0, {12, 10, 1}, 32, 2, data, 0, 64);
    expect_upload(writes[1], 1, 0, {12, 10, 1}, 32, 2, data, 64, 64);
    expect_upload(writes[2], 0, 1, {6, 5, 1}, 16, 1, data, 128, 16);
    expect_upload(writes[3], 1, 1, {6, 5, 1}, 16, 1, data, 144, 16);
    expect_upload(writes[4], 0, 2, {6, 5, 1}, 16, 1, data, 160, 16);
    expect_upload(writes[5], 1, 2, {6, 5, 1}, 16, 1, data, 176, 16);
}

TEST(ImageUploadLayout, AlignedRowsAndOneDimensionalTexturesNeedNoStaging) {
    const auto data    = payload(256);
    auto desc          = descriptor(Format::eRGBA8Unorm, {64, 1, 1});
    desc.dimension     = wgpu::TextureDimension::e1D;
    std::size_t writes = 0;
    for_each_texture_upload(desc, false, data, [&](const TextureUpload& upload) {
        expect_upload(upload, 0, 0, {64, 1, 1}, 256, 1, data, 0, 256);
        ++writes;
    });
    EXPECT_EQ(writes, 1u);
}

TEST(ImageUploadLayout, NoAllAspectCopySizeRetainsTheNativeFourByteFallback) {
    const auto data = payload(4);
    for (const auto format : {Format::eDepth24Plus, Format::eDepth24PlusStencil8, Format::eDepth32FloatStencil8,
                              Format::eNV12, Format::eP010}) {
        EXPECT_FALSE(texture_copy_block(format).bytes.has_value());
        std::size_t writes = 0;
        for_each_texture_upload(descriptor(format, {1, 1, 1}), false, data, [&](const TextureUpload& upload) {
            expect_upload(upload, 0, 0, {1, 1, 1}, 4, 1, data, 0, 4);
            ++writes;
        });
        EXPECT_EQ(writes, 1u);
    }
}

TEST(ImageUploadLayout, NormalizedSixteenBitComponentsKeepTheirCopySizes) {
    EXPECT_EQ(texture_copy_block(Format::eR16Snorm).bytes, 2u);
    EXPECT_EQ(texture_copy_block(Format::eRG16Snorm).bytes, 4u);
    EXPECT_EQ(texture_copy_block(Format::eRGBA16Snorm).bytes, 8u);
}

TEST(ImageUploadLayout, InvalidFormatAndOversizedRowsFailBeforeWriting) {
    const auto data  = payload(16);
    const auto write = [](const TextureUpload&) { FAIL() << "Invalid layout reached the writer"; };
    EXPECT_THROW(for_each_texture_upload(descriptor(Format::eUndefined), false, data, write), std::invalid_argument);
    EXPECT_THROW(for_each_texture_upload(descriptor(Format::eRGBA32Float, {0xFFFFFFFFu, 1, 1}), false, data, write),
                 std::overflow_error);
}

}  // namespace
