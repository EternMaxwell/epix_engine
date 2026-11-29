#pragma once

#ifndef EPIX_CXX_MODULE
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <epix/common.hpp>
#include <epix/ecs.hpp>
#include <functional>
#include <unordered_map>
#include <utility>
#endif

#include <epix/render/pipeline_server.hpp>

namespace epix::render {

/** @brief Native specialization keys require Clone, Eq and Hash; neither
 * default construction nor nonthrowing user operations are required. */
EPIX_EXPORT template <typename K>
concept PipelineSpecializationKey = std::copy_constructible<K> && std::equality_comparable<K> &&
    requires(const K& key) {
        { std::hash<K>{}(key) } -> std::convertible_to<std::size_t>;
    };
/**
 * @brief Trait specialization pattern for render pipelines that can be
 * specialized by key (Bevy `SpecializedRenderPipeline`). A pipeline exposes
 * `Key` and an instance `specialize` function returning a
 * `RenderPipelineDescriptor`.
 */
EPIX_EXPORT template <typename S>
concept SpecializedRenderPipeline = requires(const S& pipeline, typename S::Key key) {
    requires PipelineSpecializationKey<typename S::Key>;
    { pipeline.specialize(key) } -> std::same_as<RenderPipelineDescriptor>;
};

/**
 * @brief Cache of specialized render pipelines keyed by `Key` (Bevy
 * `SpecializedRenderPipelines<S>`).
 */
EPIX_EXPORT template <typename S>
    requires SpecializedRenderPipeline<S>
struct SpecializedRenderPipelines {
    /** @brief Cached pipeline ids keyed by specialization key. */
    std::unordered_map<typename S::Key, CachedRenderPipelineId> cache;

    /** @brief Get the cached pipeline for `key`, queueing a new pipeline if absent. */
    CachedRenderPipelineId specialize(const PipelineServer& server,
                                      const S& specialized_pipeline,
                                      typename S::Key key) {
        if (auto it = cache.find(key); it != cache.end()) {
            return it->second;
        }
        CachedRenderPipelineId id = server.queue_render_pipeline(specialized_pipeline.specialize(key));
        cache.emplace(std::move(key), id);
        return id;
    }
};

/**
 * @brief Trait specialization pattern for compute pipelines (Bevy
 * `SpecializedComputePipeline`). A pipeline exposes `Key` and an instance
 * `specialize` function returning a `ComputePipelineDescriptor`.
 */
EPIX_EXPORT template <typename S>
concept SpecializedComputePipeline = requires(const S& pipeline, typename S::Key key) {
    requires PipelineSpecializationKey<typename S::Key>;
    { pipeline.specialize(key) } -> std::same_as<ComputePipelineDescriptor>;
};

/**
 * @brief Cache of specialized compute pipelines keyed by `Key` (Bevy
 * `SpecializedComputePipelines<S>`).
 */
EPIX_EXPORT template <typename S>
    requires SpecializedComputePipeline<S>
struct SpecializedComputePipelines {
    /** @brief Cached pipeline ids keyed by specialization key. */
    std::unordered_map<typename S::Key, CachedComputePipelineId> cache;

    CachedComputePipelineId specialize(const PipelineServer& server,
                                       const S& specialized_pipeline,
                                       typename S::Key key) {
        if (auto it = cache.find(key); it != cache.end()) {
            return it->second;
        }
        CachedComputePipelineId id = server.queue_compute_pipeline(specialized_pipeline.specialize(key));
        cache.emplace(std::move(key), id);
        return id;
    }
};

}  // namespace epix::render
