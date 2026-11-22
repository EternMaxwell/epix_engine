#include <gtest/gtest.h>

#include <epix/ecs.hpp>
#include <stdexcept>
#include <tuple>
#include <type_traits>

using namespace epix::ecs;

namespace {
struct ParamSetResourceA {
    int value = 11;
};
struct ParamSetResourceB {
    int value = 22;
};
}  // namespace

// Bevy's `ParamSet` exists for parameters that conflict with each other, so it
// exposes exactly one member per accessor: `p0()..p7()` each take `&mut self`
// and the documentation states "No other parameters may be accessed while this
// one is active" (system_param.rs:728-744). Epix enforces the same one-at-a-time
// discipline by taking an invocable, and deliberately provides no accessor that
// returns several members simultaneously - the previous tuple-returning `get()`
// allowed a read and a write of the same component type to be live at once.
TEST(ParamSet, ExposesOneMemberAtATime) {
    using Params = ParamSet<Res<ParamSetResourceA>, ResMut<ParamSetResourceB>>;
    static_assert(system_param<Params>);

    // Each member is fetched inside its own callback, which is how Bevy's
    // one-at-a-time rule is expressed in C++. There is deliberately no
    // accessor that returns several members at once: every `get` overload
    // requires an explicit index, so `params.get()` has no candidate.
    static_assert(requires(Params& params) {
        params.get<0>([](Res<ParamSetResourceA>) {});
        params.get<1>([](ResMut<ParamSetResourceB>) {});
    });
    static_assert(requires(Params& params) {
        params.get<0>([](auto& a) { (void)a; });
    });
    // Read-only members are also reachable through a const ParamSet.
    static_assert(requires(const ParamSet<Res<ParamSetResourceA>>& params) {
        params.get<0>([](Res<ParamSetResourceA>) {});
    });
}

TEST(ParamSet, AppliesMutationsThroughIndividualMembers) {
    World world{};
    world.insert_resource(ParamSetResourceA{1});
    world.insert_resource(ParamSetResourceB{2});

    int observed_a = 0;
    auto system =
        make_system_unique([&observed_a](ParamSet<Res<ParamSetResourceA>, ResMut<ParamSetResourceB>> params) {
            params.get<0>([&observed_a](Res<ParamSetResourceA> a) { observed_a = a->value; });
            params.get<1>([](ResMut<ParamSetResourceB> b) { b->value = 7; });
        });
    system->initialize(world);
    ASSERT_TRUE(system->run({}, world).has_value());
    EXPECT_EQ(observed_a, 1);
    EXPECT_EQ(world.resource<ParamSetResourceB>().value, 7);
}

TEST(ParamSet, SupportsReferenceReturningParamsAndWorldAccess) {
    World world{};

    std::size_t count = 0;
    auto mut_system   = make_system_unique([&count](ParamSet<World&, Query<Entity>> params) {
        params.get<0>([](World& w) { w.spawn(ParamSetResourceA{5}); });
        params.get<1>([&count](Query<Entity> q) { count = q.iter().size(); });
    });
    mut_system->initialize(world);
    ASSERT_TRUE(mut_system->run({}, world).has_value());
    EXPECT_EQ(count, 1u);

    std::size_t world_count    = 0;
    std::size_t entities_count = 0;
    auto ro_system = make_system_unique([&](ParamSet<const World&, const Entities&> params) {
        const auto& const_params = params;
        const_params.get<0>([&](const World& w) { world_count = w.entities().size(); });
        const_params.get<1>([&](const Entities& e) { entities_count = e.size(); });
    });
    ro_system->initialize(world);
    ASSERT_TRUE(ro_system->run({}, world).has_value());
    EXPECT_EQ(world_count, 1u);
    EXPECT_EQ(entities_count, 1u);
}

TEST(ParamSet, WorldExclusiveParamRejectsIntraSystemAliasing) {
    World world{};

    EXPECT_THROW(make_system_unique([](World&, Query<Entity>) {})->initialize(world), std::runtime_error);
    EXPECT_THROW(make_system_unique([](Query<Entity>, World&) {})->initialize(world), std::runtime_error);
    EXPECT_THROW(make_system_unique([](World&, Single<Entity, Filter<>>) {})->initialize(world), std::runtime_error);
    EXPECT_THROW(make_system_unique([](Single<Entity, Filter<>>, World&) {})->initialize(world), std::runtime_error);
    EXPECT_THROW(make_system_unique([](World&, const Entities&) {})->initialize(world), std::runtime_error);
    EXPECT_THROW(make_system_unique([](const Entities&, World&) {})->initialize(world), std::runtime_error);
    EXPECT_THROW(make_system_unique([](World&, Commands) {})->initialize(world), std::runtime_error);
    EXPECT_THROW(make_system_unique([](Commands, World&) {})->initialize(world), std::runtime_error);
    EXPECT_THROW(make_system_unique([](ParamSet<World&, Query<Entity>>, Query<Entity>) {})->initialize(world),
                 std::runtime_error);
    EXPECT_THROW(make_system_unique([](Query<Entity>, ParamSet<World&, Query<Entity>>) {})->initialize(world),
                 std::runtime_error);

    auto ro_q    = make_system_unique([](const World&, Query<Entity>) {});
    auto ro_e    = make_system_unique([](const World&, const Entities&) {});
    auto ro_cmd  = make_system_unique([](const World&, Commands) {});
    auto w_local = make_system_unique([](World&, Local<int>) {});
    auto w_id    = make_system_unique([](World&, WorldId) {});
    auto w_tick  = make_system_unique([](World&, SystemChangeTick) {});
    auto ps_ent  = make_system_unique([](ParamSet<World&, const Entities&> p) {
        p.get<0>([](World& w) { w.spawn(ParamSetResourceA{9}); });
        p.get<1>([](const Entities& e) { EXPECT_GE(e.size(), 1u); });
    });
    auto ps_cmd  = make_system_unique([](ParamSet<World&, Commands> p) {
        p.get<0>([](World&) {});
        p.get<1>([](Commands cmd) { cmd.spawn(ParamSetResourceA{10}); });
    });

    for (auto* sys : {ro_q.get(), ro_e.get(), ro_cmd.get(), w_local.get(), w_id.get(), w_tick.get(), ps_ent.get(),
                      ps_cmd.get()}) {
        EXPECT_NO_THROW(sys->initialize(world));
        EXPECT_TRUE(sys->run({}, world).has_value());
    }
    EXPECT_GE(world.entities().size(), 2u);

    auto world_only = make_system_unique([](World&) {});
    auto query_ent  = make_system_unique([](Query<Entity>) {});
    const auto aw   = world_only->initialize(world);
    const auto aq   = query_ent->initialize(world);
    EXPECT_FALSE(aq.combined_access().has_any_component_read());
    EXPECT_TRUE(aq.combined_access().has_entities_read());
    EXPECT_FALSE(aw.is_compatible(aq));
    EXPECT_FALSE(aq.is_compatible(aw));
    EXPECT_TRUE(aw.get_conflicts(aq).all);
    EXPECT_TRUE(aq.get_conflicts(aw).all);
}
