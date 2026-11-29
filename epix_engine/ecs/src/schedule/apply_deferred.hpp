#pragma once

#include <epix/ecs/schedule.hpp>
#include <typeinfo>

namespace epix::ecs::internal {
inline bool is_apply_deferred(const Node& node) {
    return node.system && node.system->type_index() == meta::type_id<ApplyDeferred>();
}

struct DeferredStatus {
    static std::size_t count(const ScheduleSystems& data) noexcept { return data.pending_deferred_count_; }

    static bool installed(const ScheduleSystems& data, const ScheduleCache& cache, const Node& node) noexcept {
        if (data.cache.get() == &cache) return true;
        // Execute can retain an old graph across an exclusive structure edit.
        const auto it = data.nodes.find(node.label);
        return it != data.nodes.end() && it->second.get() == &node;
    }

    // Only the caller writes accounting, except for explicit structure edits
    // by an exclusive system (Taskflow's caller is then waiting for its tasks).
    // Ordinary workers only set their own node's raw mark.
    static void reconcile(ScheduleSystems& data, Node& node) noexcept {
        const bool pending = node.system && node.has_unapplied_deferred;
        if (pending == node.deferred_accounted_) return;
        node.deferred_accounted_ = pending;
        if (pending) ++data.pending_deferred_count_;
        else --data.pending_deferred_count_;
    }

    static void complete(ScheduleSystems& data, const ScheduleCache& cache, Node& node) noexcept {
        // A Classic/Flat worker can release its active slot before the caller
        // consumes its notification. If a barrier already applied this node,
        // use the *current* mark, not a stale completion delta.
        if (node.has_unapplied_deferred != node.deferred_accounted_ && installed(data, cache, node)) {
            reconcile(data, node);
        }
    }

    static void discard(ScheduleSystems& data, Node& node) noexcept {
        node.has_unapplied_deferred = false;
        reconcile(data, node);
    }

    static void rebuild(ScheduleSystems& data, const ScheduleCache* cache = nullptr) noexcept {
        std::size_t count = 0;
        auto record = [&](Node& node) {
            node.deferred_accounted_ = node.system && node.has_unapplied_deferred;
            if (node.deferred_accounted_) ++count;
        };
        if (cache && data.cache.get() == cache && cache->built_with_auto_insert_apply_deferred.has_value()) {
            for (auto index : cache->deferred_order) record(*cache->nodes[index].node);
        } else {
            for (auto& entry : data.nodes) record(*entry.second);
        }
        data.pending_deferred_count_ = count;
    }

    template <typename Executor>
    static void report_tracked(ScheduleSystems& data, const Executor& executor) noexcept {
        // A wrapper or subclass may do additional work after delegating to an
        // executor. Do not let the inner execution report for the wrapper.
        if (typeid(executor) == typeid(Executor)) data.tracked_executor_ = &executor;
    }
};

inline void apply_node_deferred(ScheduleSystems& data, const ScheduleCache& cache, Node& node, World& world, bool track) {
    // Clear before apply to permit reentrant barriers and preserve any new
    // work enqueued by a command that reruns this schedule.
    node.has_unapplied_deferred = false;
    if (track) DeferredStatus::reconcile(data, node);
    try {
        node.system->apply_deferred(world);
    } catch (...) {
        // A failed manual apply can also leave work on an unmarked producer.
        if (node.system && DeferredStatus::installed(data, cache, node)) {
            node.has_unapplied_deferred = true;
            if (track) DeferredStatus::reconcile(data, node);
        }
        throw;
    }
}

inline void apply_completed_deferred(ScheduleSystems& data, const ScheduleCache& cache, World& world,
                                     bool track = true, bool reconcile_untracked = false) {
    for (auto i : cache.deferred_order) {
        auto& node = *cache.nodes[i].node;
        if (node.system && node.has_unapplied_deferred) {
            if (DeferredStatus::installed(data, cache, node)) apply_node_deferred(data, cache, node, world, track);
        } else if (reconcile_untracked) {
            // Taskflow's barriers may have cleared raw marks on workers.
            // Reuse the final apply traversal rather than scanning twice.
            DeferredStatus::complete(data, cache, node);
        }
    }
}

inline std::expected<void, RunSystemError> run_scheduled_system(ScheduleSystems& data, const ScheduleCache& cache,
                                                               std::size_t i, World& world, bool track_barrier = true) {
    auto& node = *cache.nodes[i].node;
    if (is_apply_deferred(node)) {
        apply_completed_deferred(data, cache, world, track_barrier);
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
