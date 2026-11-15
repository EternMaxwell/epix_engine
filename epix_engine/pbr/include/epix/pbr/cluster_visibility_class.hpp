#pragma once

#ifndef EPIX_CXX_MODULE
#include <epix/common.hpp>
#endif

namespace epix::pbr {
/** @brief Shared visibility class for point, spot and directional lights and
 * clustered decals (Bevy `bevy_light::cluster::ClusterVisibilityClass`). */
EPIX_EXPORT struct ClusterVisibilityClass {};
}  // namespace epix::pbr
