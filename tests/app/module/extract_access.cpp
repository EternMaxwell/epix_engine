#include <gtest/gtest.h>
#ifndef EPIX_IMPORT_STD
#include <optional>
#include <stdexcept>
#include <tuple>
#include <variant>
#include <vector>
#endif
#ifdef EPIX_IMPORT_STD
import std;
#endif
import epix.app;
import epix.ecs;

using namespace epix::ecs;

struct ExtractAccessSource {
    int value = 0;
};

struct ExtractSourceOther {
    int value = 0;
};

struct ExtractCompA {
    int value = 0;
};

struct ExtractCompB {
    int value = 0;
};

TEST(Extract, UsesExtractedWorldProxyAccessForReadAndMutation) {
    epix::ecs::World main_world{};
    epix::ecs::World render_world{};
    main_world.insert_resource(ExtractAccessSource{42});
    render_world.insert_resource(epix::app::ExtractedWorld{main_world});

    std::vector<bool> observed_changes;
    auto read_extract = make_system_unique([&observed_changes](epix::app::Extract<epix::ecs::Res<ExtractAccessSource>> source) {
        observed_changes.push_back(source.is_modified());
    });
    auto write_extract = make_system_unique([](epix::app::Extract<epix::ecs::ResMut<ExtractAccessSource>> source) {
        source->value = 43;
    });
    auto direct_main_world = make_system_unique([](epix::ecs::ResMut<epix::app::ExtractedWorld>) {});

    // Bracket Extract state initialization and execution with proxy ticks.
    const auto proxy_inserted = render_world.increment_change_tick();
    const auto read_access   = read_extract->initialize(render_world);
    const auto write_access  = write_extract->initialize(render_world);
    const auto direct_access = direct_main_world->initialize(render_world);

    EXPECT_FALSE(read_access.get_conflicts(write_access).empty());
    auto read_proxy = make_system_unique([](Res<epix::app::ExtractedWorld>) {});
    const auto read_proxy_access = read_proxy->initialize(render_world);
    EXPECT_TRUE(read_access.get_conflicts(read_proxy_access).empty());
    EXPECT_FALSE(write_access.get_conflicts(read_proxy_access).empty());
    EXPECT_FALSE(read_access.get_conflicts(direct_access).empty());
    EXPECT_TRUE(read_extract->run({}, render_world).has_value());
    EXPECT_TRUE(read_extract->run({}, render_world).has_value());
    main_world.resource_mut<ExtractAccessSource>().value = 42;
    EXPECT_TRUE(read_extract->run({}, render_world).has_value());
    EXPECT_TRUE(write_extract->run({}, render_world).has_value());
    ASSERT_EQ(observed_changes.size(), 3u);
    EXPECT_TRUE(observed_changes[0]);
    EXPECT_FALSE(observed_changes[1]);
    EXPECT_TRUE(observed_changes[2]);
    EXPECT_EQ(main_world.resource<ExtractAccessSource>().value, 43);
    using Proxy = Res<epix::app::ExtractedWorld>;
    auto proxy = SystemParam<Proxy>::init_state(render_world);
    SystemMeta since_insert{.last_run = proxy_inserted};
    EXPECT_FALSE(SystemParam<Proxy>::get_param(proxy, since_insert, render_world, render_world.change_tick()).is_modified());
}

TEST(Extract, RejectsDirectAndNestedSourceCommands) {
    World source{};
    World target{};
    source.insert_resource(ExtractAccessSource{42});
    target.insert_resource(epix::app::ExtractedWorld{source});

    using epix::app::Extract;
    using Nested = std::tuple<Res<ExtractAccessSource>, std::tuple<Commands>>;
    auto direct = make_system_unique([](Extract<Commands>) {});
    auto nested = make_system_unique([](Extract<Nested>) {});
    EXPECT_THROW(direct->initialize(target), std::logic_error);
    EXPECT_THROW(nested->initialize(target), std::logic_error);
}

TEST(Extract, AllowsDisjointSourceAndCrossWorldParallelAccess) {
    using epix::app::Extract;
    using epix::app::ExtractedWorld;

    World source{};
    World target{};
    source.insert_resource(ExtractAccessSource{10});
    source.insert_resource(ExtractSourceOther{20});
    source.spawn(ExtractCompA{1}, ExtractCompB{2});
    target.spawn(ExtractCompA{3}, ExtractCompB{4});
    target.insert_resource(ExtractedWorld{source});

    auto write_src_a = make_system_unique([](Extract<ResMut<ExtractAccessSource>> a) { a->value += 1; });
    auto write_src_b = make_system_unique([](Extract<ResMut<ExtractSourceOther>> b) { b->value += 2; });
    auto read_comp_a = make_system_unique([](Extract<Query<const ExtractCompA&>>) {});
    auto read_all_src = make_system_unique([](Extract<Query<EntityRef>>) {});
    auto write_dst_a = make_system_unique([](Query<Mut<ExtractCompA>> q) {
        for (auto&& a : q.iter()) a->value += 10;
    });
    auto write_src_comp_b = make_system_unique([](Extract<Query<Mut<ExtractCompB>>>) {});
    auto write_src_comp_a = make_system_unique([](Extract<Query<Mut<ExtractCompA>>>) {});

    const auto a_src_a    = write_src_a->initialize(target);
    const auto a_src_b    = write_src_b->initialize(target);
    const auto a_read_ca  = read_comp_a->initialize(target);
    const auto a_read_all = read_all_src->initialize(target);
    const auto a_dst_a    = write_dst_a->initialize(target);
    const auto a_src_cb   = write_src_comp_b->initialize(target);
    const auto a_src_ca   = write_src_comp_a->initialize(target);

    EXPECT_TRUE(a_src_a.is_compatible(a_src_b));
    EXPECT_TRUE(a_src_a.get_conflicts(a_src_b).empty());
    EXPECT_TRUE(a_read_ca.is_compatible(a_dst_a));
    EXPECT_TRUE(a_read_all.is_compatible(a_dst_a));
    EXPECT_TRUE(a_dst_a.is_compatible(a_src_ca));
    EXPECT_TRUE(a_read_ca.is_compatible(a_src_cb));
    EXPECT_FALSE(a_read_ca.is_compatible(a_src_ca));
    EXPECT_FALSE(a_read_all.is_compatible(a_src_ca));
}

TEST(Extract, EnforcesIntraSystemConflictsAndValidatesMissingProxy) {
    using epix::app::Extract;
    using epix::app::ExtractedWorld;

    World source{};
    World target{};
    source.insert_resource(ExtractAccessSource{7});
    target.insert_resource(ExtractedWorld{source});

    auto read_both = make_system_unique([&source](Res<ExtractedWorld> ew, Extract<Res<ExtractAccessSource>> a) {
        EXPECT_EQ(&ew.get().world.get(), &source);
        EXPECT_EQ(a->value, 7);
    });
    auto extract_only = make_system_unique([](Extract<Res<ExtractAccessSource>>) {});
    EXPECT_NO_THROW(read_both->initialize(target));
    EXPECT_NO_THROW(extract_only->initialize(target));
    EXPECT_TRUE(read_both->run({}, target).has_value());

    EXPECT_THROW(make_system_unique([](Extract<ResMut<ExtractAccessSource>>, Extract<Res<ExtractAccessSource>>) {})
                     ->initialize(target),
                 std::runtime_error);
    EXPECT_THROW(
        make_system_unique([](ResMut<ExtractedWorld>, Extract<Res<ExtractAccessSource>>) {})->initialize(target),
        std::runtime_error);
    EXPECT_THROW(
        make_system_unique([](Extract<Res<ExtractAccessSource>>, ResMut<ExtractedWorld>) {})->initialize(target),
        std::runtime_error);
    EXPECT_THROW(
        make_system_unique([](Res<ExtractedWorld>, Extract<ResMut<ExtractAccessSource>>) {})->initialize(target),
        std::runtime_error);
    EXPECT_THROW(
        make_system_unique([](Extract<ResMut<ExtractAccessSource>>, Res<ExtractedWorld>) {})->initialize(target),
        std::runtime_error);
    EXPECT_THROW(
        make_system_unique([](Res<ExtractedWorld>, ResMut<ExtractedWorld>) {})->initialize(target),
        std::runtime_error);
    EXPECT_THROW(
        make_system_unique([](ResMut<ExtractedWorld>, Res<ExtractedWorld>) {})->initialize(target),
        std::runtime_error);

    auto mut_proxy = make_system_unique([](ResMut<ExtractedWorld>) {});
    EXPECT_NO_THROW(mut_proxy->initialize(target));
    EXPECT_TRUE(mut_proxy->run({}, target).has_value());

    target.remove_resource<ExtractedWorld>();
    auto missing_res_a = read_both->run({}, target);
    ASSERT_FALSE(missing_res_a.has_value());
    EXPECT_TRUE(std::holds_alternative<ValidateParamError>(missing_res_a.error()));
    auto missing_extract_only = extract_only->run({}, target);
    ASSERT_FALSE(missing_extract_only.has_value());
    EXPECT_TRUE(std::holds_alternative<ValidateParamError>(missing_extract_only.error()));
    auto missing_mut = mut_proxy->run({}, target);
    ASSERT_FALSE(missing_mut.has_value());
    EXPECT_TRUE(std::holds_alternative<ValidateParamError>(missing_mut.error()));

    auto opt_ro = make_system_unique([](std::optional<Res<ExtractedWorld>> ew) { EXPECT_FALSE(ew.has_value()); });
    auto opt_rw =
        make_system_unique([](std::optional<ResMut<ExtractedWorld>> ew_mut) { EXPECT_FALSE(ew_mut.has_value()); });
    EXPECT_NO_THROW(opt_ro->initialize(target));
    EXPECT_TRUE(opt_ro->run({}, target).has_value());
    EXPECT_NO_THROW(opt_rw->initialize(target));
    EXPECT_TRUE(opt_rw->run({}, target).has_value());

    auto ro_state  = SystemParam<Res<ExtractedWorld>>::init_state(target);
    auto rw_state  = SystemParam<ResMut<ExtractedWorld>>::init_state(target);
    SystemMeta meta{};
    EXPECT_THROW(SystemParam<Res<ExtractedWorld>>::get_param(ro_state, meta, target, target.change_tick()),
                 std::runtime_error);
    EXPECT_THROW(SystemParam<ResMut<ExtractedWorld>>::get_param(rw_state, meta, target, target.change_tick()),
                 std::runtime_error);
}
