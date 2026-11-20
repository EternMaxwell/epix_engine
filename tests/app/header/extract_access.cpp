#include <gtest/gtest.h>
#include <epix/app.hpp>
#include <epix/ecs.hpp>
#include <stdexcept>
#include <tuple>
#include <vector>

using namespace epix::ecs;

struct ExtractAccessSource {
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
