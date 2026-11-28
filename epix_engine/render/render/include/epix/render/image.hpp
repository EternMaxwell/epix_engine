#pragma once

#ifndef EPIX_CXX_MODULE
#include <cstddef>
#include <cstdint>
#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/common.hpp>
#include <epix/image.hpp>
#include <epix/render/assets.hpp>
#include <expected>
#include <glm/glm.hpp>
#include <optional>
#include <stdexcept>
#include <tuple>
#include <webgpu/webgpu.hpp>
#endif

namespace epix::render {
/** @brief Resource holding the default sampler used for image textures. */
EPIX_EXPORT struct DefaultImageSampler {
    /** @brief The default GPU sampler. */
    wgpu::Sampler sampler;
};

/** @brief Install texture services for the Render app. Added by RenderPlugin.
 * Install ImagePlugin before RenderPlugin to enable GPU image assets and fallback textures. */
EPIX_EXPORT struct TexturePlugin {
    EPIX_API void attach(app::App& app) const;
};
}  // namespace epix::render

namespace epix::render::texture {
/**
 * @brief The GPU representation of an image: texture, view, format, sampler
 * and metadata (Bevy 0.18 `GpuImage`).
 */
EPIX_EXPORT struct GpuImage {
    /** @brief The GPU texture. */
    wgpu::Texture texture;
    /** @brief A texture view for binding in shaders. */
    wgpu::TextureView texture_view;
    /** @brief Format of the texture. */
    wgpu::TextureFormat texture_format = wgpu::TextureFormat::eUndefined;
    /** @brief Optional view format override. */
    std::optional<wgpu::TextureFormat> texture_view_format;
    /** @brief Sampler used when sampling this image. */
    wgpu::Sampler sampler;
    /** @brief Texture size. */
    wgpu::Extent3D size{};
    /** @brief Number of mip levels. */
    std::uint32_t mip_level_count = 1;
    /** @brief True if the source image provided data on the last upload. */
    bool had_data = false;

    /** @brief Aspect ratio (width / height) of a 2D image (Bevy
     * GpuImage::aspect_ratio, gpu_image.rs:142-146). epix returns a float
     * ratio; Bevy returns an AspectRatio type. A zero dimension is rejected
     * in both. */
    float aspect_ratio() const {
        if (size.width == 0 || size.height == 0) {
            throw std::invalid_argument(
                "Failed to calculate aspect ratio: Image dimensions must be positive, non-zero values");
        }
        return static_cast<float>(size.width) / static_cast<float>(size.height);
    }
    /** @brief Size of a 2D image as (width, height) (Bevy
     * GpuImage::size_2d, gpu_image.rs:150-152). */
    glm::uvec2 size_2d() const { return glm::uvec2(size.width, size.height); }
};
}  // namespace epix::render::texture

template <>
struct epix::render::RenderAsset<epix::render::texture::GpuImage> {
    using Param          = std::tuple<epix::ecs::Res<wgpu::Device>,
                                      epix::ecs::Res<wgpu::Queue>,
                                      epix::ecs::Res<epix::render::DefaultImageSampler>>;
    using SourceAsset    = epix::image::Image;
    using ExtractedAsset = epix::image::Image;

    EPIX_API std::expected<epix::render::texture::GpuImage, epix::render::PrepareAssetError<epix::image::Image>>
    prepare_asset(epix::image::Image&& asset,
                  epix::assets::AssetId<epix::image::Image> id,
                  Param param,
                  const epix::render::texture::GpuImage* previous);
    epix::assets::RenderAssetUsages asset_usage(const epix::image::Image& asset) const noexcept {
        return asset.usage();
    }
    std::optional<std::size_t> byte_len(const epix::image::Image& asset) const noexcept {
        return asset.has_data() ? std::optional{asset.raw_view().size_bytes()} : std::nullopt;
    }
    /** @brief Move render-only pixel data out of the stored image while
     * retaining its metadata in the main-world asset (Bevy
     * `GpuImage::take_gpu_data`). */
    std::expected<epix::image::Image, epix::render::AssetExtractionError> take_gpu_data(
        epix::image::Image& source, const epix::render::texture::GpuImage* previous_gpu_asset) const {
        const bool valid_upload = source.has_data() || !previous_gpu_asset || !previous_gpu_asset->had_data;
        if (!valid_upload) {
            return std::unexpected(epix::render::AssetExtractionError::AlreadyExtracted);
        }
        return source.take_data();
    }
};
