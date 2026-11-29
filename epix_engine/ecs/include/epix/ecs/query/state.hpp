#pragma once

#ifndef EPIX_CXX_MODULE
#include <algorithm>
#include <concepts>
#include <cstddef>
#include <epix/common.hpp>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>
#endif

#include <epix/ecs/component.hpp>
#include <epix/ecs/query/access.hpp>
#include <epix/ecs/query/decl.hpp>
#include <epix/ecs/storage.hpp>
#include <epix/ecs/world/detail/access.hpp>

namespace epix::ecs {
/** @brief Cached query state holding matched archetypes and component access info.
 *  Created from a World and reused across iterations for efficiency.
 *  @tparam D Query data descriptor.
 *  @tparam F Query filter (default: no filter). */
EPIX_EXPORT template <query_data D, query_filter F = Filter<>>
struct QueryState {
   private:
    template <typename W>
    static constexpr bool query_world = std::same_as<W, World> ||
        (std::same_as<W, const World> && readonly_query_data<D>);

   public:
    /** @brief Create an uninitialized QueryState (no archetype matching yet). */
    static QueryState create_uninit(World& world) {
        return QueryState(internal::world_id(world), WorldQuery<D>::init_state(world),
                          WorldQuery<F>::init_state(world));
    }
    /** @brief Try to create an uninitialized QueryState from a const world. */
    static std::optional<QueryState> create_from_const_uninit(const World& world) {
        auto fetch_state  = WorldQuery<D>::get_state(internal::world_components(world));
        auto filter_state = WorldQuery<F>::get_state(internal::world_components(world));
        if (fetch_state.has_value() && filter_state.has_value()) {
            return QueryState(internal::world_id(world), std::move(*fetch_state), std::move(*filter_state));
        } else {
            return std::nullopt;
        }
    }
    /** @brief Create a QueryState and update matched archetypes. */
    static QueryState create(World& world) {
        auto state = create_uninit(world);
        state.update_archetypes(world);
        return state;
    }
    /** @brief Try to create a QueryState from a const world with archetype matching. */
    static std::optional<QueryState> create_from_const(const World& world) {
        return create_from_const_uninit(world).transform([&world](auto&& state) {
            state.update_archetypes(world);
            return std::move(state);
        });
    }

    /** @brief Create a query iterator from this state.
     *  @param world The world to iterate over.
     *  @param last_run Tick of the last system run (for change detection).
     *  @param this_run Current tick. */
    template <typename... Args>
        requires internal::query_invocation<D, F, Args...>
    QueryIter<D, F> create_iter(World& world, Tick last_run, Tick this_run, Args&&... args) const {
        validate_world(world);
        return QueryIter<D, F>(&world, this, last_run, this_run,
                               internal::QueryArgLayout<D, F>::own(std::forward<Args>(args)...));
    }
    /** @brief Const-world overload of create_iter (read-only queries only). */
    template <typename... Args>
        requires readonly_query_data<D> && internal::query_invocation<D, F, Args...>
    QueryIter<D, F> create_iter(const World& world, Tick last_run, Tick this_run, Args&&... args) const {
        return create_iter(const_cast<World&>(world), last_run, this_run, std::forward<Args>(args)...);
    }

    /** @brief Check if the given archetype is matched by this query. */
    bool contains_archetype(ArchetypeId id) const noexcept { return _matched_archetypes.contains(id); }

    /** @brief Re-scan the world for newly added archetypes and add matches. */
    void update_archetypes(const World& world) {
        validate_world(world);
        if (_component_access.required().empty()) {
            std::span span = internal::world_archetypes(world).archetypes;
            for (auto&& archetype : span.subspan(_archetype_version)) {
                new_archetype_internal(archetype);
            }
        } else {
            auto rng = std::views::transform(
                std::views::filter(
                    _component_access.required().iter_ones(),
                    [&](TypeId id) { return internal::world_archetypes(world).by_component.contains(id); }),
                [&](TypeId id) {
                    return std::make_pair(id, std::addressof(internal::world_archetypes(world).by_component.at(id)));
                });
            auto iter_min = std::ranges::min_element(rng, {}, [](auto&& pair) { return pair.second->size(); });
            if (iter_min != rng.end()) {
                auto&& [id, potential] = *iter_min;
                for (auto&& [id, _] : *potential) {
                    if (id.get() >= _archetype_version) {
                        new_archetype_internal(internal::world_archetypes(world).get(id).value().get());
                    }
                }
            }
        }
        _archetype_version = internal::world_archetypes(world).size();
    }

    template <query_data NewD, query_filter NewF>
        requires QueryData<NewD>::readonly /* &&
                 std::constructible_from<typename QueryData<NewD>::State, const typename QueryData<D>::State&> &&
                 std::constructible_from<typename QueryFilter<NewF>::State, const typename QueryFilter<F>::State&> */
                 && (sizeof(typename WorldQuery<NewD>::State) == sizeof(typename WorldQuery<D>::State)) &&
                 (sizeof(typename WorldQuery<NewF>::State) == sizeof(typename WorldQuery<F>::State))
    /** @brief Reinterpret this QueryState as a different query type (unsafe). */
    QueryState<NewD, NewF>& as_transmuted_state() const noexcept {
        // This is unsafe if the new query data or filter's state cannot be reinterpreted from the old one's state.
        return *reinterpret_cast<QueryState<NewD, NewF>*>(const_cast<QueryState<D, F>*>(this));
    }
    /** @brief Get a read-only view of this QueryState. */
    QueryState<typename QueryData<D>::ReadOnly, F>& as_readonly() const noexcept {
        return as_transmuted_state<typename QueryData<D>::ReadOnly, F>();
    }

    /** @brief Get the list of matched archetype ids. */
    std::span<const ArchetypeId> matched_archetype_ids() const noexcept { return _matched_archetype_ids; }
    /** @brief Get the fetch state. */
    const WorldQuery<D>::State& fetch_state() const noexcept { return _fetch_state; }
    /** @brief Get the filter state. */
    const WorldQuery<F>::State& filter_state() const noexcept { return _filter_state; }
    /** @brief Get the component access descriptor. */
    const FilteredAccess& component_access() const noexcept { return _component_access; }
    /** @brief Create a Query handle, updating archetypes first. */
    Query<D, F> query_with_ticks(World& world, Tick last_run, Tick this_run) {
        update_archetypes(world);
        return Query<D, F>(world, *this, last_run, this_run);
    }
    /** @brief Create a Query handle using the world's current ticks. */
    Query<D, F> query(World& world) {
        return query_with_ticks(world, internal::world_last_change_tick(world), internal::world_change_tick(world));
    }
    /** @brief Manual queries use the cached matches; call update_archetypes to include new archetypes. */
    Query<D, F> query_manual_with_ticks(World& world, Tick last_run, Tick this_run) const {
        validate_world(world);
        return Query<D, F>(world, *this, last_run, this_run);
    }
    /** @brief Create a Query handle without updating archetypes, using the world's ticks. */
    Query<D, F> query_manual(World& world) const {
        return query_manual_with_ticks(world, internal::world_last_change_tick(world),
                                       internal::world_change_tick(world));
    }
    template <typename W, typename... Args>
        requires query_world<W> && internal::query_invocation<D, F, Args...>
    QueryIter<D, F> iter_with_ticks(W& world, Tick last_run, Tick this_run, Args&&... args) {
        return query_with_ticks(world, last_run, this_run).iter(std::forward<Args>(args)...);
    }
    template <typename W, typename... Args>
        requires query_world<W> && internal::query_invocation<D, F, Args...>
    QueryIter<D, F> iter(W& world, Args&&... args) {
        return query(world).iter(std::forward<Args>(args)...);
    }
    template <typename W, typename... Args>
        requires query_world<W> && internal::query_invocation<D, F, Args...>
    QueryIter<D, F> iter_manual_with_ticks(W& world, Tick last_run, Tick this_run, Args&&... args) const {
        return create_iter(world, last_run, this_run, std::forward<Args>(args)...);
    }
    template <typename W, typename... Args>
        requires query_world<W> && internal::query_invocation<D, F, Args...>
    QueryIter<D, F> iter_manual(W& world, Args&&... args) const {
        return iter_manual_with_ticks(world, internal::world_last_change_tick(world),
                                      internal::world_change_tick(world), std::forward<Args>(args)...);
    }
    template <typename W, typename... Args>
        requires query_world<W> && internal::query_invocation<D, F, Args...>
    auto get_with_ticks(W& world, Entity entity, Tick last_run, Tick this_run, Args&&... args) {
        return query_with_ticks(world, last_run, this_run).get(entity, std::forward<Args>(args)...);
    }
    template <typename W, typename... Args>
        requires query_world<W> && internal::query_invocation<D, F, Args...>
    auto get(W& world, Entity entity, Args&&... args) {
        return query(world).get(entity, std::forward<Args>(args)...);
    }
    template <typename W, typename... Args>
        requires query_world<W> && internal::query_invocation<D, F, Args...>
    auto get_manual_with_ticks(W& world, Entity entity, Tick last_run, Tick this_run, Args&&... args) const {
        return query_manual_with_ticks(world, last_run, this_run).get(entity, std::forward<Args>(args)...);
    }
    template <typename W, typename... Args>
        requires query_world<W> && internal::query_invocation<D, F, Args...>
    auto get_manual(W& world, Entity entity, Args&&... args) const {
        return query_manual(world).get(entity, std::forward<Args>(args)...);
    }
    /** @brief Const-world overload of query_with_ticks. */
    Query<D, F> query_with_ticks(const World& world, Tick last_run, Tick this_run)
        requires readonly_query_data<D>
    {
        return query_with_ticks(const_cast<World&>(world), last_run, this_run);
    }
    /** @brief Const-world overload of query. */
    Query<D, F> query(const World& world)
        requires readonly_query_data<D>
    {
        return query(const_cast<World&>(world));
    }
    /** @brief Const-world overload of query_manual_with_ticks. */
    Query<D, F> query_manual_with_ticks(const World& world, Tick last_run, Tick this_run) const
        requires readonly_query_data<D>
    {
        return query_manual_with_ticks(const_cast<World&>(world), last_run, this_run);
    }
    /** @brief Const-world overload of query_manual. */
    Query<D, F> query_manual(const World& world) const
        requires readonly_query_data<D>
    {
        return query_manual(const_cast<World&>(world));
    }

   private:
    QueryState(WorldId world_id, WorldQuery<D>::State fetch_state, WorldQuery<F>::State filter_state)
        : _world_id(world_id),
          _archetype_version(0),
          _fetch_state(std::move(fetch_state)),
          _filter_state(std::move(filter_state)) {
        FilteredAccess access = FilteredAccess::matches_everything();
        WorldQuery<D>::update_access(_fetch_state, access);
        FilteredAccess filter_access = FilteredAccess::matches_everything();
        WorldQuery<F>::update_access(_filter_state, filter_access);
        access.merge(filter_access);
        access.access_mut().read_entities();
        _component_access = std::move(access);
    }

    void validate_world(const World& world) const {
        if (internal::world_id(world) != _world_id) {
            throw std::runtime_error("QueryState used with a different World than it was created for");
        }
    }
    bool new_archetype_internal(const Archetype& archetype) {
        bool data_match =
            WorldQuery<D>::matches_component_set(_fetch_state, [&](TypeId id) { return archetype.contains(id); });
        bool filter_match =
            WorldQuery<F>::matches_component_set(_filter_state, [&](TypeId id) { return archetype.contains(id); });
        bool access_match = matches_component_set([&](TypeId id) { return archetype.contains(id); });
        if (WorldQuery<D>::matches_component_set(_fetch_state, [&](TypeId id) { return archetype.contains(id); }) &&
            WorldQuery<F>::matches_component_set(_filter_state, [&](TypeId id) { return archetype.contains(id); }) &&
            matches_component_set([&](TypeId id) { return archetype.contains(id); })) {
            _matched_archetypes.set(archetype.id().get());
            _matched_archetype_ids.push_back(archetype.id());
            return true;
        }
        return false;
    }
    bool matches_component_set(internal::contains_component_fn auto&& contains_component) const {
        return _component_access.filters().empty() ||
               std::ranges::any_of(_component_access.filters(), [&](const AccessFilters& filter) {
                   return std::ranges::all_of(filter.with.iter_ones(), contains_component) &&
                          std::ranges::all_of(filter.without.iter_ones(),
                                              [&](TypeId id) { return !contains_component(id); });
               });
    }

   private:
    WorldId _world_id;
    std::size_t _archetype_version;
    utils::bit_vector _matched_archetypes;
    FilteredAccess _component_access;
    std::vector<ArchetypeId> _matched_archetype_ids;
    WorldQuery<D>::State _fetch_state;
    WorldQuery<F>::State _filter_state;

    template <query_data DD, query_filter FF>
    friend struct QueryIter;
};
}  // namespace epix::ecs
