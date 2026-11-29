#include <gtest/gtest.h>
#include <spdlog/spdlog.h>

#include <epix/app.hpp>
#include <array>
#include <barrier>
#include <format>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace epix::app;
using namespace epix::ecs;

namespace {
std::vector<std::string> actions;

struct TestRunner : public AppRunner {
    bool step(App& app) override {
        static int count = 0;
        if (count >= 2) {
            return false;
        }
        spdlog::info("Step {}", count);
        actions.emplace_back(std::format("step-{}", count));
        count++;
        app.update();
        return true;
    }
    void exit(App& app) override {
        spdlog::info("Exiting app.");
        app.run_schedules(PreExit, Exit, PostExit);
    }
};
struct AppTracked {};
}  // namespace

TEST(core, extract_schedule_uses_target_and_source_world_ids) {
    App source;
    App target;
    struct ExtractScheduleTag {};
    const auto extract_schedule = ScheduleLabel::from_type<ExtractScheduleTag>();
    ASSERT_NE(target.world().id(), source.world().id());

    std::optional<WorldId> target_id;
    std::optional<WorldId> source_id;
    target.add_schedule(Schedule(extract_schedule));
    target.add_systems(extract_schedule, into([&](WorldId local, Extract<WorldId> extracted) {
                           target_id = local;
                           source_id = extracted;
                       }));
    target.set_extract_fn([&](App& app, World&) { EXPECT_TRUE(app.run_schedule(extract_schedule)); });

    target.extract(source);
    ASSERT_TRUE(target_id.has_value());
    ASSERT_TRUE(source_id.has_value());
    EXPECT_EQ(*target_id, target.world().id());
    EXPECT_EQ(*source_id, source.world().id());
}

TEST(core, app_main) {
    auto level = spdlog::get_level();
    spdlog::set_level(spdlog::level::off);

    actions.clear();
    App app = App::create();
    app.add_systems(Startup, into([](Commands commands) {
                        spdlog::info("Hello from Startup system!");
                        actions.emplace_back("startup");
                        commands.insert_resource(std::string("String Resource."));
                    }))
        .add_systems(Update, into([](std::optional<Res<std::string>> str_res) {
                         spdlog::info("Hello from Update system!");
                         actions.emplace_back("update");
                         spdlog::info("String Resource value: {}", *str_res.value());
                     }))
        .add_systems(Exit, into([]() {
                         spdlog::info("Goodbye from Exit system!");
                         actions.emplace_back("exit");
                     }));
    app.set_runner(std::make_unique<TestRunner>());
    app.run();
    std::vector<std::string> expected = {"step-0", "startup", "update", "step-1", "update", "exit"};

    spdlog::set_level(level);

    ASSERT_EQ(actions, expected);
}

TEST(core, app_updates_clear_removed_component_trackers_on_the_next_boundary) {
    App app;
    Entity entity = app.world_mut().spawn(AppTracked{}).id();
    app.world_mut().entity_mut(entity).remove<AppTracked>();

    app.update();
    EXPECT_FALSE(std::ranges::empty(app.world().removed<AppTracked>()));

    app.update();
    EXPECT_TRUE(std::ranges::empty(app.world().removed<AppTracked>()));
}

TEST(core, app_update_preserves_schedule_order_when_a_schedule_throws) {
    App app;
    enum class TestSchedule { Frame };
    app.add_schedule(Schedule(TestSchedule::Frame));
    app.schedule_order().insert_begin(TestSchedule::Frame);
    unsigned updates = 0;
    app.add_systems(TestSchedule::Frame, into([&](Commands commands) {
        if (++updates == 1) commands.queue([](World&) { throw std::runtime_error("test schedule failure"); });
    }));

    EXPECT_THROW(app.update(), std::runtime_error);
    ASSERT_TRUE(app.get_schedule_order());
    EXPECT_NO_THROW(app.update());
    EXPECT_EQ(updates, 2u);
}

TEST(core, world_ids_are_unique_across_apps_and_threads) {
    constexpr std::size_t thread_count = 8;
    std::array<std::array<WorldId, 4>, thread_count> ids{};
    {
        std::barrier start(static_cast<std::ptrdiff_t>(thread_count));
        std::array<std::jthread, thread_count> workers;
        for (std::size_t i = 0; i < workers.size(); ++i) {
            workers[i] = std::jthread([&, i] {
                start.arrive_and_wait();
                World standalone{};
                auto root = App::create();
                auto other_root = App{1};
                auto& child = root.sub_app_or_insert(1);
                ids[i] = {standalone.id(), root.world().id(), other_root.world().id(), child.world().id()};
            });
        }
    }
    std::set<WorldId> distinct;
    for (const auto& row : ids) distinct.insert(row.begin(), row.end());
    EXPECT_EQ(distinct.size(), ids.size() * ids.front().size());
}

TEST(core, app_extractor_exceptions_do_not_interrupt_sub_app_updates) {
    auto source = App::create();
    auto& target = source.sub_app_or_insert(1);
    target.add_plugins(MainSchedulePlugin{});
    target.world_mut().insert_resource(0);
    target.add_systems(Update, into([](ResMut<int> updates) { ++*updates; }));

    auto check_source = make_system_unique([&](Extract<WorldId> id) { EXPECT_EQ(WorldId(id), source.world().id()); });
    int attempts = 0;
    target.set_extract_fn([&](App& app, World& world) {
        EXPECT_EQ(world.id(), source.world().id());
        if (attempts == 0) check_source->initialize(app.world_mut());
        ASSERT_TRUE(check_source->run({}, app.world_mut()));
        switch (attempts++) {
            case 0: throw std::runtime_error("test extractor failure");
            case 1: throw 1;  // Non-std::exception failure.
        }
    });

    for (int frame = 1; frame <= 3; ++frame) {
        SCOPED_TRACE(frame);
        source.update();
        ASSERT_NO_THROW(target.extract(source));
        EXPECT_FALSE(check_source->run({}, target.world_mut()));
        target.update();
        EXPECT_EQ(target.resource<int>(), frame);
    }
    EXPECT_EQ(attempts, 3);
}
