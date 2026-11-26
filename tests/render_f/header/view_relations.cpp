#include <gtest/gtest.h>

#include <epix/render/views.hpp>
#include <stdexcept>

using namespace epix::ecs;
using namespace epix::render;
namespace {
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
    const auto left  = world.spawn(ViewEntities{}).id();
    const auto right = world.spawn(ViewEntities{}, 0).id();
    world.entity_mut(right).insert(0);  // warm the unrelated, non-archetype-changing bundle
    const auto source = world.spawn(InViews{{left, right, left}}, QueuedRemoval{right}, 1).id();
    EXPECT_TRUE(world.entity(left).get<ViewEntities>()->get().contains(source));
    EXPECT_TRUE(world.entity(right).get<ViewEntities>()->get().contains(source));
    ASSERT_TRUE(world.entity(source).get<InViews>());
    EXPECT_EQ(world.entity(source).get<InViews>()->get().views().size(), 2);

    auto qs = world.query_filtered<Item<Entity, const int&>, InView>();
    EXPECT_EQ(std::ranges::distance(qs.iter(world, left)), 1);
    EXPECT_EQ(std::ranges::distance(qs.iter(world, right)), 1);
    world.entity_mut(source).insert(InViews{{right}});
    EXPECT_FALSE(world.entity(left).get<ViewEntities>()->get().contains(source));
    EXPECT_TRUE(world.entity(right).get<ViewEntities>()->get().contains(source));
    world.entity_mut(left).insert(ViewEntities{{source}});
    EXPECT_TRUE(world.entity(source).get<InViews>()->get().contains(left));

    // Lifecycle hooks queue structural work; do not perform it during removal.
    world.entity_mut(source).remove<InViews, QueuedRemoval>();
    EXPECT_FALSE(world.entity(left).get<ViewEntities>()->get().contains(source));
    EXPECT_FALSE(world.entity(right).get<ViewEntities>()->get().contains(source));
    EXPECT_EQ(world.entity(right).get<int>()->get(), 23);
    world.entity_mut(left).insert(ViewEntities{{source}});
    ASSERT_TRUE(world.entity(source).get<InViews>()->get().contains(left));
    world.entity_mut(left).despawn();
    EXPECT_TRUE(world.entity(source).get<InViews>()->get().views().empty());
    world.entity_mut(source).insert(InViews{{left, right}});  // stale generation is pruned
    EXPECT_FALSE(world.entity(source).get<InViews>()->get().contains(left));
    world.entity_mut(source).despawn();
    EXPECT_FALSE(world.entity(right).get<ViewEntities>()->get().contains(source));
}

TEST(view_relations, observer_failure_leaves_other_backlinks_for_the_next_flush) {
    World world{};
    const auto first  = world.spawn().id();
    const auto second = world.spawn().id();
    const auto owner  = world.spawn().id();
    world.add_observer([&](On<Add, ViewEntities> event, Commands commands) {
        if (event->entity == first)
            commands.queue([](World&) { throw std::runtime_error("interrupted backlink insert"); });
    });
    EXPECT_THROW(world.entity_mut(owner).insert(InViews{{first, second}}), std::runtime_error);
    ASSERT_NO_THROW(world.flush());
    for (auto view : {first, second}) {
        ASSERT_TRUE(world.entity(view).contains<ViewEntities>());
        EXPECT_TRUE(world.entity(view).get<ViewEntities>()->get().contains(owner));
        EXPECT_TRUE(world.entity(owner).get<InViews>()->get().contains(view));
    }
}

TEST(view_relations, reentrant_observer_cannot_publish_a_stale_backlink) {
    for (int mutation : {0, 1, 2}) {
        SCOPED_TRACE(mutation);
        World world{};
        // First requires structural insertion of a backlink; second only
        // mutates a collection and would not queue any further cleanup.
        const auto first       = world.spawn().id();
        const auto second      = world.spawn(ViewEntities{}).id();
        const auto owner       = world.spawn().id();
        const auto replacement = world.spawn(ViewEntities{}).id();
        int observed           = 0;
        world.add_observer([&](On<Add, ViewEntities> event, Commands commands) {
            if (event->entity != first) return;
            ++observed;
            if (mutation == 0) commands.entity(owner).despawn();
            if (mutation == 1) commands.entity(owner).remove<InViews>();
            if (mutation == 2) commands.entity(owner).insert(InViews{{replacement}});
        });
        world.entity_mut(owner).insert(InViews{{first, second}});
        EXPECT_EQ(observed, 1);
        EXPECT_FALSE(world.entity(first).get<ViewEntities>()->get().contains(owner));
        EXPECT_FALSE(world.entity(second).get<ViewEntities>()->get().contains(owner));
        if (mutation == 0) {
            EXPECT_FALSE(world.get_entity(owner));
        } else if (mutation == 1) {
            EXPECT_FALSE(world.entity(owner).contains<InViews>());
        } else {
            const auto side = world.entity(owner).get<InViews>();
            ASSERT_TRUE(side);
            EXPECT_EQ(side->get().views().size(), 1);
            EXPECT_TRUE(side->get().contains(replacement));
            EXPECT_TRUE(world.entity(replacement).get<ViewEntities>()->get().contains(owner));
        }
    }
}
