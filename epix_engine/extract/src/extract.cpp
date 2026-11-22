#include <epix/extract.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdint>
#include <optional>
#include <queue>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace epix::extract {
namespace {
// Private, table-backed ECS components.
using LinkEntry = TargetEntities::value_type;
struct TargetLinks {
    explicit TargetLinks(LinkEntry first) : links(first) {}
    std::variant<LinkEntry, std::vector<LinkEntry>> links;

    std::span<const LinkEntry> entries() const noexcept {
        if (auto* one = std::get_if<LinkEntry>(&links)) return {one, 1};
        return std::get<std::vector<LinkEntry>>(links);
    }
    std::optional<ecs::Entity> get(ecs::WorldId world) const noexcept {
        for (const auto& [id, entity] : entries()) if (id == world) return entity;
        return std::nullopt;
    }
    void upsert(ecs::WorldId, ecs::Entity);
    // The caller removes the component itself for the last peer.
    void erase_one_of_many(LinkEntry peer) { std::erase(std::get<std::vector<LinkEntry>>(links), peer); }
    static void on_remove(ecs::World&, ecs::HookContext);
};

struct SourceLink {
    ecs::WorldId world;
    ecs::Entity source;
    std::uint32_t live_outputs = 0;
    bool queued = false;
    static void on_remove(ecs::World&, ecs::HookContext);
};

struct DetachedPair {
    ecs::Entity source;
    ecs::Entity target;
};

// Keep the failing notice at the front. Hooks may append more or move the ECS
// resource during a callback; process only the batch present at entry.
void drain_detached(auto queue, auto apply) {
    for (auto remaining = queue().size(); remaining != 0; --remaining) {
        const auto notice = queue().front();
        apply(notice);
        queue().pop();
    }
}

// Source-side events wait only for the affected target's next synchronization.
struct PendingSourceLinks {
    explicit PendingSourceLinks(ecs::WorldId first_target) : only_target(first_target) {}
    // Once a second world participates, an existing backlink no longer guarantees a pair.
    std::optional<ecs::WorldId> only_target;
    std::unordered_map<ecs::WorldId, std::queue<DetachedPair>> by_target;
};

struct Pairing {
    std::optional<ecs::WorldId> source_world;
    std::vector<detail::Discovery> discovery;
    std::queue<std::pair<ecs::WorldId, DetachedPair>> detached_targets;
    std::vector<ecs::Entity> zero_candidates;
    std::vector<ecs::Entity> candidates_scratch;
};

void enqueue_zero_candidate(Pairing& pairing, ecs::Entity entity, SourceLink& link) {
    if (!link.queued) {
        pairing.zero_candidates.push_back(entity);
        link.queued = true;
    }
}

std::optional<ecs::Entity> target_for(const ecs::World& source, ecs::Entity entity, ecs::WorldId target) {
    return source.get_entity(entity)
        .and_then([](const auto& ref) { return ref.template get<TargetLinks>(); })
        .and_then([target](const auto& links) { return links.get().get(target); });
}
}  // namespace

void TargetLinks::upsert(ecs::WorldId target, ecs::Entity entity) {
    if (auto* one = std::get_if<LinkEntry>(&links)) {
        if (one->first == target) one->second = entity;
        else links = std::vector<LinkEntry>{*one, {target, entity}};
        return;
    }
    auto& multiple = std::get<std::vector<LinkEntry>>(links);
    if (auto it = std::ranges::find(multiple, target, &LinkEntry::first); it != multiple.end()) {
        it->second = entity;
    } else {
        multiple.emplace_back(target, entity);
    }
}

void TargetLinks::on_remove(ecs::World& world, ecs::HookContext context) {
    const auto entries = world.entity(context.entity).get<TargetLinks>()->get().entries();
    auto& pending = world.resource_mut<PendingSourceLinks>();
    for (const auto& [target_world, target] : entries)
        pending.by_target[target_world].push({context.entity, target});
}

void SourceLink::on_remove(ecs::World& world, ecs::HookContext context) {
    const auto& link = world.entity(context.entity).get<SourceLink>()->get();
    if (auto state = world.get_resource_mut<Pairing>())
        state->get().detached_targets.emplace(link.world, DetachedPair{link.source, context.entity});
}

void detail::PairAccess::require_installed(const app::App& target) {
    if (!target.world().get_resource<Pairing>()) throw std::logic_error("add ExtractPlugin to the target app first");
}

void detail::PairAccess::register_component(app::App& target, Discovery entry) {
    require_installed(target);
    auto& pairing = target.world_mut().resource_mut<Pairing>();
    if (pairing.discovery.empty()) {
        target.add_systems(ExtractSchedule, ecs::into(RetireEmptyTargetsSystem{}));
    }
    pairing.discovery.push_back(std::move(entry));
}

std::shared_ptr<void> detail::PairAccess::discovery(const ecs::World& target, meta::type_index key) {
    const auto& entries = target.resource<Pairing>().discovery;
    const auto entry    = std::ranges::find(entries, key, &Discovery::key);
    if (entry == entries.end()) throw std::logic_error("component extraction discovery is not registered");
    return entry->slot;
}

void detail::PairAccess::note_publication(ecs::World& target_world, const Binding& binding, bool newly_published) {
    if (!newly_published) return;
    if (auto entity = target_world.get_entity_mut(binding.target)) {
        if (auto link = entity->get_mut<SourceLink>();
            link && link->get().world == binding.source_world && link->get().source == binding.source)
            ++link->get_mut().live_outputs;
    }
}

void detail::PairAccess::note_withdrawal(ecs::World& target_world, const Binding& binding) {
    if (auto entity = target_world.get_entity_mut(binding.target)) {
        auto link = entity->get_mut<SourceLink>();
        if (!link || link->get().world != binding.source_world || link->get().source != binding.source ||
            link->get().live_outputs == 0) return;
        if (--link->get_mut().live_outputs == 0)
            enqueue_zero_candidate(target_world.resource_mut<Pairing>(), binding.target, link->get_mut());
    }
}

void detail::PairAccess::retire_empty_targets(ecs::World& target_world) {
    for (;;) {
        const auto& candidates = target_world.resource<Pairing>().zero_candidates;
        if (candidates.empty()) return;
        const auto candidate = candidates.back();  // includes generation
        if (auto entity = target_world.get_entity_mut(candidate)) {
            if (auto link = entity->get_mut<SourceLink>()) {
                if (link->get().live_outputs == 0) entity->despawn();
                else link->get_mut().queued = false;
            }
        }
        // Do not consume this candidate until despawn (including observers) succeeds.
        auto& after = target_world.resource_mut<Pairing>().zero_candidates;
        if (!after.empty() && after.back() == candidate) after.pop_back();
    }
}

void detail::PairAccess::reconcile_detached(ecs::World& target, ecs::World& source) {
    const auto bound_source = target.resource<Pairing>().source_world;
    if (!bound_source || *bound_source != source.id()) return;
    const auto source_world = source.id();
    const auto target_world = target.id();
    auto queue = [&]() -> auto& { return target.resource_mut<Pairing>().detached_targets; };
    drain_detached(queue, [&](const auto& notice) {
        const auto& [peer_world, pair] = notice;
        if (peer_world != source_world || matches(target, pair.target, source_world, pair.source)) {
            return;
        }
        if (auto source_entity = source.get_entity_mut(pair.source)) {
            if (auto links = source_entity->get_mut<TargetLinks>();
                links && links->get().get(target_world) == pair.target) {
                // Keep the last entry intact until remove (including its observers) succeeds.
                if (links->get().entries().size() == 1) source_entity->remove<TargetLinks>();
                else links->get_mut().erase_one_of_many({target_world, pair.target});
            }
        }
    });
}

bool detail::PairAccess::matches(const ecs::World& target, ecs::Entity entity, ecs::WorldId source_world,
                                 ecs::Entity source) noexcept {
    const auto marker = target.get_entity(entity).and_then([](const auto& ref) {
        return ref.template get<SourceLink>();
    });
    return marker && marker->get().world == source_world && marker->get().source == source;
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
    if (target.resource<Pairing>().discovery.empty()) return true;  // Resource-only extraction has no entity pairs.
    // Installing the queue can itself trigger structural edits. Flush before
    // validating discovery inputs, without applying ExtractSchedule's buffers.
    source.resource_or_emplace<PendingSourceLinks>(target_world);
    source.flush();

    // A remove notification precedes the structural change. Recheck both ends in case it was interrupted.
    auto& pending = source.resource_mut<PendingSourceLinks>();
    if (pending.only_target != target_world) pending.only_target.reset();
    if (pending.by_target.contains(target_world)) {
        auto queue = [&]() -> auto& { return source.resource_mut<PendingSourceLinks>().by_target.at(target_world); };
        drain_detached(queue, [&](const DetachedPair& pair) {
            if (target_for(source, pair.source, target_world) != pair.target &&
                matches(target, pair.target, source_world, pair.source)) {
                target.entity_mut(pair.target).despawn();
            }
        });
        if (queue().empty()) source.resource_mut<PendingSourceLinks>().by_target.erase(target_world);
    }

    reconcile_detached(target, source);

    auto& candidates = target.resource_mut<Pairing>().candidates_scratch;
    candidates.clear();
    const bool single_target = source.resource<PendingSourceLinks>().only_target == target_world;
    for (const auto& entry : target.resource<Pairing>().discovery) {
        entry.collect(entry.slot.get(), target, source, single_target, candidates);
    }
    // No query borrows remain. Multiple component traits can have requested
    // the same source entity, but they all get the same target identity.
    std::ranges::sort(candidates);
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
    for (const auto entity : candidates) {
        const auto local = source.get_entity(entity);
        if (!local) continue;
        if (auto links = local->get<TargetLinks>()) {
            auto peer = links->get().get(target_world);
            if (peer && matches(target, *peer, source_world, entity)) continue;
        }
        const auto created = target.spawn(SourceLink{.world = source_world, .source = entity, .queued = true}).id();
        target.resource_mut<Pairing>().zero_candidates.push_back(created);
        if (auto current = source.get_entity_mut(entity)) {
            if (auto links = current->get_mut<TargetLinks>()) {
                links->get_mut().upsert(target_world, created);
            } else {
                current->insert(TargetLinks({target_world, created}));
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
        if (!detail::PairAccess::synchronize(target.world_mut(), source)) return;
        target.run_schedule(ExtractSchedule);
        if (!has_pending_deferred()) detail::PairAccess::reconcile_detached(target.world_mut(), source);
    });
}
}  // namespace epix::extract

namespace epix::ecs {
auto WorldQuery<extract::TargetEntities>::init_state(World& world) -> State {
    return internal::world_registrator(world).register_component<extract::TargetLinks>();
}
auto WorldQuery<extract::TargetEntities>::get_state(const Components& components) -> std::optional<State> {
    return components.get_id<extract::TargetLinks>();
}
auto QueryData<extract::TargetEntities>::fetch(const Dense* column, Entity, TableRow row) -> Item {
    return Item(column->get_as<extract::TargetLinks>(row)->get().entries());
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
