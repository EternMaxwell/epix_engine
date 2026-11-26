#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <concepts>
#include <epix/ecs.hpp>
#include <ranges>
#include <stdexcept>
#include <string>
#include <utility>

namespace {
struct P {
    int a;
    P(int v) : a(v) {}
};

struct ArchetypalProbe {
    static inline std::size_t filter_calls = 0;
};

struct DynamicProbe {
    static inline std::size_t filter_calls = 0;
};
}  // namespace

namespace epix::ecs {
template <typename Probe>
struct ProbeWorldQuery {
    struct Fetch {};
    using State = std::tuple<>;

    static Fetch init_fetch(World&, const State&, Tick, Tick) noexcept { return {}; }
    static void set_archetype(Fetch&, const State&, const Archetype&, Table&) noexcept {}
    static void set_access(State&, const FilteredAccess&) noexcept {}
    static void update_access(const State&, FilteredAccess&) noexcept {}
    static State init_state(World&) noexcept { return {}; }
    static std::optional<State> get_state(const Components&) noexcept { return State{}; }
    static bool matches_component_set(const State&, internal::contains_component_fn auto&&) noexcept { return true; }
};

template <>
struct WorldQuery<ArchetypalProbe> : ProbeWorldQuery<ArchetypalProbe> {};
template <>
struct QueryFilter<ArchetypalProbe> {
    static constexpr bool archetypal = true;
    static bool filter_fetch(WorldQuery<ArchetypalProbe>::Fetch&, Entity, TableRow) noexcept {
        ++ArchetypalProbe::filter_calls;
        return true;
    }
};

template <>
struct WorldQuery<DynamicProbe> : ProbeWorldQuery<DynamicProbe> {};
template <>
struct QueryFilter<DynamicProbe> {
    static constexpr bool archetypal = false;
    static bool filter_fetch(WorldQuery<DynamicProbe>::Fetch&, Entity entity, TableRow) noexcept {
        ++DynamicProbe::filter_calls;
        return entity.index % 2 == 0;
    }
};
}  // namespace epix::ecs

using ArchetypalQueryRange = epix::ecs::QueryIter<epix::ecs::Entity, ArchetypalProbe>;
using DynamicQueryRange    = epix::ecs::QueryIter<epix::ecs::Entity, DynamicProbe>;
using MutableQueryRange    = epix::ecs::QueryIter<epix::ecs::Mut<P>, epix::ecs::Filter<>>;
static_assert(std::ranges::view<ArchetypalQueryRange>);
static_assert(std::ranges::borrowed_range<ArchetypalQueryRange>);
static_assert(std::ranges::input_range<ArchetypalQueryRange>);
static_assert(std::ranges::input_range<const ArchetypalQueryRange>);
static_assert(std::ranges::sized_range<ArchetypalQueryRange>);
static_assert(!std::ranges::common_range<ArchetypalQueryRange>);
static_assert(std::ranges::input_range<DynamicQueryRange>);
static_assert(!std::ranges::sized_range<DynamicQueryRange>);
static_assert(std::ranges::input_range<MutableQueryRange>);
static_assert(!std::ranges::range<const MutableQueryRange>);

TEST(ecs, query_iter) {
    using namespace epix::ecs;

    World wc{};

    // spawn a couple entities with P
    for (int i = 0; i < 5; ++i) {
        wc.spawn(make_bundle<P>(std::forward_as_tuple(i)));
        wc.spawn(make_bundle<std::string, P>(std::forward_as_tuple("entity"), std::forward_as_tuple(i)));
        wc.spawn(make_bundle<int>(std::forward_as_tuple(i)));
    }
    wc.flush();

    // Create QueryState for Ref<P>
    auto qs0 = wc.query<Entity>();
    auto qs1 = wc.query_filtered<Item<Entity, Opt<Mut<std::string>>>, Filter<With<P>, Without<int>>>();
    auto qs2 = wc.query<Mut<std::string>>();
    auto qs3 = wc.query_filtered<Item<Entity, Mut<P>>, Without<std::string>>();

    EXPECT_EQ(std::ranges::distance(qs0.iter(wc)), 15);
    EXPECT_EQ(std::ranges::distance(qs1.iter(wc)), 10);
    EXPECT_EQ(std::ranges::distance(qs2.iter(wc)), 5);
    EXPECT_EQ(std::ranges::distance(qs3.iter(wc)), 5);
}

TEST(ecs, query_iter_ranges_and_archetypal_fast_path) {
    using namespace epix::ecs;

    World world{};
    for (int i = 0; i < 5; ++i) {
        world.spawn(make_bundle<P>(std::forward_as_tuple(i)));
        world.spawn(make_bundle<std::string, P>(std::forward_as_tuple("entity"), std::forward_as_tuple(i)));
        world.spawn(make_bundle<int>(std::forward_as_tuple(i)));
    }
    world.flush();

    auto archetypal = world.query_filtered<Entity, ArchetypalProbe>();
    auto dynamic    = world.query_filtered<Entity, DynamicProbe>();

    ArchetypalProbe::filter_calls = 0;
    auto archetypal_range         = archetypal.iter(world);
    EXPECT_EQ(archetypal_range.size(), 15u);
    EXPECT_EQ(archetypal_range.max_remaining(), 15u);
    auto cursor = archetypal_range.begin();
    ASSERT_NE(cursor, archetypal_range.end());
    EXPECT_EQ(cursor.max_remaining(), 15u);
    auto independent_cursor = archetypal_range.begin();
    EXPECT_EQ(*cursor, *independent_cursor);
    ++cursor;
    EXPECT_NE(*cursor, *independent_cursor);
    EXPECT_EQ(cursor.max_remaining(), 14u);
    EXPECT_EQ(std::ranges::distance(archetypal_range), 15);
    EXPECT_EQ(
        std::ranges::distance(archetypal_range | std::views::transform([](Entity entity) { return entity.index; })),
        15);
    EXPECT_EQ(ArchetypalProbe::filter_calls, 0u);

    DynamicProbe::filter_calls = 0;
    auto dynamic_range         = dynamic.iter(world);
    EXPECT_EQ(dynamic_range.max_remaining(), 15u);
    EXPECT_EQ(std::ranges::distance(dynamic_range), 8);
    EXPECT_EQ(DynamicProbe::filter_calls, 15u);
}

TEST(ecs, query_archetype_follows_structural_moves) {
    using namespace epix::ecs;
    World world{};
    const auto moved = world.spawn(P{1}).id();
    const auto other = world.spawn(P{2}).id();
    const auto before = world.entity(moved).archetype().id();

    auto query = world.query<Item<Entity, const Archetype&, const P&>>();
    world.entity_mut(moved).insert(42);
    const auto after = world.entity(moved).archetype().id();
    ASSERT_NE(before, after);

    const World& readonly = world;
    auto archetypes = world.query<const Archetype&>();
    const auto entry = archetypes.get(readonly, moved);
    ASSERT_TRUE(entry);
    EXPECT_EQ(entry->get().id(), after);

    std::size_t count = 0;
    for (auto [entity, archetype, value] : query.iter(readonly)) {
        ++count;
        EXPECT_EQ(entity, value.a == 1 ? moved : other);
        EXPECT_EQ(archetype.id(), entity == moved ? after : before);
    }
    EXPECT_EQ(count, 2u);
}

namespace {
struct AtLeast {};
struct Scaled {};
struct RvalueScaled {};
struct ScaledSample {
    int value;
    epix::ecs::Tick last;
    epix::ecs::Tick now;
    bool operator==(const ScaledSample&) const = default;
};
}

namespace epix::ecs {
template <>
struct WorldQuery<AtLeast> : WorldQuery<const P&> {
    using Base = WorldQuery<const P&>;
    using Args = int;
    struct Fetch { Base::Fetch component; int minimum; };
    static Fetch init_fetch(World& world, const State& state, Tick last, Tick now, Args minimum) {
        return {Base::init_fetch(world, state, last, now), minimum};
    }
    static void set_archetype(Fetch& fetch, const State& state, const Archetype& archetype, Table& table) {
        Base::set_archetype(fetch.component, state, archetype, table);
    }
};
template <>
struct QueryFilter<AtLeast> {
    static constexpr bool archetypal = false;
    static bool filter_fetch(WorldQuery<AtLeast>::Fetch& fetch, Entity entity, TableRow row) {
        return QueryData<const P&>::fetch(fetch.component, entity, row).a >= fetch.minimum;
    }
};
template <>
struct WorldQuery<Scaled> : WorldQuery<AtLeast> {};
template <>
struct QueryData<Scaled> {
    using Item = int;
    using ReadOnly = Scaled;
    static constexpr bool readonly = true;
    static int fetch(WorldQuery<Scaled>::Fetch& fetch, Entity entity, TableRow row) {
        return QueryData<const P&>::fetch(fetch.component, entity, row).a * fetch.minimum;
    }
};
template <>
struct WorldQuery<RvalueScaled> : WorldQuery<const P&> {
    using Base = WorldQuery<const P&>;
    using Args = int;
    struct Fetch { Base::Fetch component; int scale; Tick last; Tick now; };
    static Fetch init_fetch(World& world, const State& state, Tick last, Tick now, Args&& scale) {
        return {Base::init_fetch(world, state, last, now), scale, last, now};
    }
    static void set_archetype(Fetch& fetch, const State& state, const Archetype& archetype, Table& table) {
        Base::set_archetype(fetch.component, state, archetype, table);
    }
};
template <>
struct QueryData<RvalueScaled> {
    using Item = ScaledSample;
    using ReadOnly = RvalueScaled;
    static constexpr bool readonly = true;
    static Item fetch(WorldQuery<RvalueScaled>::Fetch& fetch, Entity entity, TableRow row) {
        return {QueryData<const P&>::fetch(fetch.component, entity, row).a * fetch.scale, fetch.last, fetch.now};
    }
};
}  // namespace epix::ecs

template <typename Q>
concept CanIterWithoutArgs = requires(Q query) { query.iter(); };

TEST(ecs, query_runtime_args_are_per_call_and_preserve_matching_and_access) {
    using namespace epix::ecs;
    World world{};
    const auto low = world.spawn(P{2}).id();
    const auto high = world.spawn(P{7}).id();
    const auto other = world.spawn(9).id();
    auto state = world.query_filtered<Entity, AtLeast>();
    auto query = state.query(world);
    static_assert(!CanIterWithoutArgs<decltype(query)>);
    static_assert(!system_param<Single<Entity, AtLeast>>);
    static_assert(!std::ranges::sized_range<decltype(query.iter(1))>);

    auto all = query.iter(2);
    auto high_only = query.iter(7).begin();  // cursor outlives its temporary range
    auto copied = high_only;
    ASSERT_NE(high_only, std::default_sentinel);
    EXPECT_EQ(*high_only, high);
    EXPECT_EQ(std::ranges::distance(all), 2);
    EXPECT_EQ(*copied, high);
    EXPECT_TRUE(query.contains(low, 2));
    EXPECT_FALSE(query.contains(low, 3));
    EXPECT_FALSE(query.contains(other, 1));
    EXPECT_EQ(query.get_ro(high, 7), std::optional{high});
    EXPECT_EQ(state.get(std::as_const(world), high, 7), std::optional{high});
    EXPECT_FALSE(state.get_manual(world, low, 7));
    EXPECT_EQ(query.single(7), std::optional{high});
    EXPECT_FALSE(query.empty(7));
    EXPECT_TRUE(query.empty(8));
    EXPECT_TRUE(state.component_access().access().has_component_read(*world.components().get_valid_id<P>()));

    auto mutable_state = world.query_filtered<Item<Entity, int&>, Without<P>>();
    auto writable = mutable_state.query(world);
    EXPECT_EQ(std::get<1>(*writable.get_ro(other)), 9);
}

TEST(ecs, query_runtime_args_compose_by_position_for_data_opt_and_filters) {
    using namespace epix::ecs;
    World world{};
    const auto a = world.spawn(P{3}).id();
    const auto b = world.spawn(P{6}).id();
    const auto c = world.spawn(9).id();
    using Data = Item<Entity, Opt<Scaled>, Opt<Scaled>>;
    using Filters = Or<Filter<With<P>, AtLeast>, AtLeast, With<int>>;
    auto state = world.query_filtered<Data, Filters>();
    auto query = state.query(world);
    const auto scales = std::tuple{2, 4};
    const auto minima = std::tuple{10, 5};
    EXPECT_FALSE(query.get(a, scales, minima));
    auto row = query.get(b, scales, minima);
    ASSERT_TRUE(row);
    EXPECT_EQ(std::get<1>(*row), 12);
    EXPECT_EQ(std::get<2>(*row), 24);
    auto missing = query.get(c, scales, minima);
    ASSERT_TRUE(missing);
    EXPECT_FALSE(std::get<1>(*missing));
    EXPECT_FALSE(std::get<2>(*missing));
    EXPECT_EQ(std::ranges::distance(query.iter(scales, std::tuple{1, 2})), 3);
}

TEST(ecs, query_runtime_args_do_not_partition_writable_access) {
    using namespace epix::ecs;
    using Writable = Query<Item<P&>, AtLeast>;
    auto conflicting = make_system_unique([](Writable low, Writable high) {
        (void)low.iter(1);
        (void)high.iter(100);
    });
    World world{};
    EXPECT_THROW(conflicting->initialize(world), std::runtime_error);
}

TEST(ecs, query_runtime_args_convert_and_are_owned_by_iteration) {
    using namespace epix::ecs;
    struct Threshold {
        int value;
        operator int() const { return value; }
    } threshold{5};
    World world{};
    world.spawn(P{4});
    const auto above = world.spawn(P{6}).id();
    auto state = world.query_filtered<Entity, AtLeast>();
    auto query = state.query(world);
    auto view = query.iter(threshold);
    threshold.value = 7;
    EXPECT_TRUE(std::ranges::equal(view, std::array{above}));
    EXPECT_FALSE(query.get(above, threshold));
    EXPECT_EQ(query.get(above, Threshold{6}), std::optional{above});
}


TEST(ecs, query_data_args_survive_readonly_conversion_and_rvalue_leaf_init) {
    using namespace epix::ecs;
    World world{};
    const auto entity = world.spawn(P{7}).id();
    auto state = world.query<Item<P&, RvalueScaled>>();
    auto writable = state.query_with_ticks(world, Tick{3}, Tick{11});
    int scale = 2;
    auto row = writable.get(entity, scale);
    ASSERT_TRUE(row);
    EXPECT_EQ(std::get<1>(*row), (ScaledSample{14, Tick{3}, Tick{11}}));
    std::get<0>(*row).a = 9;

    auto readonly = writable.as_readonly();
    auto by_id = writable.get_ro(entity, scale);
    ASSERT_TRUE(by_id);
    static_assert(std::same_as<decltype(std::get<0>(*by_id)), const P&>);
    EXPECT_EQ(std::get<0>(*by_id).a, 9);
    EXPECT_EQ(std::get<1>(*by_id), (ScaledSample{18, Tick{3}, Tick{11}}));
    auto first = writable.single_ro(4);
    ASSERT_TRUE(first);
    EXPECT_EQ(std::get<1>(*first), (ScaledSample{36, Tick{3}, Tick{11}}));

    auto range = readonly.iter(scale);
    scale = 5;
    auto iter = range.begin();
    ASSERT_NE(iter, range.end());
    EXPECT_EQ(std::get<1>(*iter), (ScaledSample{18, Tick{3}, Tick{11}}));
    EXPECT_FALSE(writable.get_ro(Entity::PLACEHOLDER, scale));
}

TEST(ecs, const_query_state_manual_access_uses_only_prepared_archetypes) {
    using namespace epix::ecs;
    World world{};
    const auto first = world.spawn(P{3}).id();
    const World& readonly = world;
    auto state = world.query<RvalueScaled>();
    const auto& prepared = state;
    EXPECT_EQ(prepared.query_manual_with_ticks(readonly, Tick{5}, Tick{19}).get(first, 4),
              std::optional(ScaledSample{12, Tick{5}, Tick{19}}));

    const auto new_archetype = world.spawn(P{8}, true).id();
    const auto old_rows = std::array{ScaledSample{6, Tick{2}, Tick{8}}};
    EXPECT_FALSE(prepared.query_manual(world).get(new_archetype, 3));
    EXPECT_FALSE(prepared.get_manual(readonly, new_archetype, 3));
    EXPECT_FALSE(prepared.get_manual_with_ticks(world, new_archetype, Tick{7}, Tick{21}, 3));
    EXPECT_TRUE(std::ranges::equal(prepared.iter_manual_with_ticks(readonly, Tick{2}, Tick{8}, 2), old_rows));
    EXPECT_EQ(std::ranges::distance(prepared.iter_manual(world, 2)), 1);

    state.update_archetypes(readonly);
    EXPECT_EQ(prepared.get_manual_with_ticks(readonly, new_archetype, Tick{7}, Tick{21}, 3),
              std::optional(ScaledSample{24, Tick{7}, Tick{21}}));
    EXPECT_EQ(std::ranges::distance(prepared.iter_manual(readonly, 2)), 2);

    const World other{};
    EXPECT_THROW((void)prepared.query_manual(other), std::runtime_error);
    EXPECT_THROW((void)prepared.get_manual(other, first, 2), std::runtime_error);
    EXPECT_THROW((void)prepared.iter_manual_with_ticks(other, Tick{2}, Tick{8}, 2), std::runtime_error);
}

TEST(ecs, ordinary_query_get_and_iter_each_refresh_new_archetypes) {
    using namespace epix::ecs;
    World world{};
    world.spawn(P{3});
    auto by_query = world.query_filtered<Entity, With<P>>();
    auto by_id = world.query_filtered<Entity, With<P>>();
    auto by_iter = world.query_filtered<Entity, With<P>>();
    const auto added = world.spawn(P{8}, true).id();

    const World& readonly = world;
    EXPECT_EQ(by_query.query(readonly).get(added), std::optional{added});
    EXPECT_EQ(by_id.get(readonly, added), std::optional{added});
    EXPECT_EQ(std::ranges::distance(by_iter.iter(readonly)), 2);
}

TEST(ecs, const_manual_state_can_write_new_rows_in_an_already_matched_archetype) {
    using namespace epix::ecs;
    World world{};
    world.spawn(P{1});
    const auto prepared = world.query<Item<Entity, P&>>();
    const auto added = world.spawn(P{2}).id();

    auto row = prepared.get_manual(world, added);
    ASSERT_TRUE(row);
    std::get<1>(*row).a = 7;
    auto observed = prepared.query_manual(world).get_ro(added);
    ASSERT_TRUE(observed);
    EXPECT_EQ(std::get<1>(*observed).a, 7);
}
