#pragma once

#ifndef EPIX_CXX_MODULE
#include <epix/common.hpp>
#include <optional>
#include <utility>
#endif

#include <epix/ecs/query/access.hpp>
#include <epix/ecs/query/decl.hpp>
#include <epix/ecs/query/fetch.hpp>
#include <epix/ecs/query/filter.hpp>
#include <epix/ecs/query/iter.hpp>
#include <epix/ecs/query/state.hpp>
#include <epix/ecs/system/param.hpp>
#include <epix/ecs/world/detail/access.hpp>

namespace epix::ecs {
/** @brief High-level query handle providing iteration, single-entity lookup, and existence checks.
 *  @tparam D Query data descriptor.
 *  @tparam F Query filter. */
EPIX_EXPORT template <query_data D, query_filter F>
struct Query {
   public:
    Query(World& world, const QueryState<D, F>& state, Tick last_run, Tick this_run) noexcept
        : world_(&world), state_(&state), last_run_(last_run), this_run_(this_run) {}

    using DataArgs = internal::query_args_t<D>;
    using FilterArgs = internal::query_args_t<F>;

    /** @brief Get a read-only version of this query. */
    Query<typename QueryData<D>::ReadOnly, F> as_readonly() const {
        using ReadOnly = typename QueryData<D>::ReadOnly;
        static_assert(std::same_as<DataArgs, internal::query_args_t<ReadOnly>>,
                      "Readonly query data must preserve its runtime argument type");
        if constexpr (std::same_as<D, ReadOnly>) return *this;
        else return Query<ReadOnly, F>(*world_, state_->as_readonly(), last_run_, this_run_);
    }

    /** @brief Create an iterator over all matching entities. */
    template <typename... Args>
        requires internal::query_invocation<D, F, Args...>
    QueryIter<D, F> iter(Args&&... args) const {
        return state_->create_iter(*world_, last_run_, this_run_, std::forward<Args>(args)...);
    }

    /** @brief Fetch query data for a specific entity, if it matches. */
    template <typename... Args>
        requires internal::query_invocation<D, F, Args...>
    typename internal::AddOptional<typename QueryData<D>::Item>::type get(Entity entity, Args&&... args) {
        using Layout = internal::QueryArgLayout<D, F>;
        const internal::QueryFetchInit init{*world_, last_run_, this_run_};
        return Layout::with([&](const auto& invocation) {
            return internal::world_entities(*world_).get(entity).and_then(
                [this, entity, &invocation, &init](EntityLocation location) ->
                typename internal::AddOptional<typename QueryData<D>::Item>::type {
                    if (!state_->contains_archetype(location.archetype_id)) return std::nullopt;
                    auto& archetype = internal::world_archetypes(*world_).get(location.archetype_id).value().get();
                    auto fetch      = init.make<D>(state_->fetch_state(), Layout::template get<0>(invocation));
                    auto filter     = init.make<F>(state_->filter_state(), Layout::template get<1>(invocation));
                    auto& table = internal::world_storage_mut(*world_).tables.get_mut(archetype.table_id()).value().get();

                    WorldQuery<D>::set_archetype(fetch, state_->fetch_state(), archetype, table);
                    WorldQuery<F>::set_archetype(filter, state_->filter_state(), archetype, table);
                    if (!QueryFilter<F>::filter_fetch(filter, entity, location.table_idx)) return std::nullopt;
                    return QueryData<D>::fetch(fetch, entity, location.table_idx);
                });
        }, std::forward<Args>(args)...);
    }
    /** @brief Fetch read-only query data for a specific entity, if it matches. */
    template <typename... Args>
        requires internal::query_invocation<D, F, Args...>
    typename internal::AddOptional<typename QueryData<typename QueryData<D>::ReadOnly>::Item>::type get_ro(
        Entity entity, Args&&... args) const {
        return as_readonly().get(entity, std::forward<Args>(args)...);
    }

    /** @brief Get the first matching entity's data, or std::nullopt if no match. */
    template <typename... Args>
        requires internal::query_invocation<D, F, Args...>
    typename internal::AddOptional<typename QueryData<D>::Item>::type single(Args&&... args) {
        auto range = iter(std::forward<Args>(args)...);
        auto first = range.begin();
        if (first == range.end()) return std::nullopt;
        return *first;
    }
    /** @brief Get the first matching entity's read-only data, or std::nullopt. */
    template <typename... Args>
        requires internal::query_invocation<D, F, Args...>
    typename internal::AddOptional<typename QueryData<typename QueryData<D>::ReadOnly>::Item>::type single_ro(Args&&... args) const {
        return as_readonly().single(std::forward<Args>(args)...);
    }

    /** @brief Check if a specific entity matches this query's filters. */
    template <typename... Args>
        requires internal::query_invocation<D, F, Args...>
    bool contains(Entity entity, Args&&... args) const {
        using Layout = internal::QueryArgLayout<D, F>;
        const internal::QueryFetchInit init{*world_, last_run_, this_run_};
        return Layout::with([&](const auto& invocation) {
            return internal::world_entities(*world_)
                .get(entity)
                .transform([this, entity, &invocation, &init](EntityLocation location) -> bool {
                    if (!state_->contains_archetype(location.archetype_id)) return false;
                    auto& archetype = internal::world_archetypes(*world_).get(location.archetype_id).value().get();
                    auto filter     = init.make<F>(state_->filter_state(), Layout::template get<1>(invocation));
                    auto& table = internal::world_storage_mut(*world_).tables.get_mut(archetype.table_id()).value().get();

                    WorldQuery<F>::set_archetype(filter, state_->filter_state(), archetype, table);
                    return QueryFilter<F>::filter_fetch(filter, entity, location.table_idx);
                })
                .value_or(false);
        }, std::forward<Args>(args)...);
    }
    /** @brief Check whether the query has no matching entities. */
    template <typename... Args>
        requires internal::query_invocation<D, F, Args...>
    bool empty(Args&&... args) const {
        auto range = iter(std::forward<Args>(args)...);
        return range.begin() == range.end();
    }

   private:
    World* world_;
    const QueryState<D, F>* state_;
    Tick last_run_;
    Tick this_run_;
};

/** @brief Wrapper for a query that expects exactly one matching entity.
 *  @tparam D Query data descriptor.
 *  @tparam F Query filter. */
EPIX_EXPORT template <query_data D, query_filter F>
struct Single {
   public:
    Single(QueryData<D>::Item item) noexcept : _item(std::move(item)) {}
    operator typename QueryData<D>::Item&() noexcept { return _item; }
    QueryData<D>::Item& get() noexcept { return _item; }
    auto operator->() noexcept { return &_item; }  // use auto here to avoid error when Item is a reference
    QueryData<D>::Item& operator*() noexcept { return _item; }

   private:
    typename QueryData<D>::Item _item;
};

}  // namespace epix::ecs

#include <epix/ecs/query/system_param.hpp>
