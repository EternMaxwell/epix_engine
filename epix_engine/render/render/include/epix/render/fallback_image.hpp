#pragma once

#ifndef EPIX_CXX_MODULE
#include <cstdint>
#include <epix/common.hpp>
#include <epix/ecs.hpp>
#include <functional>
#include <unordered_map>
#include <utility>
#include <webgpu/webgpu.hpp>
#endif

#include <epix/render/image.hpp>

namespace epix::render::texture {
/**
 * @brief Resource holding the default (1x1 white) fallback images used when a
 * texture asset is missing, one per texture view dimension (Bevy
 * `FallbackImage`, fallback_image.rs:23-47).
 */
EPIX_EXPORT struct FallbackImage {
    /** @brief Fallback for TextureViewDimension::eD1. */
    GpuImage d1;
    /** @brief Fallback for TextureViewDimension::e2D. */
    GpuImage d2;
    /** @brief Fallback for TextureViewDimension::e2DArray. */
    GpuImage d2_array;
    /** @brief Fallback for TextureViewDimension::eCube. */
    GpuImage cube;
    /** @brief Fallback for TextureViewDimension::eCubeArray. */
    GpuImage cube_array;
    /** @brief Fallback for TextureViewDimension::e3D. */
    GpuImage d3;

    /** @brief Create the 1x1 white fallback images (Bevy fallback_image.rs
     * FromWorld, created by TexturePlugin::finish). */
    EPIX_API static FallbackImage from_world(epix::ecs::World& world);

    /** @brief The fallback image for the given dimension, or nullptr for
     * unknown dimensions (Bevy FallbackImage::get). */
    const GpuImage* get(wgpu::TextureViewDimension dimension) const noexcept {
        switch (dimension) {
            case wgpu::TextureViewDimension::e1D:
                return &d1;
            case wgpu::TextureViewDimension::e2D:
                return &d2;
            case wgpu::TextureViewDimension::e2DArray:
                return &d2_array;
            case wgpu::TextureViewDimension::eCube:
                return &cube;
            case wgpu::TextureViewDimension::eCubeArray:
                return &cube_array;
            case wgpu::TextureViewDimension::e3D:
                return &d3;
            default:
                return nullptr;
        }
    }
};

/** @brief Fallback image whose texture is filled with zeroes (Bevy `FallbackImageZero`). */
EPIX_EXPORT struct FallbackImageZero {
    /** @brief The zero-filled GPU image. */
    GpuImage image;

    /** @brief Create the 1x1 transparent-black fallback (Bevy
     * fallback_image.rs FromWorld). */
    EPIX_API static FallbackImageZero from_world(epix::ecs::World& world);
};

/** @brief Fallback cubemap image (Bevy `FallbackImageCubemap`). */
EPIX_EXPORT struct FallbackImageCubemap {
    /** @brief The cubemap GPU image. */
    GpuImage image;

    /** @brief Create the 1x1 white cubemap fallback (Bevy
     * fallback_image.rs FromWorld). */
    EPIX_API static FallbackImageCubemap from_world(epix::ecs::World& world);
};

namespace detail {
/** @brief Hash for (samples, format) keys. */
struct MsaaCacheKeyHash {
    std::size_t operator()(const std::pair<std::uint32_t, wgpu::TextureFormat>& key) const noexcept {
        std::size_t h = std::hash<std::uint32_t>{}(key.first);
        h ^= std::hash<std::uint32_t>{}(static_cast<std::uint32_t>(key.second)) + 0x9e3779b9 + (h << 6) + (h >> 2);
        return h;
    }
};
}  // namespace detail

/** @brief Lazy per-(samples, format) MSAA fallback image cache (Bevy
 * `FallbackImageFormatMsaaCache`). */
EPIX_EXPORT struct FallbackImageFormatMsaaCache {
    /** @brief Key: (sample count, texture format). */
    using Key = std::pair<std::uint32_t, wgpu::TextureFormat>;

    /** @brief Get or create the MSAA fallback image for the given sample
     * count and format. `create` builds the image on cache miss (Bevy
     * FallbackImageMsaa::get). */
    GpuImage* get_or_create(const Key& key, std::function<GpuImage()> create) {
        if (auto it = images.find(key); it != images.end()) {
            return &it->second;
        }
        return &images.emplace(key, create()).first->second;
    }
    /** @brief True when the cache is empty. */
    bool is_empty() const noexcept { return images.empty(); }

   private:
    std::unordered_map<Key, GpuImage, detail::MsaaCacheKeyHash> images;
};

}  // namespace epix::render::texture
