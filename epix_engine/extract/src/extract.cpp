#include <epix/extract.hpp>
#include <spdlog/spdlog.h>

#include <optional>
#include <queue>
#include <stdexcept>
#include <unordered_map>

namespace epix::extract {
namespace {
struct TargetLink {
    ecs::WorldId world;
    ecs::Entity target;
    static void on_remove(ecs::World&, ecs::HookContext);
};

struct SourceLink {
    ecs::WorldId world;
    ecs::Entity source;
    static void on_remove(ecs::World&, ecs::HookContext);
};

struct Change {
    ecs::Entity source;
    // Preserve the old peer across source clear, replacement and generation reuse.
    std::optional<ecs::Entity> old_target;
};

struct PendingRoutes {
    std::unordered_map<ecs::WorldId, std::queue<Change>> by_world;
};

struct Pairing {
    std::optional<ecs::WorldId> source_world;
    std::queue<std::pair<ecs::Entity, ecs::Entity>> detached;
};

void notify(ecs::World& source, ecs::WorldId world, Change change) {
    if (auto routes = source.get_resource_mut<PendingRoutes>()) {
        routes->get().by_world[world].push(change);
    }
}

std::optional<ecs::WorldId> route(const ecs::World& source, ecs::Entity entity) {
    return source.get_entity(entity).and_then([](const auto& row) { return row.template get<SyncToWorld>(); })
        .transform([](const auto& value) { return value.get().world(); });
}
std::optional<TargetLink> link_of(const ecs::World& source, ecs::Entity entity) {
    return source.get_entity(entity).and_then([](const auto& row) { return row.template get<TargetLink>(); })
        .transform([](const auto& value) { return value.get(); });
}

void TargetLink::on_remove(ecs::World& source, ecs::HookContext ctx) {
    const auto link = source.entity(ctx.entity).get<TargetLink>()->get();
    notify(source, link.world, {ctx.entity, link.target});
}
void SourceLink::on_remove(ecs::World& target, ecs::HookContext ctx) {
    const auto link = target.entity(ctx.entity).get<SourceLink>()->get();
    if (auto state = target.get_resource_mut<Pairing>()) state->get().detached.emplace(link.source, ctx.entity);
}
}  // namespace

void SyncToWorld::on_insert(ecs::World& source, ecs::HookContext ctx) {
    notify(source, *route(source, ctx.entity), {ctx.entity, std::nullopt});
}
void SyncToWorld::on_replace(ecs::World& source, ecs::HookContext ctx) {
    if (auto link = link_of(source, ctx.entity)) notify(source, link->world, {ctx.entity, link->target});
}

void detail::PairAccess::require_installed(const app::App& target) {
    if (!target.world().get_resource<Pairing>()) throw std::logic_error("add ExtractPlugin to the target app first");
}

bool detail::PairAccess::matches(const ecs::World& target, ecs::Entity entity, ecs::WorldId source_world,
                                 ecs::Entity source) noexcept {
    const auto link = target.get_entity(entity).and_then([](const auto& row) { return row.template get<SourceLink>(); });
    return link && link->get().world == source_world && link->get().source == source;
}

namespace {
void reconcile_detached(ecs::World& target, ecs::World& source) {
    // Reacquire ECS storage after structural edits/observers. A throwing
    // observer leaves the current item and all remaining items in the queue.
    auto queue = [&]() -> auto& { return target.resource_mut<Pairing>().detached; };
    for (auto n = queue().size(); n; --n) {
        const auto [entity, old] = queue().front();
        if (const auto link = link_of(source, entity); link && link->world == target.id() && link->target == old &&
            !detail::PairAccess::matches(target, old, source.id(), entity)) {
            source.entity_mut(entity).remove<TargetLink>();
            if (route(source, entity) == target.id()) notify(source, target.id(), {entity, std::nullopt});
        }
        queue().pop();
    }
}

bool synchronize(ecs::World& target, ecs::World& source) {
    auto& bound = target.resource_mut<Pairing>().source_world;
    if (bound && *bound != source.id()) {
        spdlog::error("[extract] Skipping extraction: target World {} is bound to source World {}, not World {}.",
                      target.id().get(), bound->get(), source.id().get());
        return false;
    }
    bound = source.id();
    if (!source.get_resource<PendingRoutes>()) {
        // Markers can predate plugin installation. Bootstrap once per source;
        // after this, structural hooks enqueue only affected entities/worlds.
        source.init_resource<PendingRoutes>();
        if (auto state = source.try_query<ecs::Item<ecs::Entity, const SyncToWorld&>>()) {
            auto& routes = source.resource_mut<PendingRoutes>();
            for (auto&& [entity, marker] : state->query(source).iter())
                routes.by_world[marker.world()].push({entity, std::nullopt});
        }
    }
    source.flush();
    reconcile_detached(target, source);
    const auto world = target.id();
    const auto pending = source.get_resource<PendingRoutes>();
    if (!pending || !pending->get().by_world.contains(world)) return true;
    auto queue = [&]() -> auto& { return source.resource_mut<PendingRoutes>().by_world.at(world); };
    for (auto n = queue().size(); n; --n) {
        const auto [entity, old] = queue().front();
        const auto current = link_of(source, entity);
        const bool here = route(source, entity) == world;
        const bool current_here = current && current->world == world;
        if (old && (!here || !current_here || current->target != *old) &&
            detail::PairAccess::matches(target, *old, source.id(), entity)) {
            target.entity_mut(*old).despawn();
        }
        if (here && !(current_here && detail::PairAccess::matches(target, current->target, source.id(), entity))) {
            const auto peer = target.spawn(SourceLink{source.id(), entity}).id();
            // If inserting the backlink throws, retry can reconcile this exact
            // peer before attempting another spawn (also for a moved source).
            queue().front().old_target = peer;
            if (auto row = source.get_entity_mut(entity)) {
                // Retargeting need not wait for the previous app. Its queued
                // notice retains its own peer, never the new destination's ID.
                row->insert(TargetLink{world, peer});
            } else if (detail::PairAccess::matches(target, peer, source.id(), entity)) {
                target.entity_mut(peer).despawn();
            }
        } else if (!here && current_here) {
            source.entity_mut(entity).remove<TargetLink>();
        }
        queue().pop();
    }
    if (queue().empty()) source.resource_mut<PendingRoutes>().by_world.erase(world);
    return true;
}

}  // namespace

void ExtractPlugin::attach(app::App& target) const {
    if (target.world().get_resource<Pairing>()) throw std::logic_error("extract plugin already installed");
    target.world_mut().insert_resource(Pairing{});
    target.add_schedule(ecs::Schedule(ExtractSchedule));
    target.set_extract_fn([](app::App& target, ecs::World& source) {
        auto has_pending_deferred = [&] {
            const auto schedules = target.get_resource<ecs::Schedules>();
            const auto schedule  = schedules ? schedules->get().get_schedule(ExtractSchedule) : std::nullopt;
            return schedule && schedule->get().needs_apply_deferred();
        };
        if (has_pending_deferred()) {
            spdlog::error(
                "[extract] Skipping extraction: apply_deferred() is required for the preceding ExtractSchedule run.");
            return;
        }
        if (!synchronize(target.world_mut(), source)) return;
        target.run_schedule(ExtractSchedule);
        if (!has_pending_deferred()) reconcile_detached(target.world_mut(), source);
    });
}
}  // namespace epix::extract

namespace epix::ecs {
auto WorldQuery<extract::TargetEntity>::init_state(World& world) -> State {
    return internal::world_registrator(world).register_component<extract::TargetLink>();
}
auto WorldQuery<extract::TargetEntity>::get_state(const Components& components) -> std::optional<State> {
    return components.get_id<extract::TargetLink>();
}
auto QueryData<extract::TargetEntity>::fetch(const Dense* column, Entity, TableRow row) -> Item {
    const auto& link = column->get_as<extract::TargetLink>(row)->get();
    return Item(link.world, link.target);
}
auto WorldQuery<extract::SourceEntity>::init_state(World& world) -> State {
    return internal::world_registrator(world).register_component<extract::SourceLink>();
}
auto WorldQuery<extract::SourceEntity>::get_state(const Components& components) -> std::optional<State> {
    return components.get_id<extract::SourceLink>();
}
auto QueryData<extract::SourceEntity>::fetch(const Dense* column, Entity, TableRow row) -> Item {
    const auto& link = column->get_as<extract::SourceLink>(row)->get();
    return Item(link.world, link.source);
}
}  // namespace epix::ecs
