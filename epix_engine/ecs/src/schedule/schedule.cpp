#include <spdlog/spdlog.h>

#include <epix/ecs/core/labels.hpp>
#include <epix/ecs/schedule.hpp>
#include <map>

#include "apply_deferred.hpp"

namespace epix::ecs {
using namespace utils;
void Schedule::add_config(SetConfig config, bool accept_system) {
    // create node
    if (config.label) {
        auto node = std::make_shared<Node>(*config.label);
        if (accept_system && config.system) node->system = std::move(config.system);
        node->conditions    = std::move(config.conditions);
        node->edges         = std::move(config.edges);
        bool contain_set    = contains_set(*config.label);
        bool contain_system = contains_system(*config.label);
        if (contain_system && accept_system) {
            // Fully replace the producer; an old cached snapshot may still
            // own the former node, but it is no longer an installed producer.
            auto& installed = _data.nodes.at(*config.label);
            internal::DeferredStatus::discard(_data, *installed);
            installed = node;
        } else if (contain_set) {
            // merge edges.
            if (contain_system) {
                std::swap(node, _data.nodes.at(*config.label));
            }
            node->edges.merge(_data.nodes.at(*config.label)->edges);
            node->conditions.insert_range(node->conditions.end(),
                                          std::views::as_rvalue(std::move(_data.nodes.at(*config.label)->conditions)));
            _data.nodes.at(*config.label) = node;
        } else {
            _data.nodes.emplace(*config.label, node);
        }
    }
    std::ranges::for_each(config.sub_configs,
                          [&](SetConfig& sub_config) { add_config(std::move(sub_config), accept_system); });
    _data.cache.reset();
}

bool Schedule::remove_system(const SystemSetLabel& label) {
    const auto it = _data.nodes.find(label);
    if (it == _data.nodes.end()) return false;
    internal::DeferredStatus::discard(_data, *it->second);
    it->second->system.reset();  // Keep the set.
    _data.cache.reset();
    return true;
}

bool Schedule::remove_set(const SystemSetLabel& label) {
    const auto it = _data.nodes.find(label);
    if (it == _data.nodes.end()) return false;
    internal::DeferredStatus::discard(_data, *it->second);
    _data.nodes.erase(it);
    _data.cache.reset();
    return true;
}

std::expected<void, SchedulePrepareError> Schedule::prepare(bool check_error) {
    spdlog::trace("[schedule] Preparing schedule '{}', check_error={}.", label().to_string(), check_error);
    // Reset validated edges. As in Bevy, an ignore-deferred declaration marks
    // the edge even if the same ordering is declared elsewhere.
    for (auto& [label, pnode] : _data.nodes) pnode->validated_edges = {};
    auto add_dependency = [&](Node& source, Node& target, bool ignore_deferred) {
        target.validated_edges.depends.insert(source.label);
        source.validated_edges.successors.insert(target.label);
        if (ignore_deferred) target.validated_edges.depends_ignore_deferred.insert(source.label);
    };
    // complete edges.
    for (auto& [label, pnode] : _data.nodes) {
        auto& node = *pnode;
        auto validate_depends = [&](const auto& labels, bool ignore_deferred) {
            for (const auto& dependency : labels) {
                if (auto it = _data.nodes.find(dependency); it != _data.nodes.end()) {
                    add_dependency(*it->second, node, ignore_deferred);
                } else {
                    spdlog::warn("[app] Schedule [{}]: system set [{}] depends on [{}] which is not in the schedule, "
                                 "ignore this dependency.", this->label().to_string(), label.to_string(),
                                 dependency.to_string());
                }
            }
        };
        auto validate_successors = [&](const auto& labels, bool ignore_deferred) {
            for (const auto& successor : labels) {
                if (auto it = _data.nodes.find(successor); it != _data.nodes.end()) {
                    add_dependency(node, *it->second, ignore_deferred);
                } else {
                    spdlog::warn("[app] Schedule [{}]: system set [{}] is a dependency of [{}] which is not in the "
                                 "schedule, ignore this dependency.", this->label().to_string(), label.to_string(),
                                 successor.to_string());
                }
            }
        };
        validate_depends(node.edges.depends, false);
        validate_depends(node.edges.depends_ignore_deferred, true);
        validate_successors(node.edges.successors, false);
        validate_successors(node.edges.successors_ignore_deferred, true);
        for (const auto& parent_label : node.edges.parents) {
            if (auto it = _data.nodes.find(parent_label); it != _data.nodes.end()) {
                node.validated_edges.parents.insert(parent_label);
                it->second->validated_edges.children.insert(label);
            } else {
                spdlog::warn(
                    "[app] Schedule [{}]: system set [{}] is a child of [{}] which is not in the schedule, ignore this "
                    "hierarchy.",
                    this->label().to_string(), label.to_string(), parent_label.to_string());
            }
        }
        for (const auto& child_label : node.edges.children) {
            if (auto it = _data.nodes.find(child_label); it != _data.nodes.end()) {
                node.validated_edges.children.insert(child_label);
                it->second->validated_edges.parents.insert(label);
            } else {
                spdlog::warn(
                    "[app] Schedule [{}]: system set [{}] is a parent of [{}] which is not in the schedule, ignore "
                    "this hierarchy.",
                    this->label().to_string(), label.to_string(), child_label.to_string());
            }
        }
    }
    // rebuild cache
    _data.cache.reset();
    auto next_cache = std::make_shared<ScheduleCache>();
    auto& schedule_cache = *next_cache;
    schedule_cache.nodes.reserve(_data.nodes.size());
    for (auto& [label, node] : _data.nodes) {
        schedule_cache.node_map.emplace(label, schedule_cache.nodes.size());
        CachedNode& cached_node = schedule_cache.nodes.emplace_back();
        cached_node.node        = node;
    }
    for (auto&& [index, cached_node] : std::views::enumerate(schedule_cache.nodes)) {
        cached_node.depends = std::ranges::to<std::vector<size_t>>(
            std::views::transform(cached_node.node->validated_edges.depends,
                                  [&](const SystemSetLabel& label) { return schedule_cache.node_map.at(label); }));
        cached_node.successors = std::ranges::to<std::vector<size_t>>(
            std::views::transform(cached_node.node->validated_edges.successors,
                                  [&](const SystemSetLabel& label) { return schedule_cache.node_map.at(label); }));
        cached_node.parents = std::ranges::to<std::vector<size_t>>(
            std::views::transform(cached_node.node->validated_edges.parents,
                                  [&](const SystemSetLabel& label) { return schedule_cache.node_map.at(label); }));
        cached_node.children = std::ranges::to<std::vector<size_t>>(
            std::views::transform(cached_node.node->validated_edges.children,
                                  [&](const SystemSetLabel& label) { return schedule_cache.node_map.at(label); }));
    }
    if (!check_error) {
        _data.cache = std::move(next_cache);
        return {};
    }
    // check if cycles in dependencies
    {
        // time complexity: O(V + E)
        std::vector<size_t> temp_marks(schedule_cache.nodes.size(), 0);
        std::vector<size_t> perm_marks(schedule_cache.nodes.size(), 0);
        std::vector<SystemSetLabel> path;
        std::function<bool(size_t)> visit = [&](size_t index) -> bool {
            if (perm_marks[index]) return false;
            if (temp_marks[index]) {
                path.push_back(schedule_cache.nodes[index].node->label);
                return true;
            }
            temp_marks[index] = 1;
            path.push_back(schedule_cache.nodes[index].node->label);
            for (const auto& succ_index : schedule_cache.nodes[index].successors) {
                if (visit(succ_index)) return true;
            }
            for (const auto& child_index : schedule_cache.nodes[index].children) {
                if (visit(child_index)) return true;
            }
            temp_marks[index] = 0;
            perm_marks[index] = 1;
            path.pop_back();
            return false;
        };
        for (size_t i = 0; i < schedule_cache.nodes.size(); i++) {
            if (!perm_marks[i]) {
                if (visit(i)) {
                    return std::unexpected(SchedulePrepareError{
                        .associated_labels = path,
                        .type              = SchedulePrepareError::Type::CyclicDependency,
                    });
                }
            }
        }
    }
    // check if cycles in hierarchy
    {
        // time complexity: O(V + E)
        std::vector<size_t> temp_marks(schedule_cache.nodes.size(), 0);
        std::vector<size_t> perm_marks(schedule_cache.nodes.size(), 0);
        std::vector<SystemSetLabel> path;
        std::function<bool(size_t)> visit = [&](size_t index) -> bool {
            if (perm_marks[index]) return false;
            if (temp_marks[index]) {
                path.push_back(schedule_cache.nodes[index].node->label);
                return true;
            }
            temp_marks[index] = 1;
            path.push_back(schedule_cache.nodes[index].node->label);
            for (const auto& child_index : schedule_cache.nodes[index].children) {
                if (visit(child_index)) return true;
            }
            temp_marks[index] = 0;
            perm_marks[index] = 1;
            path.pop_back();
            return false;
        };
        for (size_t i = 0; i < schedule_cache.nodes.size(); i++) {
            if (!perm_marks[i]) {
                if (visit(i)) {
                    return std::unexpected(SchedulePrepareError{
                        .associated_labels = path,
                        .type              = SchedulePrepareError::Type::CyclicHierarchy,
                    });
                }
            }
        }
    }
    // check if any nodes have parents with dependencies
    {
        std::vector<bit_vector> reachable_parents(schedule_cache.nodes.size(), bit_vector(schedule_cache.nodes.size()));
        std::vector<bit_vector> reachable_dependencies(schedule_cache.nodes.size(),
                                                       bit_vector(schedule_cache.nodes.size()));
        bit_vector visited(schedule_cache.nodes.size());
        std::function<void(size_t)> dfs_parents = [&](size_t index) {
            if (visited.contains(index)) return;
            visited.set(index);
            reachable_parents[index].set(index);
            for (const auto& parent_index : schedule_cache.nodes[index].parents) {
                dfs_parents(parent_index);
                reachable_parents[index].set(parent_index);
                reachable_parents[index].union_with(reachable_parents[parent_index]);
            }
        };
        std::function<void(size_t)> dfs_dependencies = [&](size_t index) {
            if (visited.contains(index)) return;
            visited.set(index);
            for (const auto& dep_index : schedule_cache.nodes[index].depends) {
                dfs_dependencies(dep_index);
                reachable_dependencies[index].set(dep_index);
                reachable_dependencies[index].union_with(reachable_dependencies[dep_index]);
            }
        };
        visited.clear();
        for (size_t i = 0; i < schedule_cache.nodes.size(); i++) {
            dfs_parents(i);
        }
        visited.clear();
        for (size_t i = 0; i < schedule_cache.nodes.size(); i++) {
            dfs_dependencies(i);
        }
        // for each node, if any pair of its parents has dependencies, report error
        for (size_t i = 0; i < schedule_cache.nodes.size(); i++) {
            auto&& parents = reachable_parents[i].iter_ones();
            std::vector<SystemSetLabel> conflict_parents;
            for (auto&& [p1, p2] : std::views::cartesian_product(parents, parents)) {
                if (p1 >= p2) continue;
                if (reachable_dependencies[p1].contains(p2)) {
                    conflict_parents.push_back(schedule_cache.nodes[p1].node->label);
                    conflict_parents.push_back(schedule_cache.nodes[p2].node->label);
                    break;
                } else if (reachable_dependencies[p2].contains(p1)) {
                    conflict_parents.push_back(schedule_cache.nodes[p2].node->label);
                    conflict_parents.push_back(schedule_cache.nodes[p1].node->label);
                    break;
                }
            }
            if (!conflict_parents.empty()) {
                std::vector<SystemSetLabel> associated_labels;
                associated_labels.push_back(schedule_cache.nodes[i].node->label);
                return std::unexpected(SchedulePrepareError{
                    .associated_labels = associated_labels,
                    .conflict_parents  = std::move(conflict_parents),
                    .type              = SchedulePrepareError::Type::ParentsWithDeps,
                });
            }
        }
    }
    _data.cache = std::move(next_cache);
    return {};
}

namespace {
// The executors already distinguish set entry and exit (a set exits only when its own body and all
// children have finished). Expand that lifecycle temporarily for the build pass, without changing
// hierarchy edges or the executor's condition semantics. Only real ordering edges can get a barrier.
struct DependencyGraph {
    struct Edge {
        std::size_t target;
        bool ordering;
        bool ignore_deferred;
    };

    std::size_t node_count;
    std::vector<std::vector<Edge>> edges;
    std::vector<std::size_t> order;
    std::size_t body(std::size_t index) const { return node_count + index; }
    std::size_t exit(std::size_t index) const { return 2 * node_count + index; }

    explicit DependencyGraph(const ScheduleCache& cache) : node_count(cache.nodes.size()), edges(3 * node_count) {
        std::vector<std::size_t> indegree(edges.size());
        auto add = [&](std::size_t from, std::size_t to, bool ordering = false, bool ignore_deferred = false) {
            edges[from].push_back(Edge{to, ordering, ignore_deferred});
            ++indegree[to];
        };
        for (std::size_t i = 0; i < node_count; ++i) {
            const auto& node = cache.nodes[i];
            add(i, body(i));
            add(body(i), exit(i));
            for (auto child : node.children) {
                add(i, child);
                add(exit(child), exit(i));
            }
            for (auto successor : node.successors) {
                const auto& target = *cache.nodes[successor].node;
                add(exit(i), successor, true, target.validated_edges.depends_ignore_deferred.contains(node.node->label));
            }
        }
        for (std::size_t i = 0; i < edges.size(); ++i) if (!indegree[i]) order.push_back(i);
        for (std::size_t next = 0; next < order.size(); ++next) {
            for (const auto edge : edges[order[next]]) {
                if (--indegree[edge.target] == 0) order.push_back(edge.target);
            }
        }
        if (order.size() != edges.size()) throw std::logic_error("Cyclic schedule execution graph");
    }
};

std::vector<std::size_t> producer_order(const ScheduleCache& cache, const DependencyGraph& graph,
                                        const std::vector<std::size_t>& distances = {}) {
    std::vector<std::size_t> result;
    for (auto vertex : graph.order) {
        if (vertex < graph.node_count || vertex >= 2 * graph.node_count) continue;
        auto index = vertex - graph.node_count;
        const auto& node = *cache.nodes[index].node;
        if (node.system && node.system->is_deferred()) result.push_back(index);
    }
    // New precedence constraints from a shared barrier always go from a lower distance
    // to a greater one. Keep the original topological order within each distance.
    if (!distances.empty()) {
        std::ranges::stable_sort(result, {}, [&](auto i) { return distances[graph.body(i)]; });
    }
    return result;
}

void auto_insert_apply_deferred(ScheduleCache& cache, const DependencyGraph& graph) {
    const auto n = graph.node_count;
    std::vector<unsigned char> gated(n), has_exclusive_in_subtree(n);
    auto explicit_sync = [&](std::size_t i) { return internal::is_apply_deferred(*cache.nodes[i].node); };
    // Compute inherited conditions at entry and descendant exclusivity at exit.
    for (auto vertex : graph.order) {
        if (vertex < n) {
            const auto& node = cache.nodes[vertex];
            gated[vertex] = !node.node->conditions.empty() ||
                std::ranges::any_of(node.parents, [&](auto parent) { return gated[parent]; });
        } else if (vertex >= 2 * n) {
            auto i = vertex - 2 * n;
            const auto& node = cache.nodes[i];
            has_exclusive_in_subtree[i] = (node.node->system && node.node->system->is_exclusive()) ||
                std::ranges::any_of(node.children, [&](auto child) { return has_exclusive_in_subtree[child]; });
        }
    }
    auto explicit_leaf = [&](std::size_t i) { return cache.nodes[i].children.empty() && explicit_sync(i); };

    // As in Bevy, propagate pending buffers through ignored edges and share automatic sync
    // points at the same distance from the graph's entry. A conditional explicit marker
    // cannot prove publication for downstream ordinary dependencies.
    std::vector<std::size_t> distance(graph.edges.size());
    std::vector<unsigned char> pending(graph.edges.size());
    for (auto vertex : graph.order) {
        bool needs_sync = pending[vertex];
        if (vertex >= n && vertex < 2 * n) {
            const auto i = vertex - n;
            const auto& system = cache.nodes[i].node->system;
            if (explicit_sync(i) && !gated[i]) needs_sync = false;
            else needs_sync |= system && system->is_deferred();
        }
        for (const auto edge : graph.edges[vertex]) {
            const auto target = edge.target;
            if (!edge.ordering) {
                pending[target] |= needs_sync;
                distance[target] = std::max(distance[target], distance[vertex]);
                continue;
            }
            const bool marker = explicit_leaf(target);
            const bool insert = needs_sync && !marker && (!edge.ignore_deferred || has_exclusive_in_subtree[target]);
            const bool advances = insert || (marker && !gated[target]);
            distance[target] = std::max(distance[target], distance[vertex] + advances);
            pending[target] |= needs_sync && !advances;
        }
    }
    cache.deferred_order = producer_order(cache, graph, distance);

    // Reuse unconditional standalone explicit points at the same distance, as in Bevy.
    // Epix markers that belong to a hierarchy can have same-distance entry/exit
    // constraints (e.g. the target is their own parent), so don't reuse those across branches.
    std::map<std::size_t, std::size_t> barriers;
    for (std::size_t i = 0; i < n; ++i) {
        if (explicit_leaf(i) && !gated[i] && cache.nodes[i].parents.empty()) barriers.try_emplace(distance[i], i);
    }
    struct AutomaticApplyDeferred {};
    for (std::size_t source = 0; source < n; ++source) {
        for (const auto edge : graph.edges[graph.exit(source)]) {
            const auto target = edge.target;
            if (!edge.ordering || explicit_leaf(target) || distance[graph.exit(source)] == distance[target]) continue;
            const auto [it, added] = barriers.try_emplace(distance[target], cache.nodes.size());
            const auto barrier = it->second;
            if (added) {
                const SystemSetLabel label(Label::from_raw(meta::type_id<AutomaticApplyDeferred>(), barrier));
                auto node = std::make_shared<Node>(label);
                node->system = make_system_unique(ApplyDeferred{});
                node->system->set_name("ApplyDeferred (automatic)");
                cache.nodes.push_back(CachedNode{.node = std::move(node)});
            }
            std::erase(cache.nodes[source].successors, target);
            std::erase(cache.nodes[target].depends, source);
            auto link = [&](std::size_t from, std::size_t to) {
                auto& successors = cache.nodes[from].successors;
                if (std::ranges::find(successors, to) == successors.end()) {
                    successors.push_back(to);
                    cache.nodes[to].depends.push_back(from);
                }
            };
            link(source, barrier);
            link(barrier, target);
        }
    }
}
}  // namespace

void Schedule::finalize_cache(bool auto_insert) {
    if (_data.cache->built_with_auto_insert_apply_deferred.has_value()) return;
    auto& cache = *_data.cache;
    const DependencyGraph graph(cache);
    if (auto_insert) {
        auto_insert_apply_deferred(cache, graph);
    } else {
        cache.deferred_order = producer_order(cache, graph);
    }
    cache.built_with_auto_insert_apply_deferred = auto_insert;
}

void Schedule::initialize_systems(World& world, bool force) try {
    if (force) _data.cache.reset();
    spdlog::trace("[schedule] Initializing systems for schedule '{}', force={}.", label().to_string(), force);
    for (auto& [label, node] : _data.nodes) {
        if (node->system && (!node->system->initialized() || force)) {
            // A previous failed initialization may have left a finalized
            // cache that does not yet classify this system as deferred.
            if (_data.cache && _data.cache->built_with_auto_insert_apply_deferred.has_value()) _data.cache.reset();
            node->system_access = node->system->initialize(world);
            internal::DeferredStatus::discard(_data, *node);
        }
        node->condition_access.resize(node->conditions.size());
        for (auto&& [index, condition] : std::views::filter(std::views::enumerate(node->conditions), [&](auto&& pair) {
                 auto&& [index, condition] = pair;
                 return force || !condition->initialized();
             })) {
            node->condition_access[index] = condition->initialize(world);
        }
    }
    // Initialize pre/post systems
    for (auto& ps : m_pre_systems) {
        if (ps.system && (!ps.initialized || force)) {
            ps.access      = ps.system->initialize(world);
            ps.initialized = true;
        }
    }
    for (auto& ps : m_post_systems) {
        if (ps.system && (!ps.initialized || force)) {
            ps.access      = ps.system->initialize(world);
            ps.initialized = true;
        }
    }
} catch (...) {
    // A force initialize can discard earlier buffers before a later system
    // or condition throws. Keep the marks of systems that did not succeed.
    internal::DeferredStatus::rebuild(_data);
    throw;
}

void Schedule::check_change_tick(Tick change_tick) {
    // check change tick for all systems
    for (auto& [label, node] : _data.nodes) {
        if (node->system) {
            if (node->system->initialized()) node->system->check_change_tick(change_tick);
        }
        for (auto& condition : node->conditions) {
            if (condition->initialized()) condition->check_change_tick(change_tick);
        }
    }
}

std::unique_ptr<ScheduleExecutor> Schedule::default_executor() { return std::make_unique<executors::AutoExecutor>(); }

void Schedule::execute(World& world, const ScheduleConfig& config) try {
    spdlog::trace("[schedule] Executing schedule '{}'.", label().to_string());
    if (!executor) {
        set_executor(default_executor());
    }
    auto ensure_prepared = [&] {
        if (_data.cache) return;
#ifdef NDEBUG
        auto result = prepare(false);
#else
        auto result = prepare(true);
#endif
        if (!result) throw std::logic_error(std::format("Invalid schedule '{}'.", label().to_string()));
    };
    ensure_prepared();

    try {
        initialize_systems(world);
    } catch (const std::exception& e) {
        spdlog::error("[schedule] exception during system initialization: {}", e.what());
    } catch (...) {
        spdlog::error("[schedule] unknown exception during system initialization.");
    }

    // Check schedule-level conditions (synchronous, caller thread)
    for (auto& cond : config.conditions) {
        if (!cond(world)) return;
    }

    // Run pre-systems (once, before loop body, synchronous)
    for (auto& ps : m_pre_systems) {
        if (ps.system) {
            auto res = ps.system->run({}, world);
        }
    }

    // Main body loop (single execution or repeated via loop_condition)
    do {
        if (config.loop_condition) {
            if (!config.loop_condition(world)) break;
        }

        // Use the current iteration's configuration, including a temporary override or a
        // mutable default. A finalized graph with different automatic sync points is stale.
        const bool auto_insert = config.auto_insert_apply_deferred;
        if (!_data.cache) {
            ensure_prepared();
            initialize_systems(world);
        } else if (const auto built_with = _data.cache->built_with_auto_insert_apply_deferred;
                   built_with && *built_with != auto_insert) {
            _data.cache.reset();
            ensure_prepared();
        }
        finalize_cache(auto_insert);

        // Dispatch and publish from the same graph even if the executor invalidates the cache.
        const auto cache = _data.cache;
        _data.tracked_executor_ = nullptr;
        executor->execute(_data, world, config.executor_config);
        const bool tracked = _data.tracked_executor_ == executor.get();
        if (config.apply_final_deferred) {
            internal::apply_completed_deferred(_data, *cache, world, true, !tracked);
        }
        if (!tracked && !config.run_once && (!config.apply_final_deferred || cache != _data.cache)) {
            // Taskflow and custom executors need a caller-side summary when
            // final apply did not cover all current producers. A stable cache
            // avoids scanning non-producers and sets.
            internal::DeferredStatus::rebuild(_data, cache.get());
        }

        // run_once cleanup: remove executed systems
        if (config.run_once) {
            bool any_system = false;
            for (auto it = _data.nodes.begin(); it != _data.nodes.end();) {
                if (it->second->system) {
                    internal::DeferredStatus::discard(_data, *it->second);
                    it         = _data.nodes.erase(it);
                    any_system = true;
                } else {
                    ++it;
                }
            }
            if (any_system) _data.cache.reset();
        }

        if (!config.loop_condition) break;
    } while (true);

    // Run post-systems (once, after loop body, synchronous)
    for (auto& ps : m_post_systems) {
        if (ps.system) {
            auto res = ps.system->run({}, world);
        }
    }
} catch (...) {
    internal::DeferredStatus::rebuild(_data);
    throw;
}

void Schedule::apply_deferred(World& world) try {
    if (!_data.cache && !prepare()) throw std::logic_error("Cannot apply deferred buffers of an invalid schedule");
    auto cache = _data.cache;
    const bool finalized = cache->built_with_auto_insert_apply_deferred.has_value();
    const auto uncached_order = finalized ? std::vector<std::size_t>{} : producer_order(*cache, DependencyGraph(*cache));
    const auto& order = finalized ? cache->deferred_order : uncached_order;
    for (auto index : order) {
        auto& node = *cache->nodes[index].node;
        if (node.system && node.system->initialized() && internal::DeferredStatus::installed(_data, *cache, node)) {
            internal::apply_node_deferred(_data, *cache, node, world, true);
        }
    }
} catch (...) {
    internal::DeferredStatus::rebuild(_data);
    throw;
}

void Schedule::extract_systems_from_config(SetConfig& config, std::vector<PrePostSystem>& target) {
    if (config.system) {
        target.push_back(PrePostSystem{.system = std::move(config.system)});
    }
    for (auto& sub : config.sub_configs) {
        extract_systems_from_config(sub, target);
    }
}

void Schedule::add_pre_systems(SetConfig&& config) { extract_systems_from_config(config, m_pre_systems); }
void Schedule::add_post_systems(SetConfig&& config) { extract_systems_from_config(config, m_post_systems); }

}  // namespace epix::ecs
