#pragma once

#include <epix/pbr/clustered_decal_resources.hpp>
#ifndef EPIX_CXX_MODULE
#include <epix/render/fallback_image.hpp>
#include <epix/render/assets.hpp>
#endif

namespace epix::pbr::detail {

/** Native per-view decal bindings. Handles retain the borrowed native resources
 * until group creation; the scene's private image order remains authoritative. */
struct RenderViewClusteredDecalBindGroupEntries {
    wgpu::Buffer decals;
    std::vector<wgpu::TextureView> texture_views;
    wgpu::Sampler sampler;

    static std::optional<RenderViewClusteredDecalBindGroupEntries> get(
        const RenderClusteredDecals& records, const DecalsBuffer& buffer,
        const render::RenderAssets<render::texture::GpuImage>& images,
        const render::texture::FallbackImage& fallback, const wgpu::Device& device,
        bool decals_are_usable) {
        if (!decals_are_usable) return std::nullopt;
        auto sampler = fallback.d2.sampler;
        for (const auto id : records.binding_index_to_textures) {
            if (const auto image = images.get(id)) {
                sampler = image->sampler;
                break;
            }
        }
        std::vector<wgpu::TextureView> views;
        views.reserve(records.binding_index_to_textures.size());
        for (const auto id : records.binding_index_to_textures) {
            const auto image = images.get(id);
            views.push_back(image ? image->texture_view : fallback.d2.texture_view);
        }
        if (!device.hasFeature(wgpu::FeatureName::ePartiallyBoundBindingArray)) {
            while (views.size() < max_view_decals(false)) views.push_back(fallback.d2.texture_view);
        } else if (views.empty()) {
            views.push_back(fallback.d2.texture_view);
        }
        if (!buffer.buffer()) return std::nullopt;
        return RenderViewClusteredDecalBindGroupEntries{
            .decals = *buffer.buffer(), .texture_views = std::move(views), .sampler = std::move(sampler)};
    }
};
}  // namespace epix::pbr::detail
