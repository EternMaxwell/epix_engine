#pragma once

#include <epix/ecs/schedule.hpp>

namespace epix::ecs::internal {
inline bool is_apply_deferred(const Node& node) {
    return node.system && node.system->type_index() == meta::type_id<ApplyDeferred>();
}

// A worker sets only its own node's mark before signaling completion. Classic
// and flat synchronize through their dispatch mutex and completion queue;
// Taskflow serializes exclusive nodes and waits for all tasks before the tail.
// The same mark survives executor selection and graph rebuilds with its system.
inline void apply_completed_deferred(const ScheduleCache& cache, World& world) {
    for (auto i : cache.deferred_order) {
        auto& node = *cache.nodes[i].node;
        if (std::exchange(node.has_unapplied_deferred, false)) node.system->apply_deferred(world);
    }
}

inline std::expected<void, RunSystemError> run_scheduled_system(const ScheduleCache& cache, std::size_t i,
                                                               World& world) {
    auto& node = *cache.nodes[i].node;
    if (is_apply_deferred(node)) {
        apply_completed_deferred(cache, world);
        return {};
    }
    auto& system = *node.system;
    auto result = system.run_no_apply({}, world);
    // A handled body error does not roll back commands. A validation failure
    // is not a new invocation; leave any work retained from past runs alone.
    if (system.is_deferred() && (result || !std::holds_alternative<ValidateParamError>(result.error()))) {
        node.has_unapplied_deferred = true;
    }
    return result;
}
}  // namespace epix::ecs::internal
