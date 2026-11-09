#pragma once

#ifndef EPIX_CXX_MODULE
#include <epix/ecs.hpp>
#endif

namespace epix::pbr::detail {
void register_shared_pbr_shaders(ecs::World& world);
}
