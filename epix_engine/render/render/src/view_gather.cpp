#include <algorithm>
#include <epix/render/schedule.hpp>
#include <epix/render/views.hpp>
#include <unordered_set>

#include "camera_systems.hpp"

namespace epix::render {
namespace {
using namespace ecs;
using Layers     = ::epix::camera::RenderLayers;
using CameraView = With<camera::ExtractedCamera, view::ExtractedView>;
using Views      = Query<Item<Entity, Opt<const Layers&>, Has<ViewEntities>>, CameraView>;
using Sources    = Query<Item<Entity, Opt<Ref<Layers>>, Opt<Ref<InViews>>>, Without<IsResource>>;
struct ViewMembershipScratch {
    using ViewMasks = std::vector<std::pair<Entity, Layers>>;

    ViewMasks previous;
    ViewMasks active;
    std::vector<Entity> wanted;
    std::unordered_set<Entity> lost_layers;
};

void gather_views(Commands commands,
                  Local<ViewMembershipScratch> scratch,
                  Views views,
                  Sources sources,
                  RemovedComponents<Layers> removed_layers) {
    const auto& defaults = ::epix::camera::DEFAULT_LAYERS;
    auto& active         = scratch->active;
    auto& previous       = scratch->previous;
    active.clear();
    for (auto&& [id, layers, has_members] : views.iter()) {
        active.emplace_back(id, layers ? layers->get() : defaults);
        if (!has_members) commands.entity(id).insert_if_new(ViewEntities{});
    }
    auto by_id = [](const auto& input) { return input.first; };
    std::ranges::sort(active, {}, by_id);
    const bool views_changed = active != previous;
    if (views_changed) {
        for (auto& [id, _] : previous) {
            if (!std::ranges::binary_search(active, id, {}, by_id)) commands.entity(id).remove<ViewEntities>();
        }
    }
    auto& lost_layers = scratch->lost_layers;
    lost_layers.clear();
    for (auto id : removed_layers.read()) lost_layers.insert(id);
    const bool layers_removed = !lost_layers.empty();
    // Visit each render row once; stable rows need no per-view intersection tests.
    auto& wanted = scratch->wanted;
    for (auto&& [id, layers, membership] : sources.iter()) {
        if (!views_changed && membership && !membership->is_added() && !membership->is_modified() &&
            !(layers && (layers->is_added() || layers->is_modified())) &&
            !(layers_removed && lost_layers.contains(id)))
            continue;
        const auto& mask = layers ? layers->get() : defaults;
        wanted.clear();
        for (const auto& [view, view_layers] : active)
            if (mask.intersects(view_layers)) wanted.push_back(view);
        if (!membership || !std::ranges::equal(wanted, membership->get().views()))
            commands.entity(id).insert(InViews{wanted});
    }
    previous.swap(active);
}
}  // namespace

void detail::install_view_gather(app::App& target) {
    target.add_systems(Render, into(gather_views).in_set(RenderSystems::Gather));
}
}  // namespace epix::render
