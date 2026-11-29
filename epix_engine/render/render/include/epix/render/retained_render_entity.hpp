#pragma once

#ifndef EPIX_CXX_MODULE
#include <epix/common.hpp>
#endif

namespace epix::render {
/** Keep a Render-world entity across frames. Render marks extracted peers automatically.
 * Resource entities have their own lifetime. */
EPIX_EXPORT struct RetainedRenderEntity {};
}  // namespace epix::render
