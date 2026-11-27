#pragma once

namespace epix::render::detail {
struct FrameExecution {
    bool needs_retirement = false;
    bool graph_failed     = false;
};
}  // namespace epix::render::detail
