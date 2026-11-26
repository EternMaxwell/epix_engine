#pragma once

#ifndef EPIX_CXX_MODULE
#include <epix/common.hpp>
#endif

namespace epix::render {
/** Keep a Render-world entity across frames. Component types present at CaptureRetained
 * are kept if still present at PostCleanup. Types attached later last only this frame.
 * Render marks extracted peers automatically. Resource entities have their own lifetime. */
EPIX_EXPORT struct RetainedRenderEntity {};
}  // namespace epix::render
