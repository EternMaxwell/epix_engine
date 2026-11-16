#pragma once

#ifndef EPIX_CXX_MODULE
#include <array>
#include <cstddef>
#include <cstdint>
#include <epix/assets.hpp>
#include <epix/ecs.hpp>
#include <epix/image.hpp>
#include <optional>
#include <unordered_map>
#include <vector>
#endif
#include <epix/pbr/clustered_decal.hpp>

namespace epix::render::render_resource {
// Mat4 (64), indices (16) and four initialized words (16) cover all 96
// bytes. The source record asserts these offsets and has no implicit padding.
template <>
struct RawBufferElementInfo<::epix::pbr::RenderClusteredDecal> {
    static constexpr bool has_no_uninit = true;
};
}  // namespace epix::render::render_resource

namespace epix::pbr {

namespace detail {
struct ClusteredDecalExtractionAccess;
struct RenderViewClusteredDecalBindGroupEntries;
}

/** @brief Native clustered-decal upload buffer. Empty scenes upload one default
 * record so a valid storage binding remains available (Bevy clustered.rs). */
EPIX_EXPORT struct DecalsBuffer : render::render_resource::RawBufferVec<RenderClusteredDecal> {
    DecalsBuffer() : RawBufferVec(wgpu::BufferUsage::eStorage) {}
};

EPIX_EXPORT class RenderClusteredDecals;
EPIX_EXPORT inline void upload_decals(ecs::Res<RenderClusteredDecals>, ecs::ResMut<DecalsBuffer>,
                                     ecs::Res<wgpu::Device>, ecs::Res<wgpu::Queue>);

/** @brief Scene-wide decal records and deduplicated image identities.
 * This is Bevy's public record resource, not the clustered rendering plugin. */
EPIX_EXPORT class RenderClusteredDecals {
    using ImageId = assets::AssetId<image::Image>;
    std::vector<ImageId> binding_index_to_textures;
    std::unordered_map<ImageId, std::int32_t> texture_to_binding_index;
    std::vector<RenderClusteredDecal> decals;
    std::unordered_map<ecs::Entity, std::size_t> entity_to_decal_index;

    void clear() {
        binding_index_to_textures.clear();
        texture_to_binding_index.clear();
        decals.clear();
        entity_to_decal_index.clear();
    }
    friend struct detail::ClusteredDecalExtractionAccess;
    friend struct detail::RenderViewClusteredDecalBindGroupEntries;

    std::int32_t get_or_insert_image(ImageId image_id) {
        if (const auto found = texture_to_binding_index.find(image_id); found != texture_to_binding_index.end())
            return found->second;
        const auto index = static_cast<std::int32_t>(binding_index_to_textures.size());
        binding_index_to_textures.push_back(image_id);
        texture_to_binding_index.emplace(image_id, index);
        return index;
    }
    friend void upload_decals(ecs::Res<RenderClusteredDecals>, ecs::ResMut<DecalsBuffer>,
                              ecs::Res<wgpu::Device>, ecs::Res<wgpu::Queue>);

   public:
    void insert_decal(ecs::Entity entity, std::array<std::optional<ImageId>, 4> images,
                      glm::mat4 local_from_world, std::uint32_t tag) {
        std::array<std::int32_t, 4> indices;
        for (std::size_t slot = 0; slot < images.size(); ++slot)
            indices[slot] = images[slot] ? get_or_insert_image(*images[slot]) : -1;
        const auto index = decals.size();
        decals.push_back(RenderClusteredDecal{.local_from_world = local_from_world,
                                              .image_indices = indices, .tag = tag});
        entity_to_decal_index.insert_or_assign(entity, index);
    }
    [[nodiscard]] std::optional<std::size_t> get(ecs::Entity entity) const {
        if (const auto found = entity_to_decal_index.find(entity); found != entity_to_decal_index.end())
            return found->second;
        return std::nullopt;
    }
};

inline void upload_decals(ecs::Res<RenderClusteredDecals> records, ecs::ResMut<DecalsBuffer> buffer,
                           ecs::Res<wgpu::Device> device, ecs::Res<wgpu::Queue> queue) {
    buffer->clear();
    for (const auto& record : records->decals) buffer->push(record);
    if (buffer->is_empty()) buffer->push(RenderClusteredDecal{});
    buffer->write_buffer(*device, *queue);
}

}  // namespace epix::pbr
