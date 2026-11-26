#pragma once

#include <epix/render/manual_texture_view.hpp>
#include <epix/render/view.hpp>
#include <epix/render/view_target.hpp>
#include <epix/render/window.hpp>

namespace epix::render::detail {
void install_camera_extractors(app::App& target);
void install_view_gather(app::App& target);
void install_camera_driver(app::App& target);

struct CameraGraphStatus {
    bool failed = false;
};
}  // namespace epix::render::detail

namespace epix::render::view::detail {
void install_view_targets(app::App& target);
void install_view_uniforms(app::App& main, app::App& target);

// Registered by the window plugin immediately after surface acquisition.
void prepare_view_attachments(ecs::Res<window::ExtractedWindows> windows,
                              ecs::Res<texture::ManualTextureViews> manual,
                              ecs::Query<const camera::ExtractedCamera&, ecs::With<ExtractedView>> cameras,
                              ecs::ResMut<ViewTargetAttachments> outputs);
}  // namespace epix::render::view::detail
