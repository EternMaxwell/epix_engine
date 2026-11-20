#include <gtest/gtest.h>

#include <epix/ecs.hpp>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <tuple>
#include <utility>

namespace {
struct X {
    int v = 0;
};
}  // namespace

TEST(ecs, query_state) {
    using namespace epix::ecs;

    World wc{};

    // QueryState::create_uninit should work even when no components are registered
    auto qs_uninit = QueryState<std::tuple<>>::create_uninit(wc);

    // create should also work and not throw
    auto qs = QueryState<std::tuple<>>::create(wc);

    // create_from_const_uninit and create_from_const should return value when no components referenced
    auto qs_const_uninit = QueryState<std::tuple<>>::create_from_const_uninit(wc);
    EXPECT_TRUE(qs_const_uninit.has_value());
    auto qs_const = QueryState<std::tuple<>>::create_from_const(wc);
    EXPECT_TRUE(qs_const.has_value());
}

TEST(ecs, world_identity_follows_data_through_moves) {
    using namespace epix::ecs;
    static_assert(!std::is_constructible_v<World, WorldId>);
    World source{};
    World unrelated{};
    const auto id = source.id();
    const auto old_unrelated_id = unrelated.id();
    ASSERT_NE(id, old_unrelated_id);
    const auto entity = source.spawn(X{42}).id();
    auto query = QueryState<const X&>::create(source);
    auto unrelated_query = QueryState<const X&>::create(unrelated);
    EXPECT_THROW(query.get(unrelated, entity), std::runtime_error);

    World moved(std::move(source));
    EXPECT_EQ(moved.id(), id);
    auto value = query.get(moved, entity);
    ASSERT_TRUE(value);
    EXPECT_EQ(value->get().v, 42);

    unrelated = std::move(moved);
    EXPECT_EQ(unrelated.id(), id);
    value = query.get(unrelated, entity);
    ASSERT_TRUE(value);
    EXPECT_EQ(value->get().v, 42);
    EXPECT_THROW(unrelated_query.get(unrelated, entity), std::runtime_error);

    source = World{};
    EXPECT_NE(source.id(), id);
    EXPECT_NE(source.id(), old_unrelated_id);
}
