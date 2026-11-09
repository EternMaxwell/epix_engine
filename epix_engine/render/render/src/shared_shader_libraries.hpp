#pragma once

#ifndef EPIX_CXX_MODULE
#include <epix/ecs.hpp>
#endif

namespace epix::render::detail {
void register_color_and_bindless_shaders(ecs::World& world);
}
