#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <epix/extract.hpp>
#include <epix/render/schedule.hpp>
#include <format>
#include <tuple>
#include <unordered_map>

#include "camera_systems.hpp"

using namespace epix::ecs;

namespace epix::render {
namespace {
// Resolve manual views after the general CPU camera update; the renderer owns their native views.
void update_manual_texture_view_cameras(
    Query<Item<Mut<::epix::camera::Camera>, Mut<::epix::camera::Projection>, const ::epix::camera::RenderTarget&>>
        cameras,
    Res<texture::ManualTextureViews> manual_texture_views) {
    for (auto&& [camera, projection, target] : cameras.iter()) {
        const auto* handle = std::get_if<::epix::camera::ManualTextureViewHandle>(&target);
        if (!handle) continue;
        const auto view_it = manual_texture_views->find(::epix::camera::ManualTextureViewHandle{handle->id});
        if (view_it == manual_texture_views->end()) continue;

        // Bevy's NormalizedRenderTarget::TextureView reports changed on every
        // camera pass: the caller owns this view and may replace it without a
        // component or asset event.
        auto& camera_mut             = camera.get_mut();
        const glm::uvec2 target_size = view_it->second.size;
        if (camera_mut.viewport) camera_mut.viewport->clamp_to_size(target_size);
        const auto viewport_size = camera_mut.viewport.transform(
            [](const ::epix::camera::Viewport& viewport) { return viewport.physical_size; });
        camera_mut.computed.target_info  = ::epix::camera::RenderTargetInfo{target_size, 1.0f};
        const glm::uvec2 projection_size = viewport_size.value_or(target_size);
        if (projection_size.x != 0 && projection_size.y != 0) {
            projection.get_mut().update(static_cast<float>(projection_size.x), static_cast<float>(projection_size.y));
            camera_mut.computed.clip_from_view =
                camera_mut.sub_camera_view ? projection.get().get_clip_from_view_for_sub(*camera_mut.sub_camera_view)
                                           : projection.get().get_clip_from_view();
        }
        if (camera_mut.computed.old_viewport_size != viewport_size)
            camera_mut.computed.old_viewport_size = viewport_size;
        if (camera_mut.computed.old_sub_camera_view != camera_mut.sub_camera_view)
            camera_mut.computed.old_sub_camera_view = camera_mut.sub_camera_view;
    }
}

using TargetId = ::epix::camera::RenderTargetId;

struct CameraOrder {
    Entity entity;
    std::ptrdiff_t order;
    std::optional<TargetId> target;
    std::size_t current_index;
    bool hdr;

    auto key() const noexcept {
        const auto id = target.value_or(TargetId{});
        return std::tuple{order, target.has_value(), id.kind, id.value, id.scale_factor_bits};
    }
};

void sort_cameras(ResMut<camera::SortedCameras> sorted_cameras,
                  Local<std::vector<CameraOrder>> order,
                  Query<Item<Entity, Mut<camera::ExtractedCamera>>, With<view::ExtractedView>> cameras) {
    order->clear();
    for (auto&& [entity, camera] : cameras.iter()) {
        const auto& value = camera.get();
        order->push_back({entity, value.order,
                          value.target.transform([](const auto& target) { return target.identity(); }),
                          value.sorted_camera_index_for_target, value.hdr});
    }
    // Keep extraction order for equal (order, target) keys, as in Bevy.
    std::ranges::stable_sort(*order, {}, &CameraOrder::key);
    auto& sorted = sorted_cameras->cameras;
    sorted.clear();
    sorted.reserve(order->size());

    // Camera indices are per target and HDR mode; equal (order, target) pairs are still ambiguous.
    std::unordered_map<TargetId, std::array<std::size_t, 2>, ::epix::camera::RenderTargetIdHash> counts;
    std::optional<std::pair<std::ptrdiff_t, TargetId>> previous;
    bool reported = false;
    std::string ambiguities;
    for (const auto& camera : *order) {
        sorted.push_back(camera.entity);
        std::size_t index = 0;
        if (camera.target) {
            const auto entry = std::pair{camera.order, *camera.target};
            if (!previous || *previous != entry) {
                previous = entry;
                reported = false;
            } else if (!reported) {
                if (!ambiguities.empty()) ambiguities += ", ";
                ambiguities += std::format("({}, {}:{})", camera.order, camera.target->kind, camera.target->value);
                reported = true;
            }
            index = counts[*camera.target][camera.hdr]++;
        }
        if (camera.current_index != index) {
            auto row = cameras.get(camera.entity);
            std::get<1>(*row)->sorted_camera_index_for_target = index;
        }
    }
    if (!ambiguities.empty()) {
        spdlog::warn(
            "Cameras share an order and render target: [{}]. Assign distinct orders to cameras "
            "writing to the same target.",
            ambiguities);
    }
}
}  // namespace

void camera::CameraPlugin::attach(app::App& main) const {
    auto& target = main.sub_app_mut(Render);
    // Keep render-facing camera requirements separate from the CPU projection and visibility plugins.
    main.world_mut().init_resource<texture::ManualTextureViews>();
    main.world_mut().init_resource<::epix::camera::ClearColor>();
    main.world_mut().register_required_components_with<::epix::camera::Camera>([] { return view::Msaa::Sample4; });
    main.world_mut().register_required_components<::epix::camera::Camera3d, ::epix::camera::Exposure>();
    main.world_mut().register_required_components_with<::epix::camera::Camera>(
        [id = target.world().id()] { return extract::SyncToWorld{id}; });
    target.world_mut().init_resource<camera::SortedCameras>();
    // These named sets may be empty in a render-only harness. PostStartup has no frustum pass.
    constexpr auto update = ::epix::camera::CameraUpdateSystems::CameraUpdateSystem;
    constexpr auto frusta = ::epix::camera::VisibilitySystems::UpdateFrusta;
    main.configure_sets(app::PostStartup, sets(update));
    main.configure_sets(app::PostUpdate, sets(update, frusta));
    main.add_systems(app::PostStartup, into(update_manual_texture_view_cameras).after(update));
    main.add_systems(app::PostUpdate, into(update_manual_texture_view_cameras).after(update).before(frusta));
    detail::install_camera_extractors(target);
    target.add_systems(Render, into(sort_cameras).in_set(RenderSystems::Gather));
    detail::install_view_gather(target);
}
}  // namespace epix::render
