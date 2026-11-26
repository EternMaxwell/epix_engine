#include <algorithm>
#include <epix/render/schedule.hpp>
#include <epix/render/views.hpp>
#include <unordered_set>

#include "camera_systems.hpp"

namespace epix::render {
struct detail::ViewMembers {
    std::unordered_set<ecs::Entity> ids;
    static void on_remove(ecs::World& world, ecs::HookContext ctx);
    static void reconcile(ecs::World& world, ecs::Entity owner, std::span<const ecs::Entity> previous);

    static bool try_attach(ecs::EntityWorldMut& view, ecs::Entity owner) {
        auto members = view.get_mut<ViewMembers>();
        if (!members) return false;
        if (members->bypass_change_detection().ids.insert(owner).second) members->get_mut();
        return true;
    }
};

InViews::InViews(std::vector<ecs::Entity> views) : ids_(std::move(views)) {
    std::ranges::sort(ids_);
    const auto duplicates = std::ranges::unique(ids_);
    ids_.erase(duplicates.begin(), duplicates.end());
}

bool InViews::contains(ecs::Entity view) const { return std::ranges::binary_search(ids_, view); }

void InViews::on_add(ecs::World& world, ecs::HookContext ctx) {
    if (world.entity(ctx.entity).get<InViews>()->get().ids_.empty()) return;
    world.command_queue().push([owner = ctx.entity](ecs::World& world) {
        detail::ViewMembers::reconcile(world, owner, {});
    });
}

void InViews::on_replace(ecs::World& world, ecs::HookContext ctx) {
    auto previous = world.entity(ctx.entity).get<InViews>()->get().ids_;
    world.command_queue().push([owner = ctx.entity, previous = std::move(previous)](ecs::World& world) {
        detail::ViewMembers::reconcile(world, owner, previous);
    });
}

void detail::ViewMembers::reconcile(ecs::World& world, ecs::Entity owner, std::span<const ecs::Entity> previous) {
    auto endpoint = world.get_entity_mut(owner);
    auto forward  = endpoint ? endpoint->get_mut<InViews>() : std::nullopt;
    std::span<const ecs::Entity> current;
    if (forward) {
        auto& ids = forward->bypass_change_detection().ids_;
        // Only touch existing components while borrowing ids. A structural
        // insert can move the row or run an observer, so queue it separately.
        const auto removed = std::erase_if(ids, [&](ecs::Entity view) {
            auto peer = world.get_entity_mut(view);
            if (!peer) return true;
            if (!try_attach(*peer, owner)) {
                world.command_queue().push([owner, view](ecs::World& world) {
                    const auto row = world.get_entity(owner);
                    const auto link = row ? row->get<InViews>() : std::nullopt;
                    if (!link || !link->get().contains(view)) return;
                    auto peer = world.get_entity_mut(view);
                    if (peer && !try_attach(*peer, owner)) peer->insert(ViewMembers{{owner}});
                });
            }
            return false;
        });
        if (removed) forward->get_mut();  // Mark the pruned InViews as changed.
        current = ids;
    }

    for (const auto view : previous) {
        if (std::ranges::binary_search(current, view)) continue;
        if (auto peer = world.get_entity_mut(view)) {
            auto members = peer->get_mut<ViewMembers>();
            if (members && members->bypass_change_detection().ids.erase(owner)) members->get_mut();
        }
    }
}

void detail::ViewMembers::on_remove(ecs::World& world, ecs::HookContext ctx) {
    const auto& members = world.entity(ctx.entity).get<ViewMembers>()->get();
    // Only the forward component's value changes; no entity moves archetype.
    for (const auto owner : members.ids) {
        auto row = world.get_entity_mut(owner);
        if (!row) continue;
        if (auto forward = row->get_mut<InViews>()) {
            const auto& ids = forward->get().ids_;
            const auto pos  = std::ranges::lower_bound(ids, ctx.entity);
            if (pos != ids.end() && *pos == ctx.entity) forward->get_mut().ids_.erase(pos);
        }
    }
}

namespace {
using namespace ecs;
using Layers     = ::epix::camera::RenderLayers;
using CameraView = With<camera::ExtractedCamera, view::ExtractedView>;
using Views      = Query<Item<Entity, Opt<const Layers&>, Has<detail::ViewMembers>>, CameraView>;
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
        if (!has_members) commands.entity(id).insert_if_new(detail::ViewMembers{});
    }
    auto by_id = [](const auto& input) { return input.first; };
    std::ranges::sort(active, {}, by_id);
    const bool views_changed = active != previous;
    auto& lost_layers = scratch->lost_layers;
    lost_layers.clear();
    if (views_changed) {
        for (const auto& [id, _] : previous) {
            if (!std::ranges::binary_search(active, id, {}, by_id)) commands.entity(id).remove<detail::ViewMembers>();
        }
        // Every row will be checked, so only advance the removal reader.
        removed_layers.clear();
    } else {
        for (auto id : removed_layers.read()) lost_layers.insert(id);
    }
    const bool layers_removed = !lost_layers.empty();
    // Visit each render row once; stable rows need no per-view intersection tests.
    auto& wanted = scratch->wanted;
    for (auto&& [id, layers, membership] : sources.iter()) {
        if (!views_changed && membership && !membership->is_added() && !membership->is_modified()) {
            const bool layers_changed = layers ? layers->is_added() || layers->is_modified()
                                               : layers_removed && lost_layers.contains(id);
            if (!layers_changed) continue;
        }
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

namespace epix::ecs {
auto WorldQuery<render::ViewEntities>::init_state(World& world) -> State {
    return internal::world_registrator(world).register_component<render::detail::ViewMembers>();
}

auto WorldQuery<render::ViewEntities>::get_state(const Components& components) -> std::optional<State> {
    return components.get_id<render::detail::ViewMembers>();
}

auto QueryData<render::ViewEntities>::fetch(const Dense* column, Entity, TableRow row) -> Item {
    return Item(column->get_as<render::detail::ViewMembers>(row)->get().ids);
}
}  // namespace epix::ecs
