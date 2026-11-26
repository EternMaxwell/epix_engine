#include <gtest/gtest.h>

#include <concepts>
#include <epix/render/views.hpp>
#include <ranges>
#include <stdexcept>

using namespace epix::ecs;
using namespace epix::render;
static_assert(QueryData<ViewEntities>::readonly);
static_assert(std::same_as<QueryItem<ViewEntities>, ViewEntities>);
static_assert(std::same_as<std::ranges::range_reference_t<ViewEntities>, const Entity&>);

namespace {
// A marker makes the archetype eligible for Add observers. A global observer
// can then interrupt the private backlink insert without naming its type.
struct ObserveViewAdds {};

struct QueuedRemoval {
    Entity observer;
    static void on_remove(World& world, HookContext context) {
        auto observer = world.entity(context.entity).get<QueuedRemoval>()->get().observer;
        world.command_queue().push([owner = context.entity, observer](World& world) {
            // The callback must see the completed bundle removal. The insert
            // flushes the normal queue reentrantly, including this nested work.
            EXPECT_FALSE(world.entity(owner).contains<InViews>());
            EXPECT_FALSE(world.entity(owner).contains<QueuedRemoval>());
            world.command_queue().push([observer](World& world) {
                EXPECT_EQ(world.entity(observer).get<int>()->get(), 17);
                world.entity_mut(observer).insert(23);
            });
            world.entity_mut(observer).insert(17);
        });
    }
};
}  // namespace

TEST(view_relations, replacement_removal_and_despawn_are_reciprocal) {
    World world{};
    const auto left  = world.spawn().id();
    const auto right = world.spawn(0).id();
    world.entity_mut(right).insert(0);  // warm the unrelated, non-archetype-changing bundle
    const auto source = world.spawn(InViews{{left, right, left}}, QueuedRemoval{right}, 1).id();
    auto members = world.query<ViewEntities>();
    {
        const auto linked = members.get(world, left);
        ASSERT_TRUE(linked);
        EXPECT_EQ(linked->size(), 1u);
        EXPECT_EQ(*linked->begin(), source);
    }
    EXPECT_TRUE(members.get(world, right)->contains(source));
    ASSERT_TRUE(world.entity(source).get<InViews>());
    EXPECT_EQ(world.entity(source).get<InViews>()->get().views().size(), 2);

    auto qs = world.query_filtered<Item<Entity, const int&>, InView>();
    EXPECT_EQ(std::ranges::distance(qs.iter(world, left)), 1);
    EXPECT_EQ(std::ranges::distance(qs.iter(world, right)), 1);
    world.entity_mut(source).insert(InViews{{right}});
    EXPECT_FALSE(members.get(world, left).value().contains(source));
    EXPECT_TRUE(members.get(world, right).value().contains(source));
    world.entity_mut(source).insert(InViews{{left, right}});
    EXPECT_TRUE(members.get(world, left)->contains(source));

    // Lifecycle hooks queue structural work; do not perform it during removal.
    world.entity_mut(source).remove<InViews, QueuedRemoval>();
    EXPECT_FALSE(members.get(world, left).value().contains(source));
    EXPECT_FALSE(members.get(world, right).value().contains(source));
    EXPECT_EQ(world.entity(right).get<int>()->get(), 23);
    world.entity_mut(source).insert(InViews{{left}});
    ASSERT_TRUE(members.get(world, left)->contains(source));
    world.entity_mut(left).despawn();
    EXPECT_TRUE(world.entity(source).get<InViews>()->get().views().empty());
    const auto reused = world.spawn().id();
    ASSERT_EQ(reused.index, left.index);
    ASSERT_NE(reused, left);
    world.entity_mut(source).insert(InViews{{left, right}});  // stale generation is pruned
    EXPECT_FALSE(world.entity(source).get<InViews>()->get().contains(left));
    EXPECT_FALSE(members.get(world, reused));
    world.entity_mut(source).despawn();
    EXPECT_FALSE(members.get(world, right).value().contains(source));
}

TEST(view_relations, clearing_a_view_unlinks_all_members_and_preserves_other_views) {
    World world{};
    const auto left   = world.spawn().id();
    const auto right  = world.spawn().id();
    const auto source = world.spawn(InViews{{left, right}}).id();
    world.entity_mut(left).insert(InViews{{left, right}});
    auto members = world.query<ViewEntities>();
    ASSERT_EQ(members.get(world, left).value().size(), 2u);

    world.entity_mut(left).clear();
    EXPECT_FALSE(members.get(world, left));
    EXPECT_FALSE(members.get(world, right).value().contains(left));
    EXPECT_TRUE(members.get(world, right).value().contains(source));
    ASSERT_TRUE(world.entity(source).get<InViews>());
    EXPECT_FALSE(world.entity(source).get<InViews>()->get().contains(left));
    EXPECT_TRUE(world.entity(source).get<InViews>()->get().contains(right));

    world.entity_mut(source).insert(InViews{{left, right}});
    EXPECT_TRUE(members.get(world, left).value().contains(source));
}

TEST(view_relations, observer_failure_leaves_other_backlinks_for_the_next_flush) {
    World world{};
    const auto first  = world.spawn(ObserveViewAdds{}).id();
    const auto second = world.spawn().id();
    const auto owner  = world.spawn().id();
    auto members = world.query<ViewEntities>();
    world.add_observer([](On<Add, ObserveViewAdds>) {});
    world.add_observer([&](On<Add> event, Commands commands) {
        if (event->entity == first)
            commands.queue([](World&) { throw std::runtime_error("interrupted backlink insert"); });
    });
    EXPECT_THROW(world.entity_mut(owner).insert(InViews{{first, second}}), std::runtime_error);
    ASSERT_NO_THROW(world.flush());
    for (auto view : {first, second}) {
        ASSERT_TRUE(members.get(world, view));
        EXPECT_TRUE(members.get(world, view)->contains(owner));
        EXPECT_TRUE(world.entity(owner).get<InViews>()->get().contains(view));
    }
}

TEST(view_relations, reentrant_observer_cannot_publish_a_stale_backlink) {
    for (int mutation : {0, 1, 2}) {
        SCOPED_TRACE(mutation);
        World world{};
        // First requires structural insertion of a backlink; second only
        // mutates a collection and would not queue any further cleanup.
        const auto first       = world.spawn(ObserveViewAdds{}).id();
        const auto second      = world.spawn().id();
        const auto owner       = world.spawn().id();
        const auto replacement = world.spawn().id();
        const auto other       = world.spawn(InViews{{second}}).id();
        auto members           = world.query<ViewEntities>();
        int observed           = 0;
        world.add_observer([](On<Add, ObserveViewAdds>) {});
        world.add_observer([&](On<Add> event, Commands commands) {
            if (event->entity != first) return;
            ++observed;
            if (mutation == 0) commands.entity(owner).despawn();
            if (mutation == 1) commands.entity(owner).remove<InViews>();
            if (mutation == 2) commands.entity(owner).insert(InViews{{replacement}});
        });
        world.entity_mut(owner).insert(InViews{{first, second}});
        EXPECT_EQ(observed, 1);
        EXPECT_FALSE(members.get(world, first).value().contains(owner));
        EXPECT_FALSE(members.get(world, second)->contains(owner));
        EXPECT_TRUE(members.get(world, second)->contains(other));
        if (mutation == 0) {
            EXPECT_FALSE(world.get_entity(owner));
        } else if (mutation == 1) {
            EXPECT_FALSE(world.entity(owner).contains<InViews>());
        } else {
            const auto side = world.entity(owner).get<InViews>();
            ASSERT_TRUE(side);
            EXPECT_EQ(side->get().views().size(), 1);
            EXPECT_TRUE(side->get().contains(replacement));
            EXPECT_TRUE(members.get(world, replacement).value().contains(owner));
        }
    }
}
