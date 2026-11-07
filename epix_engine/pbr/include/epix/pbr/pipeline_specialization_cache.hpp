#pragma once

#ifndef EPIX_CXX_MODULE
#include <epix/common.hpp>
#include <epix/ecs/core/tick.hpp>
#include <epix/render/pipeline_server.hpp>
#include <epix/render/sync_world.hpp>
#include <epix/render/view.hpp>
#include <unordered_map>
#include <utility>
#endif

#include <epix/pbr/mesh_pipeline_key.hpp>

namespace epix::pbr {
// Independent declarations let material removal sweep all three caches without
// making material.hpp include prepass.hpp (which already needs MaterialPipeline).
EPIX_EXPORT struct SpecializedPrepassMaterialViewPipelineCache {
    render::sync_world::MainEntityHashMap<std::pair<ecs::Tick, render::CachedRenderPipelineId>> map;
};
EPIX_EXPORT struct SpecializedPrepassMaterialPipelineCache {
    std::unordered_map<render::view::RetainedViewEntity, SpecializedPrepassMaterialViewPipelineCache> map;
};
EPIX_EXPORT struct ViewKeyPrepassCache {
    std::unordered_map<render::view::RetainedViewEntity, MeshPipelineKey> keys;
};
EPIX_EXPORT struct ViewPrepassSpecializationTicks {
    std::unordered_map<render::view::RetainedViewEntity, ecs::Tick> ticks;
};

EPIX_EXPORT struct SpecializedShadowMaterialViewPipelineCache {
    render::sync_world::MainEntityHashMap<std::pair<ecs::Tick, render::CachedRenderPipelineId>> map;
};
EPIX_EXPORT struct SpecializedShadowMaterialPipelineCache {
    std::unordered_map<render::view::RetainedViewEntity, SpecializedShadowMaterialViewPipelineCache> map;
};
EPIX_EXPORT struct LightKeyCache {
    std::unordered_map<render::view::RetainedViewEntity, MeshPipelineKey> keys;
};
EPIX_EXPORT struct LightSpecializationTicks {
    std::unordered_map<render::view::RetainedViewEntity, ecs::Tick> ticks;
};
}  // namespace epix::pbr
