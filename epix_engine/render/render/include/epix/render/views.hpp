#pragma once

#ifndef EPIX_CXX_MODULE
#include <cstddef>
#include <epix/common.hpp>
#include <epix/ecs.hpp>
#include <span>
#include <unordered_set>
#include <vector>
#endif

namespace epix::render {
namespace detail {
struct ViewMembers;
}

// Insert, replace, or remove this component to change an entity's view membership.
// Replacing the value through a mutable reference bypasses the relation hooks.
EPIX_EXPORT class EPIX_API InViews {
   public:
    explicit InViews(std::vector<ecs::Entity> views = {});
    bool contains(ecs::Entity view) const;
    std::span<const ecs::Entity> views() const noexcept { return ids_; }
    static void on_add(ecs::World&, ecs::HookContext);
    static void on_replace(ecs::World&, ecs::HookContext);

   private:
    std::vector<ecs::Entity> ids_;
    friend struct detail::ViewMembers;
};

// Query<ViewEntities> yields a borrowed read-only range on each view. Iteration
// order is unspecified. Do not retain it across structural changes to the world.
EPIX_EXPORT class ViewEntities {
   public:
    auto begin() const noexcept { return ids_->begin(); }
    auto end() const noexcept { return ids_->end(); }
    std::size_t size() const noexcept { return ids_->size(); }
    bool contains(ecs::Entity entity) const { return ids_->contains(entity); }

   private:
    explicit ViewEntities(const std::unordered_set<ecs::Entity>& ids) noexcept : ids_(&ids) {}
    const std::unordered_set<ecs::Entity>* ids_;
    friend struct ecs::QueryData<ViewEntities>;
};

EPIX_EXPORT struct InView {};

}  // namespace epix::render

namespace epix::ecs {
EPIX_EXPORT template <>
struct WorldQuery<render::ViewEntities> {
    using State = TypeId;
    using Fetch = const Dense*;
    EPIX_API static State init_state(World& world);
    EPIX_API static std::optional<State> get_state(const Components& components);
    static Fetch init_fetch(World&, State, Tick, Tick) noexcept { return nullptr; }
    static void set_archetype(Fetch& column, State id, const Archetype&, const Table& table) {
        column = &table.get_dense(id).value().get();
    }
    static void set_access(State&, const FilteredAccess&) noexcept {}
    static void update_access(State id, FilteredAccess& access) { access.add_component_read(id); }
    static bool matches_component_set(State id, auto&& contains) { return contains(id); }
};

EPIX_EXPORT template <>
struct QueryData<render::ViewEntities> {
    using Item = render::ViewEntities;
    using ReadOnly = Item;
    static constexpr bool readonly = true;
    EPIX_API static Item fetch(const Dense* column, Entity, TableRow row);
};

EPIX_EXPORT template <>
struct WorldQuery<render::InView> : WorldQuery<const render::InViews&> {
    using Base = WorldQuery<const render::InViews&>;
    using Args = Entity;
    struct Fetch {
        Base::Fetch membership;
        Entity view;
    };
    static Fetch init_fetch(World& world, const State& state, Tick last, Tick now, Args view) {
        return {Base::init_fetch(world, state, last, now), view};
    }
    static void set_archetype(Fetch& fetch, const State& state, const Archetype& archetype, Table& table) {
        Base::set_archetype(fetch.membership, state, archetype, table);
    }
};
EPIX_EXPORT template <>
struct QueryFilter<render::InView> {
    static constexpr bool archetypal = false;
    static bool filter_fetch(WorldQuery<render::InView>::Fetch& fetch, Entity entity, TableRow row) {
        return QueryData<const render::InViews&>::fetch(fetch.membership, entity, row).contains(fetch.view);
    }
};
}  // namespace epix::ecs
