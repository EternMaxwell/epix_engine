#pragma once

#ifndef EPIX_CXX_MODULE
#include <epix/common.hpp>
#include <epix/ecs.hpp>
#include <span>
#include <vector>
#endif

namespace epix::render {
// Edit either endpoint by inserting a replacement component, so the ECS hooks run.
namespace detail {
struct RelationHooks;
}

EPIX_EXPORT class EPIX_API InViews {
   public:
    explicit InViews(std::vector<ecs::Entity> views = {});
    bool contains(ecs::Entity view) const;
    std::span<const ecs::Entity> views() const noexcept { return ids_; }
    static void on_replace(ecs::World&, ecs::HookContext);
    static void on_insert(ecs::World&, ecs::HookContext);

   private:
    std::vector<ecs::Entity> ids_;
    friend struct detail::RelationHooks;
};

EPIX_EXPORT class EPIX_API ViewEntities {
   public:
    explicit ViewEntities(std::vector<ecs::Entity> entities = {});
    bool contains(ecs::Entity entity) const;
    std::span<const ecs::Entity> entities() const noexcept { return ids_; }
    static void on_replace(ecs::World&, ecs::HookContext);
    static void on_insert(ecs::World&, ecs::HookContext);

   private:
    std::vector<ecs::Entity> ids_;
    friend struct detail::RelationHooks;
};

EPIX_EXPORT struct InView {};

}  // namespace epix::render

namespace epix::ecs {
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
