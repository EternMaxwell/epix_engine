#pragma once

#ifndef EPIX_CXX_MODULE
#include <epix/render/extract.hpp>
#include <epix/transform.hpp>
#include <glm/gtc/matrix_inverse.hpp>
#include <concepts>
#endif
#include <epix/pbr/cluster.hpp>
#include <epix/pbr/clustered_decal_resources.hpp>
#include <epix/pbr/directional_light.hpp>
#include <epix/pbr/light_cluster.hpp>
#include <epix/pbr/point_light.hpp>
#include <epix/pbr/spot_light.hpp>

namespace epix::pbr {
namespace detail {
struct ClusteredDecalExtractionAccess {
    static void clear(RenderClusteredDecals& records) { records.clear(); }
};
template <typename Component>
using ClusteredDecalExtractQuery = app::Extract<ecs::Query<ecs::Item<render::sync_world::RenderEntity,
    const Component&, const transform::GlobalTransform&, const camera::ViewVisibility&>>>;
}  // namespace detail

/** @brief Rebuild visible decal/light-texture records in pinned native order.
 * Query identities are render entities; missing images are kept as asset IDs.
 * This system is intentionally independent of feature/device support. */
EPIX_EXPORT inline void extract_decals(
    detail::ClusteredDecalExtractQuery<ClusteredDecal> decals,
    detail::ClusteredDecalExtractQuery<SpotLightTexture> spot_light_textures,
    detail::ClusteredDecalExtractQuery<PointLightTexture> point_light_textures,
    detail::ClusteredDecalExtractQuery<DirectionalLightTexture> directional_light_textures,
    ecs::ResMut<RenderClusteredDecals> records) {
    detail::ClusteredDecalExtractionAccess::clear(*records);
    const auto image_id = [](const std::optional<assets::Handle<image::Image>>& handle) {
        return handle.transform([](const auto& value) { return value.id(); });
    };
    for (auto&& [entity, decal, transform, visibility] : decals.iter()) {
        if (!visibility.get()) continue;
        records->insert_decal(entity.id(), {image_id(decal.base_color_texture), image_id(decal.normal_map_texture),
            image_id(decal.metallic_roughness_texture), image_id(decal.emissive_texture)},
            glm::affineInverse(transform.matrix), decal.tag);
    }
    const auto extract_light_textures = [&]<typename Component>(detail::ClusteredDecalExtractQuery<Component>& query) {
        for (auto&& [entity, texture, transform, visibility] : query.iter()) {
            if (!visibility.get()) continue;
            std::uint32_t tag = 0;
            if constexpr (std::same_as<Component, PointLightTexture>) tag = static_cast<std::uint32_t>(texture.cubemap_layout);
            else if constexpr (std::same_as<Component, DirectionalLightTexture>) tag = texture.tiled ? 1u : 0u;
            records->insert_decal(entity.id(), {texture.image.id(), {}, {}, {}}, glm::affineInverse(transform.matrix), tag);
        }
    };
    extract_light_textures(spot_light_textures);
    extract_light_textures(point_light_textures);
    extract_light_textures(directional_light_textures);
}

/** @brief Copy the component independently of visibility/transform availability.
 * SyncComponentPlugin<ClusteredDecal> must establish the render mapping first. */
EPIX_EXPORT inline void extract_clustered_decal(ecs::Commands commands, ecs::Local<std::size_t> previous_len,
    app::Extract<ecs::Query<ecs::Item<render::sync_world::RenderEntity, const ClusteredDecal&>>> query) {
    std::vector<std::pair<ecs::Entity, ClusteredDecal>> values;
    values.reserve(*previous_len);
    for (auto&& [entity, component] : query.iter()) values.emplace_back(entity.id(), component);
    *previous_len = values.size();
    commands.try_insert_batch(std::move(values));
}

/** @brief Publish only actual clustered-decal records after prepare_lights has
 * reset/populated the global index table. Light-texture records stay separate. */
EPIX_EXPORT inline void prepare_decals(ecs::Query<ecs::Entity, ecs::With<ClusteredDecal>> decals,
    ecs::ResMut<GlobalClusterableObjectMeta> meta, ecs::Res<RenderClusteredDecals> records) {
    for (const auto entity : decals.iter()) {
        if (const auto index = records->get(entity)) meta->entity_to_index.insert_or_assign(entity, *index);
    }
}

}  // namespace epix::pbr
