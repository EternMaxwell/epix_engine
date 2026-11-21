#include <epix/extract.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace epix::extract {
namespace {
struct DetachedPair {
    ecs::Entity source;
    ecs::Entity target;
};

// Source-side events wait only for the affected target's next synchronization.
struct PendingSourceLinks {
    std::unordered_map<ecs::WorldId, std::vector<DetachedPair>> by_target;
    std::vector<ecs::WorldId> known_targets;
};

struct Pairing {
    std::optional<ecs::WorldId> source_world;
    std::vector<detail::Discovery> discovery;
    std::vector<std::pair<ecs::WorldId, DetachedPair>> detached_targets;
    std::vector<std::uint32_t> live_outputs;
    std::vector<detail::Binding> zero_candidates;
    utils::bit_vector zero_queued;
    std::vector<ecs::Entity> candidates_scratch;
    bool retire_installed = false;
};

std::optional<ecs::Entity> target_for(const ecs::World& source, ecs::Entity entity, ecs::WorldId target) {
    return source.get_entity(entity)
        .and_then([](const auto& ref) { return ref.template get<TargetEntities>(); })
        .and_then([target](const auto& links) { return links.get().get(target); });
}
}  // namespace

std::optional<ecs::Entity> TargetEntities::get(ecs::WorldId target) const noexcept {
    if (has_inline_) return inline_.first == target ? std::optional{inline_.second} : std::nullopt;
    const auto it = std::ranges::find(overflow_, target, &value_type::first);
    return it != overflow_.end() ? std::optional{it->second} : std::nullopt;
}

void TargetEntities::upsert(ecs::WorldId target, ecs::Entity entity) {
    if (!overflow_.empty()) {
        if (auto it = std::ranges::find(overflow_, target, &value_type::first); it != overflow_.end()) {
            it->second = entity;
        } else {
            overflow_.emplace_back(target, entity);
        }
    } else if (!has_inline_) {
        inline_     = {target, entity};
        has_inline_ = true;
    } else if (inline_.first == target) {
        inline_.second = entity;
    } else {
        overflow_.reserve(2);
        overflow_.push_back(inline_);
        overflow_.emplace_back(target, entity);
        has_inline_ = false;
    }
}

void TargetEntities::erase(ecs::WorldId target, ecs::Entity entity) noexcept {
    if (has_inline_) {
        if (inline_ == value_type{target, entity}) has_inline_ = false;
    } else if (std::erase(overflow_, value_type{target, entity}) > 0 && overflow_.size() == 1) {
        inline_     = overflow_.front();
        overflow_   = {};
        has_inline_ = true;
    }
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
        auto& pairing = state->get();
        if (context.entity.index < pairing.live_outputs.size()) {
            pairing.live_outputs[context.entity.index] = 0;
        }
        pairing.detached_targets.emplace_back(marker->get().world(),
                                              DetachedPair{marker->get().id(), context.entity});
    }
}

void detail::PairAccess::require_installed(const app::App& target) {
    if (!target.world().get_resource<Pairing>()) throw std::logic_error("add ExtractPlugin to the target app first");
}

void detail::PairAccess::register_component(app::App& target, Discovery entry) {
    require_installed(target);
    auto& pairing = target.world_mut().resource_mut<Pairing>();
    if (!pairing.retire_installed) {
        pairing.retire_installed = true;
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

bool detail::PairAccess::is_single_target_source(const ecs::World& source, ecs::WorldId target) noexcept {
    const auto pending = source.get_resource<PendingSourceLinks>();
    if (!pending) return true;
    const auto& known = pending->get().known_targets;
    return known.empty() || (known.size() == 1 && known.front() == target);
}

void detail::PairAccess::note_publication(ecs::World& target_world, const Binding& binding, bool newly_published) {
    if (!newly_published || !matches(target_world, binding.target, binding.source_world, binding.source)) return;
    auto& pairing = target_world.resource_mut<Pairing>();
    if (binding.target.index >= pairing.live_outputs.size()) {
        pairing.live_outputs.resize(static_cast<std::size_t>(binding.target.index) + 1, 0);
    }
    ++pairing.live_outputs[binding.target.index];
}

void detail::PairAccess::note_withdrawal(ecs::World& target_world, const Binding& binding) {
    auto& pairing = target_world.resource_mut<Pairing>();
    if (binding.target.index >= pairing.live_outputs.size() || pairing.live_outputs[binding.target.index] == 0 ||
        --pairing.live_outputs[binding.target.index] != 0) {
        return;
    }
    if (!pairing.zero_queued.contains(binding.target.index)) {
        pairing.zero_queued.set(binding.target.index);
        pairing.zero_candidates.push_back(binding);
    }
}

void detail::PairAccess::retire_empty_targets(ecs::World& target_world) {
    auto& pairing = target_world.resource_mut<Pairing>();
    if (pairing.zero_candidates.empty()) return;
    for (const auto& candidate : pairing.zero_candidates) {
        pairing.zero_queued.reset(candidate.target.index);
        const bool still_zero = candidate.target.index >= pairing.live_outputs.size() ||
                                pairing.live_outputs[candidate.target.index] == 0;
        if (still_zero && matches(target_world, candidate.target, candidate.source_world, candidate.source)) {
            target_world.entity_mut(candidate.target).despawn();
        }
    }
    pairing.zero_candidates.clear();
}

void detail::PairAccess::reconcile_detached(ecs::World& target, ecs::World& source) {
    const auto bound_source = target.resource<Pairing>().source_world;
    if (!bound_source || *bound_source != source.id()) return;
    const auto source_world = source.id();
    const auto target_world = target.id();
    auto detached_targets   = std::exchange(target.resource_mut<Pairing>().detached_targets, {});
    for (const auto& [peer_world, pair] : detached_targets) {
        if (peer_world != source_world || matches(target, pair.target, source_world, pair.source) ||
            target_for(source, pair.source, target_world) != pair.target) {
            continue;
        }
        if (auto source_entity = source.get_entity_mut(pair.source)) {
            if (auto links = source_entity->get_mut<TargetEntities>()) {
                links->get_mut().erase(target_world, pair.target);
                if (links->get().empty()) source_entity->remove<TargetEntities>();
            }
        }
    }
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
        auto& known = source.resource_or_init<PendingSourceLinks>().known_targets;
        if (std::ranges::find(known, target_world) == known.end()) known.push_back(target_world);
        source.flush();
    }

    // Process only this pair of worlds. A replacement hook sees the old value;
    // an unchanged reciprocal link in the final value is still valid.
    if (auto pending = source.get_resource_mut<PendingSourceLinks>()) {
        if (auto entry = pending->get().by_target.extract(target_world)) {
            for (const auto& pair : entry.mapped()) {
                if (target_for(source, pair.source, target_world) != pair.target &&
                    matches(target, pair.target, source_world, pair.source)) {
                    target.entity_mut(pair.target).despawn();
                }
            }
        }
    }

    reconcile_detached(target, source);

    auto& candidates = target.resource_mut<Pairing>().candidates_scratch;
    candidates.clear();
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
                links->get_mut().upsert(target_world, created);
            } else {
                TargetEntities initial;
                initial.upsert(target_world, created);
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
