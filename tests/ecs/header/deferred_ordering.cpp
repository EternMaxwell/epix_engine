#include <epix/ecs.hpp>
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>

struct CountedBuffer { bool ran = false; };
struct AppliedBuffers {
    int invocations = 0;
    int apply_calls = 0;
};
template <>
struct epix::ecs::SystemBuffer<CountedBuffer> {
    static void apply(CountedBuffer& buffer, const SystemMeta&, World& world) {
        auto& effects = world.resource_mut<AppliedBuffers>();
        ++effects.apply_calls;
        if (std::exchange(buffer.ran, false)) ++effects.invocations;
    }
    static void queue(CountedBuffer&, const SystemMeta&, DeferredWorld&) {}
};

using namespace epix::ecs;
namespace {
struct First {};
struct Second {};
struct Tail {};
struct ParentRan {};
struct Published { bool value = false; };
struct Gate { bool run = true; };
struct Seen { int visits = 0; int count = -1; };
struct Mark { int value; };
enum class Stage { Inner, Producers, Empty, Consumer, Skipped };
enum class Executor { Single, Classic, Flat, Taskflow, Auto };
std::unique_ptr<ScheduleExecutor> make_executor(Executor kind) {
    using namespace executors;
    switch (kind) {
        case Executor::Single: return std::make_unique<SingleThreadExecutor>();
        case Executor::Classic: return std::make_unique<MultithreadClassicExecutor>();
        case Executor::Flat: return std::make_unique<MultithreadFlatExecutor>();
        case Executor::Taskflow: return std::make_unique<TaskflowExecutor>(2);
        case Executor::Auto: return std::make_unique<AutoExecutor>();
    }
    throw std::logic_error("unrecognized executor");
}
// Inspect the final cache submitted to the actual executor, not the build
// graph. This distinguishes marker reuse from a separate, equally visible sync.
class InspectingExecutor final : public ScheduleExecutor {
public:
    using Inspect = std::function<void(std::shared_ptr<const ScheduleCache>)>;

    InspectingExecutor(Executor kind, Inspect inspect)
        : inner_(make_executor(kind)), inspect_(std::move(inspect)) {}

    void execute(ScheduleSystems& systems, World& world, const ExecutorConfig& config) override {
        inspect_(systems.cache);
        inner_->label = label;
        inner_->execute(systems, world, config);
    }
    epix::meta::type_index type() const noexcept override { return inner_->type(); }

private:
    std::unique_ptr<ScheduleExecutor> inner_;
    Inspect inspect_;
};

void first(Commands cmd) {
    cmd.spawn(Mark{1});
    cmd.insert_resource(First{});
}
void second(Commands cmd) {
    cmd.spawn(Mark{2});
    cmd.insert_resource(Second{});
}
void tail(Commands cmd) { cmd.insert_resource(Tail{}); }
void group(Commands cmd) { cmd.insert_resource(ParentRan{}); }
void observe(Res<First>, Res<Second>, Query<Item<const Mark&>> marks, ResMut<Seen> seen) {
    ++seen->visits;
    seen->count = static_cast<int>(marks.iter().size());
}
bool has_first(std::optional<Res<First>> first) { return first.has_value(); }
bool run_first(Res<Gate> gate) { return gate->run; }

class DeferredOrdering : public testing::TestWithParam<Executor> {};

TEST_P(DeferredOrdering, nested_fan_in_empty_set_and_condition_see_commands) {
    World world(0);
    world.insert_resource(Gate{});
    world.insert_resource(Seen{});
    auto schedule = Schedule(0).with_executor(make_executor(GetParam()));
    // Producers has both a direct child and a nested child producer.
    schedule.configure_sets(sets(Stage::Inner).in_set(Stage::Producers));
    schedule.configure_sets(sets(Stage::Producers, Stage::Empty, Stage::Consumer).chain());
    schedule.configure_sets(sets(Stage::Consumer).run_if(has_first));
    schedule.add_systems(into(first).in_set(Stage::Inner).run_if(run_first));
    // Separate node for the other producer; deliberately do not order it
    // relative to first inside the set.
    schedule.add_systems(into(second).in_set(Stage::Producers));
    schedule.add_systems(into(observe).in_set(Stage::Consumer));
    schedule.add_systems(into(tail).after(observe));
    ASSERT_NO_THROW(schedule.execute(world));
    EXPECT_EQ(world.resource<Seen>().visits, 1);
    EXPECT_EQ(world.resource<Seen>().count, 2);
    EXPECT_TRUE(world.get_resource<Tail>());

    world.remove_resource<First>();
    world.resource_mut<Gate>().run = false;
    ASSERT_NO_THROW(schedule.execute(world));
    EXPECT_FALSE(world.get_resource<First>());
    EXPECT_EQ(world.resource<Seen>().visits, 1);

    ASSERT_TRUE(schedule.remove_set(second));
    world.remove_resource<Second>();
    schedule.add_systems(into(second).in_set(Stage::Inner));
    world.resource_mut<Gate>().run = true;
    ASSERT_NO_THROW(schedule.execute(world));
    EXPECT_EQ(world.resource<Seen>().visits, 2);
    EXPECT_EQ(world.resource<Seen>().count, 5);
}

TEST_P(DeferredOrdering, disable_auto_insert_keeps_end_apply) {
    World world(0);
    world.insert_resource(Seen{});
    auto schedule = Schedule(0).with_executor(make_executor(GetParam()));
    schedule.set_default_schedule_config({.auto_insert_apply_deferred = false});
    schedule.add_systems(into(first));
    schedule.add_systems(into(second));
    schedule.add_systems(into(observe).after(first).after(second).run_if(has_first));
    ASSERT_NO_THROW(schedule.execute(world));
    EXPECT_EQ(world.resource<Seen>().visits, 0);
    EXPECT_TRUE(world.get_resource<First>());
    EXPECT_TRUE(world.get_resource<Second>());
}

TEST(DeferredOrderingParallel, commands_producers_can_overlap_before_one_barrier) {
    for (auto kind : {Executor::Classic, Executor::Flat, Executor::Taskflow}) {
        SCOPED_TRACE(static_cast<int>(kind));
        struct Rendezvous {
            std::mutex lock;
            std::condition_variable cv;
            int arrived = 0;
            bool timed_out = false;
            void meet() {
                std::unique_lock guard(lock);
                ++arrived;
                cv.notify_all();
                if (!cv.wait_for(guard, std::chrono::seconds(2), [&] { return arrived == 2; })) timed_out = true;
            }
        } both;
        World world(0);
        world.insert_resource(Seen{});
        auto schedule = Schedule(0).with_executor(make_executor(kind));
        schedule.configure_sets(sets(Stage::Producers));
        schedule.add_systems(into([&](Commands cmd) { both.meet(); first(cmd); }).in_set(Stage::Producers));
        schedule.add_systems(into([&](Commands cmd) { both.meet(); second(cmd); }).in_set(Stage::Producers));
        schedule.add_systems(into(observe).after(Stage::Producers).run_if(has_first));
        ASSERT_NO_THROW(schedule.execute(world));
        EXPECT_FALSE(both.timed_out);
        EXPECT_EQ(world.resource<Seen>().count, 2);
    }
}

TEST_P(DeferredOrdering, barrier_inside_gated_parent_with_its_own_system) {
    World world(0);
    world.insert_resource(Gate{});
    world.insert_resource(Seen{});
    world.insert_resource(Published{});
    auto schedule = Schedule(0).with_executor(make_executor(GetParam()));
    schedule.add_systems(into(group).run_if(run_first));
    schedule.add_systems(into(first).in_set(group));
    schedule.add_systems(into(second).in_set(group));
    schedule.add_systems(into(observe).in_set(group).after(first).after(second).run_if(has_first));
    schedule.add_systems(into([](Res<ParentRan>, Res<First>, Res<Second>, ResMut<Published> out) { out->value = true; })
                             .after(group));
    ASSERT_NO_THROW(schedule.execute(world));
    EXPECT_EQ(world.resource<Seen>().count, 2);
    EXPECT_TRUE(world.resource<Published>().value);
}

TEST_P(DeferredOrdering, applies_each_completed_buffer_once_across_barriers_and_tail) {
    World world(0);
    world.insert_resource(AppliedBuffers{});
    auto schedule = Schedule(0).with_executor(make_executor(GetParam()));
    auto produce = [](Deferred<CountedBuffer> buffer) { buffer->ran = true; };
    auto observe = [](Res<AppliedBuffers> count, Deferred<CountedBuffer> buffer) {
        EXPECT_EQ(count->invocations % 3, 1);
        buffer->ran = true;
    };
    auto last = [](Res<AppliedBuffers> count, Deferred<CountedBuffer> buffer) {
        EXPECT_EQ(count->invocations % 3, 2);
        buffer->ran = true;
    };
    schedule.add_systems(into(produce));
    schedule.add_systems(into(observe).after(produce));
    schedule.add_systems(into(last).after(observe));
    for (int frame : {1, 2}) {
        ASSERT_NO_THROW(schedule.execute(world));
        const auto& counts = world.resource<AppliedBuffers>();
        EXPECT_EQ(counts.invocations, frame * 3);
        EXPECT_EQ(counts.apply_calls, frame * 3);
    }
}

TEST_P(DeferredOrdering, manual_apply_uses_owned_buffers_after_handled_body_errors) {
    World world(0);
    auto schedule = Schedule(0).with_executor(make_executor(GetParam()));
    auto& config = schedule.default_schedule_config().executor_config;
    auto fallible = [](Commands cmd) -> std::expected<void, std::runtime_error> {
        cmd.spawn(Mark{17});
        return std::unexpected(std::runtime_error("intentional failure"));
    };
    int errors = 0;
    config.on_error = [&](auto& error) { EXPECT_TRUE(std::holds_alternative<SystemResultError>(error)); ++errors; };
    schedule.add_systems(into(fallible));
    auto marks = world.query<Item<const Mark&>>();
    ASSERT_NO_THROW(schedule.execute(world));
    EXPECT_EQ(marks.iter(world).size(), 1);
    schedule.default_schedule_config().apply_final_deferred = false;
    ASSERT_NO_THROW(schedule.execute(world));
    EXPECT_EQ(marks.iter(world).size(), 1);
    schedule.apply_deferred(world);
    schedule.apply_deferred(world);
    EXPECT_EQ(marks.iter(world).size(), 2);
    EXPECT_EQ(errors, 2);
}

TEST_P(DeferredOrdering, ignored_edges_preserve_order_and_forward_pending_work_through_a_set) {
    World world(0);
    world.insert_resource(Seen{});
    auto schedule = Schedule(0).with_executor(make_executor(GetParam()));
    schedule.default_schedule_config().apply_final_deferred = false;
    bool produced = false;
    auto produce = [&](Commands cmd) { first(cmd); produced = true; };
    auto unseen = [&](std::optional<Res<First>> value, ResMut<Seen> seen) {
        EXPECT_TRUE(produced);
        EXPECT_FALSE(value);
        ++seen->visits;
    };
    auto seen = [](Res<First>, ResMut<Seen> seen) { ++seen->visits; };
    schedule.configure_sets(sets(Stage::Empty).after_ignore_deferred(Label::from_type<decltype(produce)>()));
    schedule.add_systems(into(produce));
    schedule.add_systems(into(unseen).after_ignore_deferred(Stage::Empty).before(seen));
    schedule.add_systems(into(seen));
    ASSERT_NO_THROW(schedule.execute(world));
    EXPECT_EQ(world.resource<Seen>().visits, 2);
    EXPECT_TRUE(world.get_resource<First>());
}

TEST_P(DeferredOrdering, chain_ignore_deferred_and_explicit_sync_work_without_tail) {
    for (bool auto_insert : {false, true}) {
        SCOPED_TRACE(auto_insert);
        World world(0);
        world.insert_resource(Seen{});
        auto schedule = Schedule(0).with_executor(make_executor(GetParam()));
        schedule.set_default_schedule_config({.auto_insert_apply_deferred = auto_insert, .apply_final_deferred = false});
        auto unseen = [](std::optional<Res<First>> value, ResMut<Seen> seen) {
            EXPECT_FALSE(value);
            ++seen->visits;
        };
        auto read_first = [](Res<First>, ResMut<Seen> seen) { ++seen->visits; };
        auto read_second = [](Res<Second>, ResMut<Seen> seen) { ++seen->visits; };
        schedule.add_systems(into(first, unseen, ApplyDeferred{}, read_first,
                                  second, ApplyDeferred{1}, read_second, tail).chain_ignore_deferred());
        ASSERT_NO_THROW(schedule.execute(world));
        EXPECT_EQ(world.resource<Seen>().visits, 3);
        EXPECT_FALSE(world.get_resource<Tail>());
        schedule.apply_deferred(world);
        EXPECT_TRUE(world.get_resource<Tail>());
    }
}

TEST_P(DeferredOrdering, ignored_dependency_into_exclusive_system_still_syncs) {
    World world(0);
    world.insert_resource(Published{});
    auto schedule = Schedule(0).with_executor(make_executor(GetParam()));
    schedule.default_schedule_config().apply_final_deferred = false;
    auto exclusive = [](World& world) { world.resource_mut<Published>().value = world.get_resource<First>().has_value(); };
    schedule.add_systems(into(first).before_ignore_deferred(exclusive));
    schedule.add_systems(into(exclusive));
    ASSERT_NO_THROW(schedule.execute(world));
    EXPECT_TRUE(world.resource<Published>().value);
}

TEST_P(DeferredOrdering, another_incoming_edge_can_sync_an_ignored_dependency) {
    World world(0);
    world.insert_resource(Seen{});
    auto schedule = Schedule(0).with_executor(make_executor(GetParam()));
    schedule.default_schedule_config().apply_final_deferred = false;
    schedule.add_systems(into(first).before_ignore_deferred(observe));
    schedule.add_systems(into(second).before(observe));
    schedule.add_systems(into(observe));
    ASSERT_NO_THROW(schedule.execute(world));
    EXPECT_EQ(world.resource<Seen>().count, 2);
}

TEST_P(DeferredOrdering, a_conditional_apply_node_does_not_guarantee_publication) {
    World world(0);
    world.insert_resource(Seen{});
    world.insert_resource(Gate{false});
    auto schedule = Schedule(0).with_executor(make_executor(GetParam()));
    schedule.default_schedule_config().apply_final_deferred = false;
    auto seen = [](Res<First>, ResMut<Seen> seen) { ++seen->visits; };
    schedule.configure_sets(sets(Stage::Skipped).run_if(run_first));
    schedule.add_systems(into(first, into(ApplyDeferred{}).in_set(Stage::Skipped), seen).chain());
    ASSERT_NO_THROW(schedule.execute(world));
    EXPECT_EQ(world.resource<Seen>().visits, 1);
}

TEST_P(DeferredOrdering, reuses_standalone_but_not_hierarchical_explicit_markers) {
    for (bool in_set : {false, true}) {
        SCOPED_TRACE(in_set);
        World world(0);
        world.insert_resource(Seen{});
        const ApplyDeferred marker{};
        auto inspect = [=](std::shared_ptr<const ScheduleCache> snapshot) {
            const auto& cache = *snapshot;
            const auto a = cache.node_map.at(first);
            const auto b = cache.node_map.at(second);
            const auto m = cache.node_map.at(marker);
            const auto set = cache.node_map.at(Stage::Consumer);
            const auto& predecessors = cache.nodes[set].depends;
            ASSERT_EQ(predecessors.size(), 1u);
            const auto sync = predecessors.front();
            EXPECT_TRUE(std::ranges::contains(cache.nodes[m].depends, a));
            EXPECT_TRUE(std::ranges::contains(cache.nodes[sync].depends, b));
            if (in_set) {
                // Reusing M for B -> S would add M -> S even though S -> M
                // is required by hierarchy. The final DAG must use a separate sync.
                EXPECT_NE(sync, m);
                EXPECT_TRUE(std::ranges::contains(cache.nodes[m].parents, set));
            } else {
                EXPECT_EQ(sync, m);
            }
        };
        auto schedule = Schedule(0).with_executor(std::make_unique<InspectingExecutor>(GetParam(), inspect));
        schedule.default_schedule_config().apply_final_deferred = false;
        schedule.configure_sets(sets(Stage::Consumer).after(second));
        schedule.add_systems(into(first, second));
        auto marker_config = into(marker).after(first);
        if (in_set) marker_config.in_set(Stage::Consumer);
        schedule.add_systems(marker_config);
        auto consumer = into(observe).after(Stage::Consumer);
        if (!in_set) consumer.after(marker);
        schedule.add_systems(consumer);

        ASSERT_NO_THROW(schedule.execute(world));
        EXPECT_EQ(world.resource<Seen>().visits, 1);
        EXPECT_EQ(world.resource<Seen>().count, 2);
    }
}

TEST_P(DeferredOrdering, rebuilds_for_a_mutated_default_config_after_a_cached_run) {
    World world(0);
    world.insert_resource(Seen{});
    auto schedule = Schedule(0).with_executor(make_executor(GetParam()));
    auto& defaults = schedule.default_schedule_config();
    defaults.auto_insert_apply_deferred = false;
    defaults.apply_final_deferred = false;
    schedule.add_systems(into(first, second));
    schedule.add_systems(into(observe).after(first).after(second).run_if(has_first));
    ASSERT_NO_THROW(schedule.execute(world));
    EXPECT_EQ(world.resource<Seen>().visits, 0);
    EXPECT_FALSE(world.get_resource<First>());
    defaults.auto_insert_apply_deferred = true;
    ASSERT_NO_THROW(schedule.execute(world));
    EXPECT_EQ(world.resource<Seen>().visits, 1);
    EXPECT_EQ(world.resource<Seen>().count, 4);
}

TEST_P(DeferredOrdering, per_call_config_overrides_defaults_and_only_auto_insertion_rebuilds) {
    World world(0);
    world.insert_resource(Gate{});
    world.insert_resource(Seen{});
    std::shared_ptr<const ScheduleCache> dispatched_cache;
    auto inspect = [&](std::shared_ptr<const ScheduleCache> cache) { dispatched_cache = std::move(cache); };
    auto schedule = Schedule(0).with_executor(std::make_unique<InspectingExecutor>(GetParam(), inspect));
    schedule.add_systems(into(first, second).run_if(run_first));
    schedule.add_systems(into(observe).after(first).after(second).run_if(has_first));
    schedule.add_systems(into(tail).after_ignore_deferred(observe).run_if(run_first));
    auto& defaults = schedule.default_schedule_config();
    defaults.auto_insert_apply_deferred = false;
    defaults.apply_final_deferred = false;

    ASSERT_NO_THROW(schedule.execute(world));
    ASSERT_TRUE(dispatched_cache);
    const auto original_cache = dispatched_cache;
    EXPECT_EQ(world.resource<Seen>().visits, 0);
    EXPECT_FALSE(world.get_resource<First>());
    EXPECT_FALSE(world.get_resource<Second>());
    EXPECT_FALSE(world.get_resource<Tail>());

    // Publish the first iteration's retained commands, even though the producers are skipped now.
    world.resource_mut<Gate>().run = false;
    ASSERT_NO_THROW(schedule.execute(world, {.auto_insert_apply_deferred = false}));
    EXPECT_EQ(dispatched_cache, original_cache);
    EXPECT_EQ(world.resource<Seen>().visits, 0);
    EXPECT_TRUE(world.get_resource<First>());
    EXPECT_TRUE(world.get_resource<Second>());
    EXPECT_TRUE(world.get_resource<Tail>());

    world.remove_resource<First>();
    world.remove_resource<Second>();
    world.remove_resource<Tail>();
    world.resource_mut<Gate>().run = true;
    ASSERT_NO_THROW(schedule.execute(world, {.apply_final_deferred = false}));
    EXPECT_NE(dispatched_cache, original_cache);
    const auto automatic_cache = dispatched_cache;
    EXPECT_EQ(world.resource<Seen>().visits, 1);
    EXPECT_EQ(world.resource<Seen>().count, 4);
    EXPECT_FALSE(world.get_resource<Tail>());

    world.remove_resource<First>();
    world.remove_resource<Second>();
    ASSERT_NO_THROW(schedule.execute(world));
    EXPECT_NE(dispatched_cache, automatic_cache);
    EXPECT_EQ(world.resource<Seen>().visits, 1);
    EXPECT_FALSE(world.get_resource<First>());
    EXPECT_FALSE(world.get_resource<Second>());
    EXPECT_FALSE(world.get_resource<Tail>());
}

TEST_P(DeferredOrdering, tail_publishes_before_the_next_iteration_and_before_cleanup_and_post_systems) {
    for (bool run_once : {false, true}) {
        SCOPED_TRACE(run_once);
        World world(0);
        world.insert_resource(AppliedBuffers{});
        auto schedule = Schedule(0).with_executor(make_executor(GetParam()));
        auto produce = [](Deferred<CountedBuffer> buffer) { buffer->ran = true; };
        schedule.add_systems(into(produce));
        int post_effects = -1;
        schedule.add_post_systems(into([&](Res<AppliedBuffers> counts) { post_effects = counts->invocations; }));
        int checks = 0;
        ScheduleConfig config{.run_once = run_once};
        config.loop_condition = [&](World& world) {
            EXPECT_EQ(world.resource<AppliedBuffers>().invocations, run_once ? std::min(checks, 1) : checks);
            return checks++ < 2;
        };

        ASSERT_NO_THROW(schedule.execute(world, config));
        EXPECT_EQ(checks, 3);
        EXPECT_EQ(post_effects, run_once ? 1 : 2);
        EXPECT_EQ(schedule.contains_system(produce), !run_once);
    }
}

TEST_P(DeferredOrdering, unhandled_error_does_not_publish_retained_work_at_the_tail) {
    World world(0);
    auto schedule = Schedule(0).with_executor(make_executor(GetParam()));
    auto fail = []() -> std::expected<void, std::runtime_error> {
        return std::unexpected(std::runtime_error("unhandled failure"));
    };
    schedule.add_systems(into(first, fail).chain_ignore_deferred());
    EXPECT_THROW(schedule.execute(world), std::runtime_error);
    EXPECT_FALSE(world.get_resource<First>());
}

TEST_P(DeferredOrdering, retained_buffers_survive_skipped_producers_on_the_next_execute) {
    for (bool explicit_sync : {false, true}) {
        SCOPED_TRACE(explicit_sync);
        World world(0);
        world.insert_resource(Gate{});
        auto schedule = Schedule(0).with_executor(make_executor(GetParam()));
        schedule.set_default_schedule_config({.auto_insert_apply_deferred = false, .apply_final_deferred = false});
        schedule.add_systems(into(first).run_if(run_first));
        if (explicit_sync) {
            schedule.add_systems(into(ApplyDeferred{}).after_ignore_deferred(first).run_if(
                [](Res<Gate> gate) { return !gate->run; }));
        }
        ASSERT_NO_THROW(schedule.execute(world));
        EXPECT_FALSE(world.get_resource<First>());

        world.resource_mut<Gate>().run = false;
        if (!explicit_sync) schedule.default_schedule_config().apply_final_deferred = true;
        ASSERT_NO_THROW(schedule.execute(world));
        EXPECT_TRUE(world.get_resource<First>());
        auto marks = world.query<Item<const Mark&>>();
        EXPECT_EQ(marks.iter(world).size(), 1);
        ASSERT_NO_THROW(schedule.execute(world));
        EXPECT_EQ(marks.iter(world).size(), 1);
    }
}

TEST_P(DeferredOrdering, retained_buffers_can_be_applied_from_a_different_schedule) {
    World world(0);
    auto extract = Schedule(0).with_executor(make_executor(GetParam()));
    extract.set_default_schedule_config({.auto_insert_apply_deferred = false, .apply_final_deferred = false});
    extract.add_systems(into(first));
    auto apply_extract = [&](World& world) { extract.apply_deferred(world); };
    auto verify = [](Res<First>, Query<Item<const Mark&>> marks) { EXPECT_EQ(marks.iter().size(), 1); };
    auto render = Schedule(1).with_executor(make_executor(GetParam()));
    render.add_systems(into(apply_extract, verify).chain());
    ASSERT_NO_THROW(extract.execute(world));
    EXPECT_FALSE(world.get_resource<First>());
    ASSERT_NO_THROW(render.execute(world));
    EXPECT_TRUE(world.get_resource<First>());
}

TEST(DeferredOrderingLifecycle, retained_work_survives_auto_executor_replacement) {
    World world(0);
    world.insert_resource(Gate{});
    world.insert_resource(AppliedBuffers{});
    auto producer = [](Deferred<CountedBuffer> buffer) { buffer->ran = true; };
    auto schedule = Schedule(0).with_executor(make_executor(Executor::Auto));
    schedule.default_schedule_config().apply_final_deferred = false;
    schedule.add_systems(into(producer).run_if(run_first));
    ASSERT_NO_THROW(schedule.execute(world));
    EXPECT_EQ(world.resource<AppliedBuffers>().invocations, 0);
    world.resource_mut<Gate>().run = false;
    schedule.set_executor(make_executor(Executor::Single));
    schedule.default_schedule_config().apply_final_deferred = true;
    ASSERT_NO_THROW(schedule.execute(world));
    EXPECT_EQ(world.resource<AppliedBuffers>().invocations, 1);

    schedule.default_schedule_config().apply_final_deferred = false;
    world.resource_mut<Gate>().run = true;
    ASSERT_NO_THROW(schedule.execute(world));
    EXPECT_EQ(world.resource<AppliedBuffers>().invocations, 1);
    schedule.apply_deferred(world);
    EXPECT_EQ(world.resource<AppliedBuffers>().invocations, 2);
    EXPECT_EQ(world.resource<AppliedBuffers>().apply_calls, 2);
    // Unlike the executor, manual apply traverses the system-owned buffers
    // even if they are empty, and empty application has no effect.
    schedule.apply_deferred(world);
    EXPECT_EQ(world.resource<AppliedBuffers>().invocations, 2);
    EXPECT_EQ(world.resource<AppliedBuffers>().apply_calls, 3);
    world.resource_mut<Gate>().run = false;
    schedule.default_schedule_config().apply_final_deferred = true;
    ASSERT_NO_THROW(schedule.execute(world));
    EXPECT_EQ(world.resource<AppliedBuffers>().invocations, 2);
    EXPECT_EQ(world.resource<AppliedBuffers>().apply_calls, 3);
}

TEST(DeferredOrderingLifecycle, discards_work_when_the_owning_system_is_removed_replaced_or_reinitialized) {
    enum class Cleanup { Remove, Replace, ForceInitialize, RunOnce };
    for (auto operation : {Cleanup::Remove, Cleanup::Replace, Cleanup::ForceInitialize, Cleanup::RunOnce}) {
        SCOPED_TRACE(static_cast<int>(operation));
        World world(0);
        world.insert_resource(Gate{});
        world.insert_resource(AppliedBuffers{});
        auto producer = [](Deferred<CountedBuffer> buffer) { buffer->ran = true; };
        auto schedule = Schedule(0).with_executor(make_executor(Executor::Single));
        schedule.default_schedule_config().apply_final_deferred = false;
        schedule.default_schedule_config().run_once = (operation == Cleanup::RunOnce);
        schedule.add_systems(into(producer).run_if(run_first));
        ASSERT_NO_THROW(schedule.execute(world));
        EXPECT_EQ(world.resource<AppliedBuffers>().invocations, 0);
        world.resource_mut<Gate>().run = false;
        switch (operation) {
            case Cleanup::Remove: ASSERT_TRUE(schedule.remove_system(producer)); break;
            case Cleanup::Replace: schedule.add_systems(into(producer).run_if(run_first)); break;
            case Cleanup::ForceInitialize: schedule.initialize_systems(world, true); break;
            case Cleanup::RunOnce: EXPECT_FALSE(schedule.contains_system(producer)); break;
        }
        schedule.add_systems(into([] {}));
        schedule.default_schedule_config().apply_final_deferred = true;
        ASSERT_NO_THROW(schedule.execute(world));
        schedule.apply_deferred(world);
        EXPECT_EQ(world.resource<AppliedBuffers>().invocations, 0);
    }
}

INSTANTIATE_TEST_SUITE_P(Executors, DeferredOrdering, testing::Values(
    Executor::Single, Executor::Classic, Executor::Flat, Executor::Taskflow, Executor::Auto));
}  // namespace
