#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <epix/ecs.hpp>
#include <format>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <print>
#include <ranges>
#include <string>
#include <type_traits>
#include <vector>

namespace {
struct C1 {
    int v = 0;
};
struct C2 {
    float f = 0.0f;
};
struct C3 {
    double d = 0.0;
};
struct resource1 {
    int a   = 42;
    float b = 10.0f;
};
}  // namespace
template <>
struct epix::ecs::sparse_component<C3> : std::true_type {};

using namespace epix::ecs;

namespace {
void func2(Query<Item<Entity, Opt<const C1&>, Opt<const C2&>, Opt<const C3&>>> query, Res<resource1> res1) {
    // std::println(std::cout, "sys2 running");
    std::array<std::size_t, 3> counts = {0, 0, 0};
    for (auto&& [id, c1_opt, c2_opt, c3_opt] : query.iter()) {
        // opt of reference are of type std::optional<std::reference_wrapper<const T>>
        std::println(std::cout, "entity {}: C1: {}, C2: {}, C3: {}", id.index,
                     c1_opt.transform([](const C1& c1) { return std::to_string(c1.v); }).value_or("null"),
                     c2_opt.transform([](const C2& c2) { return std::to_string(c2.f); }).value_or("null"),
                     c3_opt.transform([](const C3& c3) { return std::to_string(c3.d); }).value_or("null"));
        counts[0] += static_cast<std::size_t>(c1_opt.has_value());
        counts[1] += static_cast<std::size_t>(c2_opt.has_value());
        counts[2] += static_cast<std::size_t>(c3_opt.has_value());
    }
    EXPECT_EQ(counts[0], 2);  // two entities with C1
    EXPECT_EQ(counts[1], 2);  // two entities with C2
    EXPECT_EQ(counts[2], 2);  // two entities with C3
    EXPECT_EQ(res1->a, 42);
    EXPECT_EQ(res1->b, 10.0f);
    // std::println(std::cout, "resource1: a = {}, b = {}", res1->a, res1->b);
}
}  // namespace

TEST(ecs, WorldIdSystemParamReadsTheCurrentWorldIdentityWithoutAccess) {
    World original{};
    World independent{};
    const auto original_id = original.id();
    ASSERT_NE(original_id, independent.id());

    auto system = make_system_unique([](WorldId id) { return id; });
    const auto access = system->initialize(original);
    EXPECT_FALSE(access.combined_access().has_any_read());
    EXPECT_FALSE(access.combined_access().has_any_write());
    EXPECT_FALSE(system->is_exclusive());
    EXPECT_FALSE(system->is_deferred());

    const auto before_move = system->run({}, original);
    ASSERT_TRUE(before_move.has_value());
    EXPECT_EQ(*before_move, original_id);

    World moved(std::move(original));
    const auto after_move = system->run({}, moved);
    ASSERT_TRUE(after_move.has_value());
    EXPECT_EQ(*after_move, original_id);

    const auto other = system->run({}, independent);
    ASSERT_TRUE(other.has_value());
    EXPECT_EQ(*other, independent.id());
}

TEST(ecs, system) {
    World world{};

    int counter  = 0;
    auto lambda1 = [&](World& world) {
        // std::println(std::cout, "sys1 running");
        world.spawn().insert(C1{10}, C2{3.14f});
        world.spawn().insert(C1{20}, C3{2.718});
        world.spawn().insert(C2{1.618f}, C3{0.5772});
        world.init_resource<resource1>();
        ++counter;
        return 123;
    };
    // simple function system with an empty-tuple input and a return value
    auto sys  = make_system_unique(lambda1);
    auto sys2 = make_system_unique(func2);

    // std::println(std::cout, "system names:\n\t sys1: {}\n\t sys2: {}", sys->name(), sys2->name());
    // std::println(std::cout, "default sets:\n\t sys1: {}\n\t sys2: {}",
    //              sys->default_sets() | std::views::transform([](const SystemSetLabel& label) {
    //                  return std::format("(type: {}, extra: {})", label.type_index().name(), label.extra());
    //              }),
    //              sys2->default_sets() | std::views::transform([](const SystemSetLabel& label) {
    //                  return std::format("(type: {}, extra: {})", label.type_index().name(), label.extra());
    //              }));
    EXPECT_NE(sys->default_sets()[0], sys2->default_sets()[0]);

    // initialize should succeed
    auto access  = sys->initialize(world);
    auto access2 = sys2->initialize(world);
    // std::println(std::cout, "Access conflicts: {}", access.get_conflicts(access2).to_string());
    auto conflict_ids = std::ranges::to<std::vector<TypeId>>(access.get_conflicts(access2).ids.iter_ones());
    auto registrator  = world.registrator();
    auto expected_ids =
        std::vector<TypeId>{registrator.register_component<C1>(), registrator.register_component<C2>(),
                            registrator.register_component<C3>(), registrator.register_resource<resource1>()};
    std::ranges::sort(expected_ids);
    EXPECT_EQ(conflict_ids, expected_ids);

    // run should call the function and return value
    auto res  = sys->run({}, world);
    auto res2 = sys2->run({}, world);
    EXPECT_TRUE(res.has_value());
    EXPECT_EQ(res.value(), 123);
    EXPECT_EQ(counter, 1);
}

TEST(ecs, SystemChangeTickMatchesFunctionSystemTicks) {
    World world{};
    std::vector<std::pair<Tick, Tick>> observed;
    auto system = make_system_unique([&](SystemChangeTick ticks) {
        observed.emplace_back(ticks.last_run(), ticks.this_run());
    });

    system->initialize(world);
    const auto initial_last_run = system->get_last_run();

    ASSERT_TRUE(system->run({}, world).has_value());
    ASSERT_EQ(observed.size(), 1u);
    EXPECT_EQ(observed[0].first.get(), initial_last_run.get());
    EXPECT_EQ(system->get_last_run().get(), observed[0].second.get());

    ASSERT_TRUE(system->run({}, world).has_value());
    ASSERT_EQ(observed.size(), 2u);
    EXPECT_EQ(observed[1].first.get(), observed[0].second.get());
    EXPECT_EQ(system->get_last_run().get(), observed[1].second.get());
}
