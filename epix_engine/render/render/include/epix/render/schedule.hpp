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

// Independent subsystems publish ordinary components/resources in these sets.
EPIX_EXPORT enum class RenderSystems {
    ApplyExtractCommands,
    Begin,
    PrepareAssets,
    Create,
    Gather,
    CaptureRetained,
    Bake,
    Edit,
    Declare,
    Allocate,
    Prepare,
    Encode,
    Cleanup,
    PostCleanup,
};

/** @brief Ordered sub-sets inside `RenderSystems::Declare`. */
EPIX_EXPORT enum class DeclareSystems {
    InstallPipelines,
    KnownBindings,
    RefreshDrawers,
    VisitGraph,
};

}  // namespace epix::render
