#include <gtest/gtest.h>
#ifndef EPIX_IMPORT_STD
#include <atomic>
#include <chrono>
#include <concepts>
#include <optional>
#include <stdexcept>
#include <thread>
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

namespace {
using epix::app::App;
using epix::app::Extract;

// Run assertions at the public extraction boundary. App::extract logs exceptions;
// also check completion so unexpected exceptions cannot make a test pass.
template <typename F>
void during_extract(F check) {
    auto src = App::create();
    auto dst = App::create();
    bool completed = false;
    dst.set_extract_fn([&](App& app, World& source) {
        check(source, app.world_mut());
        completed = true;
    });
    dst.extract(src);
    EXPECT_TRUE(completed);
}

struct WrappedSourceWorld {
    World& world;
    static WrappedSourceWorld from_param(World& world) { return {world}; }
};
}  // namespace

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

TEST(Extract, DirectReferencesBorrowFromSourceWorld) {
    during_extract([](World& source, World& target) {
        auto reader = make_system_unique([&](Extract<const World&> world, Extract<const Entities&> entities) {
            static_assert(std::same_as<decltype(world.get()), const World&>);
            static_assert(std::same_as<decltype(entities.get()), const Entities&>);
            EXPECT_EQ(&world.get(), &source);
            EXPECT_EQ(&entities.get(), &source.entities());
        });
        auto writer = make_system_unique([&](Extract<World&> world) {
            static_assert(std::same_as<decltype(world.get()), World&>);
            EXPECT_EQ(&world.get(), &source);
            world.get().insert_resource(ExtractAccessSource{42});
        });

        const auto reads = reader->initialize(target);
        EXPECT_FALSE(reads.is_compatible(writer->initialize(target)));
        EXPECT_FALSE(reader->is_exclusive());
        EXPECT_TRUE(writer->is_exclusive());
        ASSERT_TRUE(reader->run({}, target));
        ASSERT_TRUE(writer->run({}, target));
        EXPECT_EQ(source.resource<ExtractAccessSource>().value, 42);
        EXPECT_FALSE(target.get_resource<ExtractAccessSource>());
    });
}

TEST(Extract, ReadsAndWritesSourceWithSourceChangeTicks) {
    during_extract([](World& source, World& target) {
        source.insert_resource(ExtractAccessSource{42});
        std::vector<bool> changes;
        auto reader = make_system_unique([&](Extract<Res<ExtractAccessSource>> r) { changes.push_back(r.is_modified()); });
        auto writer = make_system_unique([](Extract<ResMut<ExtractAccessSource>> r) { ++r->value; });
        const auto reads = reader->initialize(target);
        EXPECT_FALSE(reads.is_compatible(writer->initialize(target)));
        ASSERT_TRUE(reader->run({}, target));
        ASSERT_TRUE(reader->run({}, target));
        ASSERT_TRUE(writer->run({}, target));
        ASSERT_TRUE(reader->run({}, target));
        EXPECT_EQ(changes, (std::vector<bool>{true, false, true}));
        EXPECT_EQ(source.resource<ExtractAccessSource>().value, 43);
    });
}

TEST(Extract, RejectsDirectAndNestedSourceCommands) {
    during_extract([](World& source, World& target) {
        using Nested = std::tuple<Res<ExtractAccessSource>, std::tuple<Commands>>;
        auto direct = make_system_unique([](Extract<Commands>) {});
        auto nested = make_system_unique([](Extract<Nested>) {});
        EXPECT_THROW(direct->initialize(target), std::logic_error);
        EXPECT_THROW(nested->initialize(target), std::logic_error);
    });
}

TEST(Extract, AllowsDisjointSourceAndCrossWorldParallelAccess) {
    during_extract([](World& source, World& target) {
        source.insert_resource(ExtractAccessSource{10});
        source.insert_resource(ExtractSourceOther{20});
        source.spawn(ExtractCompA{1}, ExtractCompB{2});
        target.spawn(ExtractCompA{3}, ExtractCompB{4});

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

        using ReadA = Extract<Res<ExtractAccessSource>>;
        using WriteA = Extract<ResMut<ExtractAccessSource>>;
        EXPECT_THROW(make_system_unique([](ReadA, WriteA) {})->initialize(target), std::runtime_error);
        EXPECT_THROW(make_system_unique([](WriteA, ReadA) {})->initialize(target), std::runtime_error);

        EXPECT_TRUE(a_src_a.is_compatible(a_src_b));
        EXPECT_TRUE(a_src_a.get_conflicts(a_src_b).empty());
        EXPECT_TRUE(a_read_ca.is_compatible(a_dst_a));
        EXPECT_TRUE(a_read_all.is_compatible(a_dst_a));
        EXPECT_TRUE(a_dst_a.is_compatible(a_src_ca));
        EXPECT_TRUE(a_read_ca.is_compatible(a_src_cb));
        EXPECT_FALSE(a_read_ca.is_compatible(a_src_ca));
        EXPECT_FALSE(a_read_all.is_compatible(a_src_ca));
    });
}

TEST(Extract, RejectsChangedSourceAndMissingExtractionScope) {
    auto first = App::create();
    auto other = App::create();
    auto target = App::create();
    first.world_mut().insert_resource(ExtractAccessSource{3});
    other.world_mut().insert_resource(ExtractSourceOther{7});
    other.world_mut().insert_resource(ExtractAccessSource{9});
    std::vector<int> seen;
    auto reader = make_system_unique([&](Extract<Res<ExtractAccessSource>> r) { seen.push_back(r->value); });
    auto set_reader = make_system_unique([&](ParamSet<Extract<Res<ExtractAccessSource>>> p) {
        p.get<0>([&](auto& r) { seen.push_back(r->value); });
    });
    int calls = 0;
    target.set_extract_fn([&](App& dst, World& src) {
        ++calls;
        auto& world = dst.world_mut();
        if (calls == 1) {
            reader->initialize(world);
            set_reader->initialize(world);
        }
        if (src.id() == first.world().id()) {
            ASSERT_TRUE(reader->run({}, world));
            ASSERT_TRUE(set_reader->run({}, world));
        } else {
            auto result = reader->run({}, world);
            ASSERT_FALSE(result);
            EXPECT_TRUE(std::holds_alternative<ValidateParamError>(result.error()));
            auto grouped = set_reader->run({}, world);
            ASSERT_FALSE(grouped);
            EXPECT_TRUE(std::holds_alternative<ValidateParamError>(grouped.error()));
        }
    });
    target.extract(first);
    target.extract(other);
    target.extract(first);
    EXPECT_EQ(calls, 3);
    EXPECT_EQ(seen, (std::vector<int>{3, 3, 3, 3}));
    EXPECT_FALSE(reader->run({}, target.world_mut()));
}

TEST(Extract, PropagatesExclusiveMetadataAndChecksStructuralAccess) {
    during_extract([](World& source, World& target) {
        source.insert_resource(ExtractAccessSource{1});
        target.insert_resource(ExtractAccessSource{2});

        std::size_t pset_count = 0;
        auto excl_tuple   = make_system_unique([](Extract<std::tuple<World&>>) {});
        auto excl_wrapped = make_system_unique([](Extract<WrappedSourceWorld>) {});
        auto excl_opt_ref = make_system_unique([](Extract<std::optional<std::reference_wrapper<World>>>) {});
        auto excl_pset    = make_system_unique([&pset_count](Extract<ParamSet<World&, Query<Entity>>> ew) {
            ew.get<0>([](World& sw) { sw.spawn(ExtractCompA{99}); });
            ew.get<1>([&pset_count](Query<Entity> q) { pset_count = q.iter().size(); });
        });
        auto excl_opt_ext = make_system_unique([](std::optional<Extract<std::tuple<World&>>>) {});
        auto excl_nested  = make_system_unique([](std::tuple<Res<ExtractAccessSource>, Extract<std::tuple<World&>>>) {});
        auto ro_world     = make_system_unique([](Extract<std::tuple<const World&>>) {});

        for (auto* sys : {excl_tuple.get(), excl_wrapped.get(), excl_opt_ref.get(), excl_pset.get(), excl_opt_ext.get(),
                          excl_nested.get()}) {
            EXPECT_TRUE(sys->is_exclusive());
        }
        EXPECT_FALSE(ro_world->is_exclusive());

        const auto a_excl = excl_tuple->initialize(target);
        EXPECT_TRUE(excl_tuple->is_exclusive());
        EXPECT_TRUE(excl_wrapped->is_exclusive());
        excl_wrapped->initialize(target);
        excl_opt_ref->initialize(target);
        excl_pset->initialize(target);
        ASSERT_TRUE(excl_pset->run({}, target).has_value());
        EXPECT_GE(pset_count, 1u);
        excl_opt_ext->initialize(target);
        excl_nested->initialize(target);
        const auto a_ro_world = ro_world->initialize(target);
        EXPECT_FALSE(ro_world->is_exclusive());

        // Observer rejection on exclusive Extract<...> must throw before reserving entities.
        const auto before_entities = target.entities().used_count();
        EXPECT_THROW(target.add_observer([](On<Add, ExtractCompA>, Extract<std::tuple<World&>>) {}), std::logic_error);
        EXPECT_EQ(target.entities().used_count(), before_entities);

        // Intra-system conflict matrix (all bidirectional combinations throw).
        EXPECT_THROW(make_system_unique([](Extract<std::tuple<World&, Query<Entity>>>) {})->initialize(target),
                     std::runtime_error);
        EXPECT_THROW(make_system_unique([](Extract<std::tuple<Query<Entity>, World&>>) {})->initialize(target),
                     std::runtime_error);
        EXPECT_THROW(make_system_unique([](Extract<std::tuple<World&, const Entities&>>) {})->initialize(target),
                     std::runtime_error);
        EXPECT_THROW(make_system_unique([](Extract<std::tuple<const Entities&, World&>>) {})->initialize(target),
                     std::runtime_error);
        EXPECT_THROW(make_system_unique([](Extract<std::tuple<World&>>, Extract<Query<Entity>>) {})->initialize(target),
                     std::runtime_error);
        EXPECT_THROW(make_system_unique([](Extract<Query<Entity>>, Extract<std::tuple<World&>>) {})->initialize(target),
                     std::runtime_error);
        EXPECT_THROW(
            make_system_unique([](Extract<std::tuple<World&>>, Extract<Res<ExtractAccessSource>>) {})->initialize(target),
            std::runtime_error);
        EXPECT_THROW(
            make_system_unique([](Extract<Res<ExtractAccessSource>>, Extract<std::tuple<World&>>) {})->initialize(target),
            std::runtime_error);
        EXPECT_THROW(make_system_unique([](Extract<std::tuple<World&>>, World&) {})->initialize(target), std::runtime_error);
        EXPECT_THROW(make_system_unique([](World&, Extract<std::tuple<World&>>) {})->initialize(target), std::runtime_error);
        EXPECT_THROW(make_system_unique([](Extract<std::tuple<const World&>>, Extract<std::tuple<World&>>) {})
                         ->initialize(target),
                     std::runtime_error);

        // Data-free source identity/local params and disjoint-world reads remain composable with Extract<World&>.
        auto w_plus_id_1 = make_system_unique(
            [&source](Extract<std::tuple<World&>>, Extract<WorldId> sid) { EXPECT_EQ(WorldId(sid), source.id()); });
        auto w_plus_id_2 = make_system_unique(
            [&source](Extract<WorldId> sid, Extract<std::tuple<World&>>) { EXPECT_EQ(WorldId(sid), source.id()); });
        auto w_plus_local = make_system_unique([](Extract<std::tuple<World&>>, Extract<Local<int>>) {});
        auto dst_ro_plus_src_w = make_system_unique([](const World&, Extract<std::tuple<World&>>) {});
        for (auto* sys : {w_plus_id_1.get(), w_plus_id_2.get(), w_plus_local.get(), dst_ro_plus_src_w.get()}) {
            EXPECT_TRUE(sys->is_exclusive());
            EXPECT_NO_THROW(sys->initialize(target));
            EXPECT_TRUE(sys->run({}, target).has_value());
        }

        // Cross-system FilteredAccessSet incompatibility against Query<Entity> (no component bits).
        auto q_entities = make_system_unique([](Extract<Query<Entity>>) {});
        const auto a_q  = q_entities->initialize(target);
        EXPECT_FALSE(a_excl.is_compatible(a_q));
        EXPECT_FALSE(a_q.is_compatible(a_excl));
        EXPECT_FALSE(a_excl.get_conflicts(a_q).empty());
        EXPECT_FALSE(a_q.get_conflicts(a_excl).empty());
        EXPECT_TRUE(a_ro_world.is_compatible(a_q));
    });
}

TEST(Extract, ExclusiveSourceAccessSerializesParallelExecution) {
    for (const bool use_taskflow : {true, false}) {
        SCOPED_TRACE(testing::Message() << "use_taskflow=" << use_taskflow);
        during_extract([&](World&, World& dst_mt) {
            std::atomic<int> active_writers{0};
            std::atomic<int> active_readers{0};
            std::atomic<bool> overlap_detected{false};
            std::atomic<int> writer_runs{0};
            std::atomic<int> reader_runs{0};
            std::vector<Entity> live_entities;

            Schedule sched(0);
            if (use_taskflow) {
                sched.set_executor(std::make_unique<executors::TaskflowExecutor>(4));
            } else {
                sched.set_executor(std::make_unique<executors::MultithreadClassicExecutor>());
            }
            sched.add_systems(into(
                [&](Extract<std::tuple<World&>> ew) {
                    const int w = ++active_writers;
                    if (w != 1 || active_readers.load(std::memory_order_acquire) != 0) overlap_detected.store(true);
                    World& sw = std::get<0>(ew);
                    if (live_entities.size() > 4) {
                        sw.entity_mut(live_entities.front()).despawn();
                        live_entities.erase(live_entities.begin());
                    }
                    live_entities.push_back(sw.spawn(ExtractCompA{writer_runs.load()}).id());
                    std::this_thread::sleep_for(std::chrono::microseconds(150));
                    if (active_readers.load(std::memory_order_acquire) != 0) overlap_detected.store(true);
                    --active_writers;
                    ++writer_runs;
                },
                [&](Extract<Query<Entity>> q) {
                    ++active_readers;
                    if (active_writers.load(std::memory_order_acquire) != 0) overlap_detected.store(true);
                    volatile std::size_t count = 0;
                    for (auto e : q.iter()) {
                        (void)e;
                        count = count + 1;
                    }
                    std::this_thread::sleep_for(std::chrono::microseconds(150));
                    if (active_writers.load(std::memory_order_acquire) != 0) overlap_detected.store(true);
                    --active_readers;
                    ++reader_runs;
                }));
            ASSERT_TRUE(sched.prepare(false).has_value());
            sched.initialize_systems(dst_mt);

            for (int iter = 0; iter < 30; ++iter) {
                sched.execute(dst_mt);
            }
            EXPECT_EQ(writer_runs.load(), 30);
            EXPECT_EQ(reader_runs.load(), 30);
            EXPECT_FALSE(overlap_detected.load());
        });
    }
}
