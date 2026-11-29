#pragma once

#ifndef EPIX_CXX_MODULE
#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <epix/common.hpp>
#include <functional>
#include <optional>
#include <ranges>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#endif

#include <epix/ecs/component.hpp>
#include <epix/ecs/query/access.hpp>
#include <epix/ecs/query/decl.hpp>
#include <epix/ecs/storage.hpp>
#include <epix/ecs/world/detail/access.hpp>

namespace epix::ecs {
template <query_filter... Fs>
struct WorldQuery<Filter<Fs...>> : WorldQuery<std::tuple<Fs...>> {};

template <query_filter... Fs>
struct QueryFilter<Filter<Fs...>> {
    constexpr static inline bool archetypal = true && (QueryFilter<Fs>::archetypal && ...);
    static bool filter_fetch(WorldQuery<Filter<Fs...>>::Fetch& fetch, Entity entity, TableRow row) {
        return [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            return true && (QueryFilter<Fs>::filter_fetch(std::get<Is>(fetch), entity, row) && ...);
        }(std::index_sequence_for<Fs...>{});
    }
};

/** @brief Archetype filter: only matches entities that have all of the specified component types.
 *  @tparam Ts Component types to require. */
EPIX_EXPORT template <typename... Ts>
struct With;
/** @brief Archetype filter: only matches entities that lack all of the specified component types.
 *  @tparam Ts Component types to exclude. */
EPIX_EXPORT template <typename... Ts>
struct Without;
/** @brief Composite filter: matches entities satisfying any of the sub-filters (OR logic).
 *  @tparam Fs Sub-filter types. */
EPIX_EXPORT template <typename... Fs>
struct Or;

// implements for With<T>
template <typename... Ts>
    requires((!std::is_reference_v<Ts> && !std::is_const_v<Ts>) && ...)
struct WorldQuery<With<Ts...>> {
    struct Fetch {};
    using State = std::array<TypeId, sizeof...(Ts)>;
    static Fetch init_fetch(World&, const State&, Tick, Tick) noexcept { return Fetch{}; }
    static void set_archetype(Fetch&, const State&, const Archetype&, Table&) noexcept {}
    // static void set_table(Fetch&, State&, const Table&) {}
    static void set_access(State&, const FilteredAccess&) noexcept {}
    static void update_access(const State& state, FilteredAccess& access) {
        std::ranges::for_each(state, [&](TypeId id) { access.add_with(id); });
    }
    static State init_state(World& world) {
        return State{internal::world_registrator(world).register_component<Ts>()...};
    }
    static std::optional<State> get_state(const Components& components) {
        auto ids = std::array{components.get_id<Ts>()...};
        if (!std::ranges::all_of(ids, &std::optional<TypeId>::has_value)) return std::nullopt;
        return [&]<std::size_t... I>(std::index_sequence<I...>) {
            return std::array{*std::get<I>(ids)...};
        }(std::index_sequence_for<Ts...>{});
    }
    static bool matches_component_set(const State& state, internal::contains_component_fn auto&& contains_component) {
        return std::ranges::all_of(state, contains_component);
    }
};
static_assert(internal::world_query<With<int>>);

template <typename... Ts>
    requires((!std::is_reference_v<Ts> && !std::is_const_v<Ts>) && ...)
struct QueryFilter<With<Ts...>> {
    constexpr static inline bool archetypal = true;
    static bool filter_fetch(WorldQuery<With<Ts...>>::Fetch&, Entity, TableRow) noexcept {
        // always true, because the filter is applied at archetype level. (e.g. access compatible)
        return true;
    }
};
static_assert(query_filter<With<int>>);

// implements for Without<T>
template <typename... Ts>
    requires((!std::is_reference_v<Ts> && !std::is_const_v<Ts>) && ...)
struct WorldQuery<Without<Ts...>> {
    struct Fetch {};
    using State = std::array<TypeId, sizeof...(Ts)>;
    static Fetch init_fetch(World&, const State&, Tick, Tick) noexcept { return Fetch{}; }
    static void set_archetype(Fetch&, const State&, const Archetype&, Table&) noexcept {}
    // static void set_table(Fetch&, State&, const Table&) {}
    static void set_access(State&, const FilteredAccess&) noexcept {}
    static void update_access(const State& state, FilteredAccess& access) {
        std::ranges::for_each(state, [&](TypeId id) { access.add_without(id); });
    }
    static State init_state(World& world) {
        return State{internal::world_registrator(world).register_component<Ts>()...};
    }
    static std::optional<State> get_state(const Components& components) {
        auto ids = std::array{components.get_id<Ts>()...};
        if (!std::ranges::all_of(ids, &std::optional<TypeId>::has_value)) return std::nullopt;
        return [&]<std::size_t... I>(std::index_sequence<I...>) {
            return std::array{*std::get<I>(ids)...};
        }(std::index_sequence_for<Ts...>{});
    }
    static bool matches_component_set(const State& state, internal::contains_component_fn auto&& contains_component) {
        return std::ranges::none_of(state, contains_component);
    }
};
static_assert(internal::world_query<Without<int>>);

template <typename... Ts>
    requires((!std::is_reference_v<Ts> && !std::is_const_v<Ts>) && ...)
struct QueryFilter<Without<Ts...>> {
    constexpr static inline bool archetypal = true;
    static bool filter_fetch(WorldQuery<Without<Ts...>>::Fetch&, Entity, TableRow) noexcept {
        // always true, because the filter is applied at archetype level. (e.g. access compatible)
        return true;
    }
};
static_assert(query_filter<Without<int>>);

// implements for Or<Fs...>
template <query_filter T>
struct OrFetch {
    WorldQuery<T>::Fetch fetch;
    bool matches = false;
};

template <internal::world_query... Fs>
struct WorldQuery<Or<Fs...>> {
    using Fetch = std::tuple<OrFetch<Fs>...>;
    using State = std::tuple<typename WorldQuery<Fs>::State...>;
    using Layout = internal::QueryArgLayout<Fs...>;
    using Args = typename Layout::Packed;
    static Fetch init_fetch(World& world, const State& state, Tick last, Tick now, const Args& args) {
        const internal::QueryFetchInit init{world, last, now};
        const auto& slots = Layout::unpack(args);
        return [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            return Fetch{OrFetch<Fs>{.fetch = init.make<Fs>(std::get<Is>(state), Layout::template get<Is>(slots))}...};
        }(std::index_sequence_for<Fs...>{});
    }
    static Fetch init_fetch(World& world, const State& state, Tick last, Tick now)
        requires std::same_as<Args, internal::NoQueryArgs>
    {
        return init_fetch(world, state, last, now, {});
    }
    static void set_archetype(Fetch& fetch, const State& state, const Archetype& archetype, Table& table) {
        [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            (
                [&]<std::size_t I>(std::integral_constant<std::size_t, I>) {
                    using F                    = std::tuple_element_t<I, std::tuple<Fs...>>;
                    std::get<I>(fetch).matches = WorldQuery<F>::matches_component_set(
                        std::get<I>(state), [&](TypeId id) { return archetype.contains(id); });
                    if (std::get<I>(fetch).matches) {
                        WorldQuery<F>::set_archetype(std::get<I>(fetch).fetch, std::get<I>(state), archetype, table);
                    }
                }(std::integral_constant<std::size_t, Is>{}),
                ...);
        }(std::index_sequence_for<Fs...>{});
    }
    // static void set_table(Fetch& fetch, State& state, const Table& table) {
    //     [&]<std::size_t... Is>(std::index_sequence<Is...>) {
    //         (
    //             [&]<std::size_t I>(std::integral_constant<std::size_t, I>) {
    //                 using F = std::tuple_element_t<I, std::tuple<Fs...>>;
    //                 std::get<I>(fetch).matches = WorldQuery<F>::matches_component_set(
    //                     std::get<I>(state), [&](TypeId id) { return table.has_dense(id); });
    //                 if (std::get<I>(fetch).matches) {
    //                     WorldQuery<F>::set_table(std::get<I>(fetch).fetch, std::get<I>(state), table);
    //                 }
    //             }(std::integral_constant<std::size_t, I>{}),
    //             ...);
    //     }(std::index_sequence_for<Fs...>{});
    // }
    static void set_access(State& state, const FilteredAccess& access) noexcept {}
    static void update_access(const State& state, FilteredAccess& access) {
        FilteredAccess new_access = FilteredAccess::matches_nothing();
        [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            (
                [&]<std::size_t I>(std::integral_constant<std::size_t, I>) {
                    using F                     = std::tuple_element_t<I, std::tuple<Fs...>>;
                    FilteredAccess intermediate = access;
                    WorldQuery<F>::update_access(std::get<I>(state), intermediate);
                    new_access.access_mut().merge(intermediate.access());
                    new_access.append_or(intermediate);
                }(std::integral_constant<std::size_t, Is>{}),
                ...);
        }(std::index_sequence_for<Fs...>{});
        new_access.required_mut() = std::move(access.required());
        access                    = std::move(new_access);
    }
    static State init_state(World& world) {
        return [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            return std::make_tuple(WorldQuery<Fs>::init_state(world)...);
        }(std::index_sequence_for<Fs...>{});
    }
    static std::optional<State> get_state(const Components& components) {
        return [&]<std::size_t... Is>(std::index_sequence<Is...>) -> std::optional<State> {
            std::tuple<std::optional<typename WorldQuery<Fs>::State>...> states{
                WorldQuery<Fs>::get_state(components)...};
            bool all_found = (true && ... && (std::get<Is>(states).has_value()));
            if (all_found) {
                return std::make_tuple(std::move(*std::get<Is>(states))...);
            } else {
                return std::nullopt;
            }
        }(std::index_sequence_for<Fs...>{});
    }
    static bool matches_component_set(const State& state, internal::contains_component_fn auto&& contains_component) {
        return [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            return false || (WorldQuery<Fs>::matches_component_set(std::get<Is>(state), contains_component) || ...);
        }(std::index_sequence_for<Fs...>{});
    }
};
static_assert(internal::world_query<Or<With<int>, Without<float>>>);

template <query_filter... Fs>
struct QueryFilter<Or<Fs...>> {
    constexpr static inline bool archetypal = true && (QueryFilter<Fs>::archetypal && ...);
    static bool filter_fetch(WorldQuery<Or<Fs...>>::Fetch& fetch, Entity entity, TableRow row) {
        return [&]<std::size_t... Is>(std::index_sequence<Is...>) {
            return false || ((std::get<Is>(fetch).matches &&
                              QueryFilter<Fs>::filter_fetch(std::get<Is>(fetch).fetch, entity, row)) ||
                             ...);
        }(std::index_sequence_for<Fs...>{});
    }
};
static_assert(query_filter<Or<With<int>, Without<float>>>);

/** @brief Change-detection filter: matches entities whose component T was added
 *  (i.e. first tick) since the system last ran.
 *  @tparam T Component type. */
EPIX_EXPORT template <typename T>
struct Added;

template <typename T>
    requires(!std::is_reference_v<T> && !std::is_const_v<T>)
struct WorldQuery<Added<T>> {
    struct Fetch {
        union {
            const Dense* table_dense = nullptr;
            const ComponentSparseSet* sparse_set;
        };
        TypeId component_id;
        bool is_sparse_set = false;
        Tick last_run;
        Tick this_run;
    };
    struct State {
        TypeId component_id;
        StorageType storage_type;
    };
    static Fetch init_fetch(World& world, const State& state, Tick last_run, Tick this_run) {
        Fetch fetch{.table_dense   = nullptr,
                    .component_id  = state.component_id,
                    .is_sparse_set = state.storage_type == StorageType::SparseSet,
                    .last_run      = last_run,
                    .this_run      = this_run};
        if (fetch.is_sparse_set) {
            // MSVC optional::transform cannot handle optional<reference_wrapper>
            // (reference_wrapper is not default-constructible); unwrap manually.
            fetch.sparse_set = nullptr;
            if (auto set = internal::world_storage(world).sparse_sets.get(state.component_id)) {
                fetch.sparse_set = &set->get();
            }
        }
        return fetch;
    }
    static void set_archetype(Fetch& fetch, const State& state, const Archetype& archetype, Table& table) {
        if (state.storage_type == StorageType::Table) {
            fetch.table_dense   = &table.get_dense(state.component_id).value().get();
            fetch.is_sparse_set = false;
        }
    }
    // static void set_table(Fetch& fetch, State& state, const Table& table) {
    //     if (state.storage_type == StorageType::Table) {
    //         fetch.table_dense   = &table.get_dense(state.component_id).value().get();
    //         fetch.is_sparse_set = false;
    //     }
    // }
    static void set_access(State& state, const FilteredAccess& access) noexcept {}
    static void update_access(const State& state, FilteredAccess& access) {
        assert(access.access().has_component_write(state.component_id) &&
               "Added<T> conflicts with a previous access in this query. Shared access cannot coincide with exclusive "
               "access.");
        access.add_component_read(state.component_id);
    }
    static State init_state(World& world) {
        return State{.component_id = internal::world_registrator(world).register_component<T>(),
                     .storage_type = storage_type_of<T>()};
    }
    static std::optional<State> get_state(const Components& components) {
        return components.get_id<T>()
            .and_then(&Components::get_info)
            .transform([](const internal::ComponentInfo& info) {
                return State{.component_id = info.type_id(), .storage_type = info.storage_type()};
            });
    }
    static bool matches_component_set(const State& state, internal::contains_component_fn auto&& contains_component) {
        return contains_component(state.component_id);
    }
};
static_assert(internal::world_query<Added<int>>);

template <typename T>
    requires(!std::is_reference_v<T> && !std::is_const_v<T>)
struct QueryFilter<Added<T>> {
    constexpr static inline bool archetypal = false;
    static bool filter_fetch(WorldQuery<Added<T>>::Fetch& fetch, Entity entity, TableRow row) {
        Tick added;
        if (fetch.is_sparse_set) {
            added = fetch.sparse_set->get_added_tick(entity).value().get();
        } else if (fetch.table_dense != nullptr) {
            added = fetch.table_dense->get_added_tick(row).value().get();
        } else {
            return false;
        }
        return added.newer_than(fetch.last_run, fetch.this_run);
    }
};
static_assert(query_filter<Added<int>>);

/** @brief Change-detection filter: matches entities whose component T was mutated
 *  since the system last ran.
 *  @tparam T Component type. */
EPIX_EXPORT template <typename T>
struct Modified;

template <typename T>
    requires(!std::is_reference_v<T> && !std::is_const_v<T>)
struct WorldQuery<Modified<T>> : WorldQuery<Added<T>> {};
static_assert(internal::world_query<Modified<int>>);

template <typename T>
    requires(!std::is_reference_v<T> && !std::is_const_v<T>)
struct QueryFilter<Modified<T>> {
    constexpr static inline bool archetypal = false;
    static bool filter_fetch(WorldQuery<Modified<T>>::Fetch& fetch, Entity entity, TableRow row) {
        Tick modified;
        if (fetch.is_sparse_set) {
            modified = fetch.sparse_set->get_modified_tick(entity).value().get();
        } else if (fetch.table_dense != nullptr) {
            modified = fetch.table_dense->get_modified_tick(row).value().get();
        } else {
            return false;
        }
        return modified.newer_than(fetch.last_run, fetch.this_run);
    }
};
static_assert(query_filter<Modified<int>>);

template <typename T>
concept archetype_filter = query_filter<T> && T::archetypal;
}  // namespace epix::ecs
