#pragma once

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <stdexcept>
#include <webgpu/webgpu.hpp>

namespace epix::render::detail {

// wgpu-types 27 TextureFormat::block_dimensions/block_copy_size(None).
// These describe GPU copies, not Image's intentionally narrower pixel access.
struct TextureCopyBlock {
    std::uint32_t width;
    std::uint32_t height;
    std::optional<std::uint32_t> bytes;
};

inline TextureCopyBlock texture_copy_block(wgpu::TextureFormat format) {
    using enum wgpu::TextureFormat;
    switch (format) {
        case eR8Unorm:
        case eR8Snorm:
        case eR8Uint:
        case eR8Sint:
        case eStencil8:
            return {1, 1, 1};
        case eRG8Unorm:
        case eRG8Snorm:
        case eRG8Uint:
        case eRG8Sint:
        case eR16Unorm:
        case eR16Snorm:
        case eR16Uint:
        case eR16Sint:
        case eR16Float:
        case eDepth16Unorm:
            return {1, 1, 2};
        case eRGBA8Unorm:
        case eRGBA8UnormSrgb:
        case eRGBA8Snorm:
        case eRGBA8Uint:
        case eRGBA8Sint:
        case eBGRA8Unorm:
        case eBGRA8UnormSrgb:
        case eRG16Unorm:
        case eRG16Snorm:
        case eRG16Uint:
        case eRG16Sint:
        case eRG16Float:
        case eR32Uint:
        case eR32Sint:
        case eR32Float:
        case eRGB9E5Ufloat:
        case eRGB10A2Uint:
        case eRGB10A2Unorm:
        case eRG11B10Ufloat:
        case eDepth32Float:
            return {1, 1, 4};
        case eRGBA16Unorm:
        case eRGBA16Snorm:
        case eRGBA16Uint:
        case eRGBA16Sint:
        case eRGBA16Float:
        case eRG32Uint:
        case eRG32Sint:
        case eRG32Float:
            return {1, 1, 8};
        case eRGBA32Uint:
        case eRGBA32Sint:
        case eRGBA32Float:
            return {1, 1, 16};
        case eDepth24Plus:
        case eDepth24PlusStencil8:
        case eDepth32FloatStencil8:
        case eNV12:
        case eP010:
            return {1, 1, std::nullopt};
        case eBC1RGBAUnorm:
        case eBC1RGBAUnormSrgb:
        case eBC4RUnorm:
        case eBC4RSnorm:
        case eETC2RGB8Unorm:
        case eETC2RGB8UnormSrgb:
        case eETC2RGB8A1Unorm:
        case eETC2RGB8A1UnormSrgb:
        case eEACR11Unorm:
        case eEACR11Snorm:
            return {4, 4, 8};
        case eBC2RGBAUnorm:
        case eBC2RGBAUnormSrgb:
        case eBC3RGBAUnorm:
        case eBC3RGBAUnormSrgb:
        case eBC5RGUnorm:
        case eBC5RGSnorm:
        case eBC6HRGBUfloat:
        case eBC6HRGBFloat:
        case eBC7RGBAUnorm:
        case eBC7RGBAUnormSrgb:
        case eETC2RGBA8Unorm:
        case eETC2RGBA8UnormSrgb:
        case eEACRG11Unorm:
        case eEACRG11Snorm:
        case eASTC4x4Unorm:
        case eASTC4x4UnormSrgb:
            return {4, 4, 16};
        case eASTC5x4Unorm:
        case eASTC5x4UnormSrgb:
            return {5, 4, 16};
        case eASTC5x5Unorm:
        case eASTC5x5UnormSrgb:
            return {5, 5, 16};
        case eASTC6x5Unorm:
        case eASTC6x5UnormSrgb:
            return {6, 5, 16};
        case eASTC6x6Unorm:
        case eASTC6x6UnormSrgb:
            return {6, 6, 16};
        case eASTC8x5Unorm:
        case eASTC8x5UnormSrgb:
            return {8, 5, 16};
        case eASTC8x6Unorm:
        case eASTC8x6UnormSrgb:
            return {8, 6, 16};
        case eASTC8x8Unorm:
        case eASTC8x8UnormSrgb:
            return {8, 8, 16};
        case eASTC10x5Unorm:
        case eASTC10x5UnormSrgb:
            return {10, 5, 16};
        case eASTC10x6Unorm:
        case eASTC10x6UnormSrgb:
            return {10, 6, 16};
        case eASTC10x8Unorm:
        case eASTC10x8UnormSrgb:
            return {10, 8, 16};
        case eASTC10x10Unorm:
        case eASTC10x10UnormSrgb:
            return {10, 10, 16};
        case eASTC12x10Unorm:
        case eASTC12x10UnormSrgb:
            return {12, 10, 16};
        case eASTC12x12Unorm:
        case eASTC12x12UnormSrgb:
            return {12, 12, 16};
        default:
            throw std::invalid_argument("Texture format has no upload block metadata.");
    }
}

struct TextureUpload {
    std::uint32_t layer;
    std::uint32_t mip;
    wgpu::Extent3D extent;
    wgpu::TexelCopyBufferLayout layout;
    std::span<const std::byte> data;
};

// Mirrors wgpu 27 DeviceExt::create_texture_with_data. The callback receives only
// checked source spans, one at a time, so a later short mip cannot cause an unsafe
// read and does not suppress preceding writes. Queue writes do not require the
// 256-byte row alignment used by buffer-to-texture command copies.
template <typename Write>
    requires std::invocable<Write&, const TextureUpload&>
void for_each_texture_upload(const wgpu::TextureDescriptor& desc,
                             bool mip_major,
                             std::span<const std::byte> data,
                             Write&& write) {
    const auto block = texture_copy_block(desc.format);
    // No all-aspect copy size exists for some depth/stencil and planar formats.
    // The native utility uses 4 and leaves aspect validation to the GPU API.
    const auto block_size = block.bytes.value_or(4);
    const auto layers     = desc.dimension == wgpu::TextureDimension::e2D ? desc.size.depthOrArrayLayers : 1u;
    const auto outer      = mip_major ? desc.mipLevelCount : layers;
    const auto inner      = mip_major ? layers : desc.mipLevelCount;
    std::size_t offset    = 0;
    for (std::uint32_t a = 0; a < outer; ++a) {
        for (std::uint32_t b = 0; b < inner; ++b) {
            const auto layer = mip_major ? b : a;
            const auto mip   = mip_major ? a : b;
            if (mip >= 32) throw std::out_of_range("Texture mip level exceeds the extent representation.");
            const auto width = std::max(1u, desc.size.width >> mip);
            const auto height =
                desc.dimension == wgpu::TextureDimension::e1D ? 1u : std::max(1u, desc.size.height >> mip);
            const auto depth =
                desc.dimension == wgpu::TextureDimension::e3D ? std::max(1u, desc.size.depthOrArrayLayers >> mip) : 1u;
            const auto width_blocks    = (std::uint64_t{width} + block.width - 1) / block.width;
            const auto height_blocks   = (std::uint64_t{height} + block.height - 1) / block.height;
            const auto physical_width  = width_blocks * block.width;
            const auto physical_height = height_blocks * block.height;
            const auto bytes_per_row   = width_blocks * block_size;
            constexpr auto max_extent  = std::numeric_limits<std::uint32_t>::max();
            if (physical_width > max_extent || physical_height > max_extent || bytes_per_row > max_extent) {
                throw std::overflow_error("Texture upload extent or row size is too large.");
            }
            constexpr auto max_size = std::numeric_limits<std::size_t>::max();
            if (bytes_per_row > max_size / height_blocks || bytes_per_row * height_blocks > max_size / depth) {
                throw std::overflow_error("Texture upload byte size is too large.");
            }
            const auto size = static_cast<std::size_t>(bytes_per_row * height_blocks * depth);
            if (offset > data.size() || size > data.size() - offset) {
                throw std::out_of_range("Image data is shorter than its texture upload subresource.");
            }
            const TextureUpload upload{
                layer,
                mip,
                {static_cast<std::uint32_t>(physical_width), static_cast<std::uint32_t>(physical_height), depth},
                wgpu::TexelCopyBufferLayout{}
                    .setOffset(0)
                    .setBytesPerRow(static_cast<std::uint32_t>(bytes_per_row))
                    .setRowsPerImage(static_cast<std::uint32_t>(height_blocks)),
                data.subspan(offset, size)};
            std::invoke(write, upload);
            offset += size;
        }
    }
}

}  // namespace epix::render::detail
