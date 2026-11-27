#pragma once

#ifndef EPIX_CXX_MODULE
#include <epix/common.hpp>
#include <epix/ecs.hpp>
#endif

namespace epix::render {
struct EPIX_API RenderT {
    static ecs::Schedule render_schedule();
};
/** @brief Schedule sentinel for the render sub-app. Use `Render` to refer
 * to the render sub-app and its schedule. */
EPIX_EXPORT inline constexpr RenderT Render;

/** @brief Ordered stages of the Render schedule. Use ordinary system ordering
 * for dependencies within a stage. */
EPIX_EXPORT enum class RenderSystems {
    Begin,          ///< Reset frame state; deferred Extract commands have already applied.
    PrepareAssets,  ///< Prepare device assets before subsystems create render work.
    Create,         ///< Create or update inputs to view gathering.
    Gather,         ///< Gather view membership and install component types that must survive the frame.
    Queue,          ///< Build, sort and publish render work; queue pipelines and edit the graph.
    Prepare,        ///< Prepare GPU data and bindings; queued pipelines have been processed.
    Encode,         ///< Execute top-level graph nodes and submit; child nodes are requested explicitly.
    Cleanup,        ///< Finish frame work while temporary entities are still available.
};

}  // namespace epix::render
