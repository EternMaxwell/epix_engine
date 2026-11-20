#include <epix/extract.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <unordered_map>

namespace epix::extract {
namespace {
struct DetachedPair {
    ecs::Entity source;
    ecs::Entity target;
};

// Source-side events wait only for the affected target's next synchronization.
struct PendingSourceLinks {
    std::unordered_map<ecs::WorldId, std::vector<DetachedPair>> by_target;
};

struct Pairing {
    std::optional<ecs::WorldId> source_world;
    std::vector<detail::Discovery> discovery;
    std::vector<std::pair<ecs::WorldId, DetachedPair>> detached_targets;
};

std::optional<ecs::Entity> target_for(const ecs::World& source, ecs::Entity entity, ecs::WorldId target) {
    return source.get_entity(entity)
        .and_then([](const auto& ref) { return ref.template get<TargetEntities>(); })
        .and_then([target](const auto& links) { return links.get().get(target); });
}
}  // namespace

std::optional<ecs::Entity> TargetEntities::get(ecs::WorldId target) const noexcept {
    const auto entry = std::ranges::find(entries_, target, &std::pair<ecs::WorldId, ecs::Entity>::first);
    if (entry != entries_.end()) return entry->second;
    return std::nullopt;
}

void TargetEntities::on_replace(ecs::World& world, ecs::HookContext context) {
    const auto links = world.entity(context.entity).get<TargetEntities>();
    if (auto pending = world.get_resource_mut<PendingSourceLinks>(); links && pending) {
        for (const auto& [target_world, target] : links->get().entries()) {
            pending->get().by_target[target_world].push_back({context.entity, target});
        }
    }
}

void SourceEntity::on_replace(ecs::World& world, ecs::HookContext context) {
    const auto marker = world.entity(context.entity).get<SourceEntity>();
    if (auto state = world.get_resource_mut<Pairing>(); marker && state) {
        state->get().detached_targets.emplace_back(marker->get().world(),
                                                    DetachedPair{marker->get().id(), context.entity});
    }
}

void detail::PairAccess::require_installed(const app::App& target) {
    if (!target.world().get_resource<Pairing>()) throw std::logic_error("add ExtractPlugin to the target app first");
}

void detail::PairAccess::add_discovery(app::App& target, Discovery entry) {
    target.world_mut().resource_mut<Pairing>().discovery.push_back(std::move(entry));
}

std::shared_ptr<void> detail::PairAccess::discovery(const ecs::World& target, meta::type_index key) {
    const auto& entries = target.resource<Pairing>().discovery;
    const auto entry = std::ranges::find(entries, key, &Discovery::key);
    if (entry == entries.end()) throw std::logic_error("component extraction discovery is not registered");
    return entry->slot;
}

bool detail::PairAccess::matches(const ecs::World& target, ecs::Entity entity, ecs::WorldId source_world,
                                 ecs::Entity source) noexcept {
    const auto marker = target.get_entity(entity).and_then([](const auto& ref) {
        return ref.template get<SourceEntity>();
    });
    return marker && marker->get().world() == source_world && marker->get().id() == source;
}

bool detail::PairAccess::synchronize(ecs::World& target, ecs::World& source) {
    const auto source_world = source.id();
    const auto target_world = target.id();
    const auto bound_source = target.resource<Pairing>().source_world;
    if (bound_source && *bound_source != source_world) {
        spdlog::error("[extract] Skipping extraction: target World {} is bound to source World {}, not World {}.",
                      target_world.get(), bound_source->get(), source_world.get());
        return false;
    }
    if (!bound_source) target.resource_mut<Pairing>().source_world = source_world;
    if (!target.resource<Pairing>().discovery.empty()) {
        // Installing the source-side queue or inserting a backlink can flush
        // the World's own queue. Do that before validating discovery inputs
        // so an already-queued edit cannot invalidate a candidate afterward.
        // This does not publish buffers owned by ExtractSchedule systems.
        if (!source.get_resource<PendingSourceLinks>()) source.insert_resource(PendingSourceLinks{});
        source.flush();
    }

    // Process only this pair of worlds. A replacement hook sees the old value;
    // an unchanged reciprocal link in the final value is still valid.
    std::vector<DetachedPair> detached_sources;
    if (auto pending = source.get_resource_mut<PendingSourceLinks>()) {
        auto& by_target = pending->get().by_target;
        if (auto entry = by_target.find(target_world); entry != by_target.end()) {
            detached_sources = std::move(entry->second);
            by_target.erase(entry);
        }
    }
    for (const auto& pair : detached_sources) {
        if (target_for(source, pair.source, target_world) != pair.target &&
            matches(target, pair.target, source_world, pair.source)) {
            target.entity_mut(pair.target).despawn();
        }
    }

    auto detached_targets = std::exchange(target.resource_mut<Pairing>().detached_targets, {});
    for (const auto& [peer_world, pair] : detached_targets) {
        if (peer_world != source_world || matches(target, pair.target, source_world, pair.source) ||
            target_for(source, pair.source, target_world) != pair.target) {
            continue;
        }
        auto links = source.entity_mut(pair.source).get_mut<TargetEntities>();
        std::erase(links->get_mut().entries_, std::pair{target_world, pair.target});
    }

    std::vector<ecs::Entity> candidates;
    for (const auto& entry : target.resource<Pairing>().discovery) {
        entry.collect(entry.slot.get(), target, source, candidates);
    }
    // No query borrows remain. Multiple component traits can have requested
    // the same source entity, but they all get the same target identity.
    std::ranges::sort(candidates);
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
    for (const auto entity : candidates) {
        if (!source.get_entity(entity)) continue;
        const auto peer = target_for(source, entity, target_world);
        if (peer && matches(target, *peer, source_world, entity)) continue;
        const auto created = target.spawn(SourceEntity{source_world, entity}).id();
        if (auto local = source.get_entity_mut(entity)) {
            if (auto links = local->get_mut<TargetEntities>()) {
                auto& entries = links->get_mut().entries_;
                const auto entry = std::ranges::find(entries, target_world,
                                                      &std::pair<ecs::WorldId, ecs::Entity>::first);
                if (entry == entries.end()) entries.emplace_back(target_world, created);
                else entry->second = created;
            } else {
                TargetEntities initial;
                initial.entries_.emplace_back(target_world, created);
                local->insert(std::move(initial));
            }
        } else if (matches(target, created, source_world, entity)) {
            target.entity_mut(created).despawn();
        }
    }
    return true;
}

void ExtractPlugin::attach(app::App& target) const {
    if (target.world().get_resource<Pairing>()) throw std::logic_error("extract plugin already installed");
    target.world_mut().insert_resource(Pairing{});
    target.add_schedule(ecs::Schedule(ExtractSchedule));
    target.set_extract_fn([](app::App& target, ecs::World& source) {
        const auto schedules = target.get_resource<ecs::Schedules>();
        if (schedules) {
            const auto schedule = schedules->get().get_schedule(ExtractSchedule);
            if (schedule && schedule->get().needs_apply_deferred()) {
                spdlog::error("[extract] Skipping extraction: apply_deferred() is required for the preceding ExtractSchedule run.");
                return;
            }
        }
        if (!detail::PairAccess::synchronize(target.world_mut(), source)) return;
        target.run_schedule(ExtractSchedule);
    });
}
}  // namespace epix::extract
