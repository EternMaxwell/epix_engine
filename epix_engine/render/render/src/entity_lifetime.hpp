#pragma once

#include <epix/app.hpp>

namespace epix::render::detail {
struct RenderEntityLifetimePlugin {
    void attach(app::App& main) const;
};
}  // namespace epix::render::detail
