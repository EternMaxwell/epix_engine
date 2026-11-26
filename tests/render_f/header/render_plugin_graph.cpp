#include <gtest/gtest.h>

#include <array>
#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/render.hpp>
#include <epix/shader.hpp>
#include <epix/task.hpp>
#include <epix/time.hpp>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <variant>
#include <vector>

namespace {
namespace fg = epix::render::graph;
using namespace epix;
using namespace epix::render;

enum class TestNode { Lead, Tail, Counter };
enum class TestGraph { View };

struct PreparedGraphRow {};

struct CounterState {
    unsigned prepare_calls = 0;
    unsigned run_calls     = 0;
    std::vector<std::optional<ecs::Entity>> observed_views;
    std::vector<unsigned> observed_counters;
};

struct CounterNode final : fg::Node {
    CounterState& state;
    explicit CounterNode(CounterState& s) : state(s) {}

    void prepare(ecs::World&) override { ++state.prepare_calls; }

    STDEXEC::task<std::expected<void, fg::RunError>> run(fg::GraphContext& graph_ctx,
                                                         fg::RenderContext&,
                                                         const ecs::World& world,
                                                         std::optional<ecs::Entity> view) const override {
        const auto graph = world.get_resource<fg::FrameGraph>();
        EXPECT_TRUE(graph && graph->get().contains_node(TestNode::Counter));
        ++state.run_calls;
        state.observed_views.push_back(view);
        state.observed_counters.push_back(state.run_calls);
        co_return std::expected<void, fg::RunError>{};
    }
};

// The host owns the request. Merely installing a node must never make it run.
void visit(app::App& target, TestNode endpoint, std::vector<fg::RunError>* errors = nullptr) {
    target.add_systems(Render, ecs::into([endpoint, errors](const ecs::World& world) {
                                   fg::RenderContext render;
                                   fg::RunnerContext runner{world.resource<fg::FrameGraph>(), render, world};
                                   if (auto done = runner.run_node(endpoint); !done) {
                                       if (errors)
                                           errors->push_back(std::move(done).error());
                                       else
                                           ADD_FAILURE() << fg::to_string(done.error());
                                   }
                               }).in_set(DeclareSystems::VisitGraph));
}
struct TwoFrames final : app::AppRunner {
    unsigned remaining = 2;
    bool step(app::App& main) override {
        main.update();
        auto& sub = main.sub_app_mut(Render);
        sub.extract(main);
        sub.update();
        return --remaining != 0;
    }
    void exit(app::App& main) override { main.run_schedules(app::PreExit, app::Exit, app::PostExit); }
};

std::optional<app::App> make_render_test_app(bool synchronous) {
    task::IoTaskPool::get_or_init(task::TaskPoolBuilder{}.num_threads(4).build());
    auto app = app::App::create();
    try {
        app.add_plugins(time::TimePlugin{}, assets::AssetPlugin{},
                        RenderPlugin{.synchronous_pipeline_compilation = synchronous});
    } catch (const std::runtime_error& e) {
        if (std::string_view(e.what()) != "Failed to request WebGPU adapter") throw;
        return std::nullopt;
    }
    return app;
}

shader::Shader simple_compute_shader() {
    constexpr std::string_view source =
        "[[vk::binding(0, 0)]] RWStructuredBuffer<uint> out_buf;\n"
        "[shader(\"compute\")] [numthreads(1, 1, 1)]\n"
        "void main(uint3 id : SV_DispatchThreadID) { out_buf[id.x] = 33u; }\n";
    return shader::Shader::from_slang(std::string(source), "render_plugin_graph_probe.slang");
}

struct PublishedBindingData {
    int binding_version = 0;
};

struct PublishedDrawerData {
    int draw_count = 0;
};

struct OrderingProbeState {
    std::vector<std::string> stages;
    bool p1_pending_in_edit     = false;
    bool p1_ready_in_known      = false;
    bool p1_ready_in_node       = false;
    bool p2_pending_in_allocate = false;
    bool p2_ready_frame2_known  = false;
    int seen_binding_version    = -1;
    int seen_draw_count         = -1;
    std::optional<CachedComputePipelineId> p1;
    std::optional<CachedComputePipelineId> p2;
};

struct OrderingProbeNode final : fg::Node {
    OrderingProbeState& state;
    explicit OrderingProbeNode(OrderingProbeState& s) : state(s) {}

    STDEXEC::task<std::expected<void, fg::RunError>> run(fg::GraphContext&,
                                                         fg::RenderContext&,
                                                         const ecs::World& world,
                                                         std::optional<ecs::Entity> view) const override {
        state.stages.emplace_back("visit_graph");

        if (const auto bindings = world.get_resource<PublishedBindingData>()) {
            state.seen_binding_version = bindings->get().binding_version;
        }
        if (const auto drawers = world.get_resource<PublishedDrawerData>()) {
            state.seen_draw_count = drawers->get().draw_count;
        }
        if (state.p1) {
            if (const auto server = world.get_resource<PipelineServer>()) {
                state.p1_ready_in_node = server->get().get_compute_pipeline(*state.p1).has_value();
            }
        }
        co_return std::expected<void, fg::RunError>{};
    }
};

struct FailureControlState {
    unsigned lead_prepares = 0;
    unsigned lead_runs     = 0;
    unsigned tail_prepares = 0;
    unsigned tail_runs     = 0;
    unsigned cleanup_runs  = 0;
    bool fail_lead_run     = false;
    bool throw_lead_run    = false;
};

struct ControlledNode final : fg::Node {
    FailureControlState& state;
    bool is_lead = false;
    ControlledNode(FailureControlState& s, bool lead) : state(s), is_lead(lead) {}

    void prepare(ecs::World&) override {
        if (is_lead) {
            ++state.lead_prepares;
        } else {
            ++state.tail_prepares;
        }
    }

    STDEXEC::task<std::expected<void, fg::RunError>> run(fg::GraphContext&,
                                                         fg::RenderContext&,
                                                         const ecs::World&,
                                                         std::optional<ecs::Entity> view) const override {
        if (is_lead) {
            ++state.lead_runs;
            if (state.throw_lead_run) {
                state.throw_lead_run = false;
                throw std::runtime_error("plugin node threw exception");
            }
            if (state.fail_lead_run) {
                state.fail_lead_run = false;
                co_return std::unexpected(fg::NodeRunError{fg::NodeRunError::MissingView{}});
            }
        } else {
            ++state.tail_runs;
        }
        co_return std::expected<void, fg::RunError>{};
    }
};

static_assert(std::is_enum_v<DeclareSystems>);
static_assert(!std::same_as<DeclareSystems, RenderSystems>);

}  // namespace

TEST(render_plugin_graph, b01_two_frame_host_runs_retained_root_node_via_render_plugin) {
    CounterState state;
    std::vector<unsigned> runs_seen_in_encode;
    unsigned graph_add_events    = 0;
    unsigned graph_remove_events = 0;

    auto app_opt = make_render_test_app(false);
    if (!app_opt) GTEST_SKIP() << "Failed to request WebGPU adapter";
    auto& main = *app_opt;

    auto& render_app = main.sub_app_mut(Render);
    render_app.add_systems(Render, ecs::into([](ecs::World& w) {
                                       // Structural edits precede every node's QueryState refresh.
                                       const auto owner = w.resource_entity<fg::FrameGraph>();
                                       ASSERT_TRUE(owner);
                                       w.entity_mut(*owner).insert(PreparedGraphRow{});
                                   }).in_set(RenderSystems::Edit));
    visit(render_app, TestNode::Counter);
    ASSERT_TRUE(render_app.world().get_resource<fg::FrameGraph>().has_value());
    render_app.world_mut().add_observer([&](ecs::On<ecs::Add, fg::FrameGraph>) { ++graph_add_events; });
    render_app.world_mut().add_observer([&](ecs::On<ecs::Remove, fg::FrameGraph>) { ++graph_remove_events; });
    {
        auto& graph = render_app.world_mut().resource_mut<fg::FrameGraph>();
        auto reg    = graph.add_node<CounterNode>(TestNode::Counter, state);
        ASSERT_TRUE(reg.has_value());
    }
    render_app.add_systems(
        Render, ecs::into([&]() { runs_seen_in_encode.push_back(state.run_calls); }).in_set(RenderSystems::Encode));

    main.set_runner(std::make_unique<TwoFrames>());
    main.run();

    EXPECT_EQ(state.prepare_calls, 2u);
    EXPECT_EQ(state.run_calls, 2u);
    EXPECT_EQ(state.observed_views, (std::vector<std::optional<ecs::Entity>>{std::nullopt, std::nullopt}));
    EXPECT_EQ(state.observed_counters, (std::vector<unsigned>{1u, 2u}));
    EXPECT_EQ(runs_seen_in_encode, (std::vector<unsigned>{1u, 2u}));
    EXPECT_EQ(graph_add_events, 0u);
    EXPECT_EQ(graph_remove_events, 0u);
    EXPECT_TRUE(render_app.world().get_resource<fg::FrameGraph>().has_value());
}

TEST(render_plugin_graph, declare_systems_ordering_pipeline_relocation_and_earlier_published_data) {
    OrderingProbeState state;
    unsigned render_frame = 0;

    auto app_opt = make_render_test_app(true);
    if (!app_opt) GTEST_SKIP() << "Failed to request WebGPU adapter";
    auto& main = *app_opt;

    const auto shader_handle = main.resource_mut<assets::Assets<shader::Shader>>().add(simple_compute_shader());

    auto& render_app = main.sub_app_mut(Render);
    visit(render_app, TestNode::Lead);
    ASSERT_TRUE(render_app.world_mut()
                    .resource_mut<fg::FrameGraph>()
                    .add_node<OrderingProbeNode>(TestNode::Lead, state)
                    .has_value());

    render_app
        .add_systems(
            Render, ecs::into([&](ecs::Res<PipelineServer> server) {
                        ++render_frame;
                        state.stages.clear();
                        state.stages.emplace_back("edit");
                        if (render_frame == 1u) {
                            state.p1 = server->queue_compute_pipeline({.label         = "probe-p1",
                                                                       .layout_policy = PipelineLayoutPolicy::Reflected,
                                                                       .shader        = shader_handle,
                                                                       .entry_point   = "main"});
                            auto res = server->get_compute_pipeline(*state.p1);
                            state.p1_pending_in_edit =
                                !res.has_value() && std::holds_alternative<GetPipelineNotReady>(res.error());
                        }
                    }).in_set(RenderSystems::Edit))
        .add_systems(Render, ecs::into([&](ecs::Commands commands, ecs::Res<PipelineServer> server) {
                                 state.stages.emplace_back("known_bindings");
                                 commands.insert_resource(
                                     PublishedBindingData{.binding_version = static_cast<int>(render_frame * 10u)});
                                 if (render_frame == 1u && state.p1) {
                                     state.p1_ready_in_known = server->get_compute_pipeline(*state.p1).has_value();
                                 }
                                 if (render_frame == 2u && state.p2) {
                                     state.p2_ready_frame2_known = server->get_compute_pipeline(*state.p2).has_value();
                                 }
                             }).in_set(DeclareSystems::KnownBindings))
        .add_systems(Render, ecs::into([&](ecs::Commands commands) {
                                 state.stages.emplace_back("refresh_drawers");
                                 commands.insert_resource(
                                     PublishedDrawerData{.draw_count = static_cast<int>(render_frame + 5u)});
                             }).in_set(DeclareSystems::RefreshDrawers))
        .add_systems(
            Render, ecs::into([&](ecs::Res<PipelineServer> server) {
                        state.stages.emplace_back("after_visit");
                        if (render_frame == 1u) {
                            state.p2 = server->queue_compute_pipeline({.label         = "probe-p2",
                                                                       .layout_policy = PipelineLayoutPolicy::Reflected,
                                                                       .shader        = shader_handle,
                                                                       .entry_point   = "main"});
                        }
                    })
                        .in_set(RenderSystems::Declare)
                        .after(DeclareSystems::VisitGraph))
        .add_systems(Render, ecs::into([&](ecs::Res<PipelineServer> server) {
                                 state.stages.emplace_back("allocate");
                                 if (render_frame == 1u && state.p2) {
                                     auto res = server->get_compute_pipeline(*state.p2);
                                     state.p2_pending_in_allocate =
                                         !res.has_value() && std::holds_alternative<GetPipelineNotReady>(res.error());
                                 }
                             }).in_set(RenderSystems::Allocate))
        .add_systems(Render, ecs::into([&]() { state.stages.emplace_back("cleanup"); }).in_set(RenderSystems::Cleanup));

    // Frame 1: P1 queued in Edit compiles in InstallPipelines before KnownBindings/VisitGraph; P2 queued after
    // VisitGraph stays pending through Allocate.
    main.update();
    render_app.extract(main);
    render_app.update();

    EXPECT_EQ(state.stages, (std::vector<std::string>{"edit", "known_bindings", "refresh_drawers", "visit_graph",
                                                      "after_visit", "allocate", "cleanup"}));
    EXPECT_TRUE(state.p1_pending_in_edit);
    EXPECT_TRUE(state.p1_ready_in_known);
    EXPECT_TRUE(state.p1_ready_in_node);
    EXPECT_TRUE(state.p2_pending_in_allocate);
    EXPECT_EQ(state.seen_binding_version, 10);
    EXPECT_EQ(state.seen_draw_count, 6);

    // Frame 2: P2 is compiled in Frame 2's InstallPipelines before KnownBindings, and published data refreshes for
    // VisitGraph.
    main.update();
    render_app.extract(main);
    render_app.update();

    EXPECT_TRUE(state.p2_ready_frame2_known);
    EXPECT_EQ(state.seen_binding_version, 20);
    EXPECT_EQ(state.seen_draw_count, 7);
}

TEST(render_plugin_graph, node_error_and_runner_cycle_run_cleanup_and_recover_next_frame) {
    FailureControlState state;

    auto app_opt = make_render_test_app(false);
    if (!app_opt) GTEST_SKIP() << "Failed to request WebGPU adapter";
    auto& main       = *app_opt;
    auto& render_app = main.sub_app_mut(Render);
    std::vector<fg::RunError> errors;
    visit(render_app, TestNode::Tail, &errors);

    {
        auto& graph = render_app.world_mut().resource_mut<fg::FrameGraph>();
        ASSERT_TRUE(graph.add_node<ControlledNode>(TestNode::Lead, state, true).has_value());
        ASSERT_TRUE(graph.add_node<ControlledNode>(TestNode::Tail, state, false).has_value());
        ASSERT_TRUE(graph.add_edge(TestNode::Lead, TestNode::Tail).has_value());
    }
    render_app.add_systems(Render, ecs::into([&]() { ++state.cleanup_runs; }).in_set(RenderSystems::Cleanup));

    auto step_frame = [&] {
        main.update();
        render_app.extract(main);
        ASSERT_NO_THROW(render_app.update());
    };

    // Frame 1: healthy baseline.
    step_frame();
    EXPECT_EQ(state.lead_prepares, 1u);
    EXPECT_EQ(state.lead_runs, 1u);
    EXPECT_EQ(state.tail_prepares, 1u);
    EXPECT_EQ(state.tail_runs, 1u);
    EXPECT_EQ(state.cleanup_runs, 1u);

    // Frame 2: Lead returns NodeRunError. Tail is skipped and Cleanup still executes.
    state.fail_lead_run = true;
    step_frame();
    EXPECT_EQ(state.lead_prepares, 2u);
    EXPECT_EQ(state.lead_runs, 2u);
    EXPECT_EQ(state.tail_prepares, 2u);
    EXPECT_EQ(state.tail_runs, 1u);
    EXPECT_EQ(state.cleanup_runs, 2u);
    ASSERT_TRUE(render_app.world().get_resource<fg::FrameGraph>().has_value());

    // Frame 3: Next healthy frame succeeds on the retained graph.
    step_frame();
    EXPECT_EQ(state.lead_runs, 3u);
    EXPECT_EQ(state.tail_runs, 2u);
    EXPECT_EQ(state.cleanup_runs, 3u);

    // Frame 4: Both nodes are prepared, but the cycle stops the runner from invoking either.
    ASSERT_TRUE(
        render_app.world_mut().resource_mut<fg::FrameGraph>().add_edge(TestNode::Tail, TestNode::Lead).has_value());
    step_frame();
    EXPECT_EQ(state.lead_prepares, 4u);
    EXPECT_EQ(state.lead_runs, 3u);
    EXPECT_EQ(state.tail_prepares, 4u);
    EXPECT_EQ(state.tail_runs, 2u);
    EXPECT_EQ(state.cleanup_runs, 4u);

    // Frame 5: Repair topology -> next healthy frame succeeds cleanly.
    ASSERT_TRUE(
        render_app.world_mut().resource_mut<fg::FrameGraph>().remove_edge(TestNode::Tail, TestNode::Lead).has_value());
    step_frame();
    EXPECT_EQ(state.lead_prepares, 5u);
    EXPECT_EQ(state.lead_runs, 4u);
    EXPECT_EQ(state.tail_prepares, 5u);
    EXPECT_EQ(state.tail_runs, 3u);
    EXPECT_EQ(state.cleanup_runs, 5u);
    ASSERT_EQ(errors.size(), 2u);
    EXPECT_TRUE(std::holds_alternative<fg::NodeRunError>(errors[0].data));
    EXPECT_TRUE(std::holds_alternative<fg::RunError::Cycle>(errors[1].data));
}

TEST(render_plugin_graph, cpp_exception_from_node_leaves_the_root_installed) {
    FailureControlState state;
    std::array<CounterState, 2> transient;
    unsigned frame = 0;

    auto app_opt = make_render_test_app(false);
    if (!app_opt) GTEST_SKIP() << "Failed to request WebGPU adapter";
    auto& main       = *app_opt;
    auto& render_app = main.sub_app_mut(Render);
    visit(render_app, TestNode::Tail);

    {
        auto& graph = render_app.world_mut().resource_mut<fg::FrameGraph>();
        ASSERT_TRUE(graph.add_node<ControlledNode>(TestNode::Lead, state, true).has_value());
        ASSERT_TRUE(graph.add_node<ControlledNode>(TestNode::Tail, state, false).has_value());
        ASSERT_TRUE(graph.add_edge(TestNode::Lead, TestNode::Tail).has_value());
    }

    render_app.add_systems(
        Render, ecs::into([&](ecs::ResMut<fg::FrameGraph> g) {
                    ASSERT_LT(frame, transient.size());
                    ASSERT_TRUE(g->add_node(TestNode::Counter, std::make_unique<CounterNode>(transient[frame++]),
                                            fg::NodeLifetime::Transient));
                    ASSERT_TRUE(g->add_edge(TestNode::Lead, TestNode::Counter));
                    ASSERT_TRUE(g->add_edge(TestNode::Counter, TestNode::Tail));
                }).in_set(RenderSystems::Edit));
    state.throw_lead_run = true;
    main.update();
    render_app.extract(main);
    EXPECT_THROW((void)render_app.run_schedule(Render), std::runtime_error);

    EXPECT_EQ(state.lead_runs, 1u);
    EXPECT_EQ(state.tail_runs, 0u);
    ASSERT_TRUE(render_app.world().get_resource<fg::FrameGraph>().has_value());

    // Structural edits between runs and the subsequent healthy schedule run succeed.
    ASSERT_TRUE(
        render_app.world_mut().resource_mut<fg::FrameGraph>().add_edge(TestNode::Tail, TestNode::Lead).has_value());
    ASSERT_TRUE(
        render_app.world_mut().resource_mut<fg::FrameGraph>().remove_edge(TestNode::Tail, TestNode::Lead).has_value());
    main.update();
    render_app.extract(main);
    EXPECT_TRUE(render_app.run_schedule(Render));
    EXPECT_EQ(transient[0].run_calls, 0u);
    EXPECT_EQ(transient[1].run_calls, 1u);
    EXPECT_FALSE(render_app.world().resource<fg::FrameGraph>().contains_node(TestNode::Counter));
    EXPECT_EQ(state.lead_runs, 2u);
    EXPECT_EQ(state.tail_runs, 1u);
}

TEST(render_plugin_graph, prepare_refreshes_manual_query_in_an_unvisited_subgraph) {
    struct Row {
        unsigned value;
    };
    using Query = ecs::QueryState<ecs::Item<const Row&>>;
    struct Reader final : fg::Node {
        Query query;
        const ecs::Entity& entity;
        unsigned& observed;

        Reader(ecs::World& world, const ecs::Entity& entity, unsigned& observed)
            : query(Query::create_uninit(world)), entity(entity), observed(observed) {}

        void prepare(ecs::World& world) override { query.update_archetypes(world); }

        STDEXEC::task<std::expected<void, fg::RunError>> run(
            fg::GraphContext&, fg::RenderContext&, const ecs::World& world, std::optional<ecs::Entity>) const override {
            if (auto row = query.get_manual(world, entity)) observed = std::get<0>(*row).value;
            co_return std::expected<void, fg::RunError>{};
        }
    };

    unsigned observed = 0;
    ecs::Entity entity{};
    unsigned frame = 0;
    auto app = make_render_test_app(false);
    if (!app) GTEST_SKIP() << "Failed to request WebGPU adapter";
    auto& render_app = app->sub_app_mut(Render);
    auto& world = render_app.world_mut();
    auto child = world.resource_mut<fg::FrameGraph>().add_sub_graph(TestGraph::View);
    ASSERT_TRUE(child);
    ASSERT_TRUE(child->get().add_node<Reader>(TestNode::Counter, world, entity, observed));

    render_app.add_systems(Render, ecs::into([&](ecs::World& world) {
                               if (++frame == 2) entity = world.spawn(Row{42}).id();
                           }).in_set(RenderSystems::Edit));
    render_app.add_systems(Render, ecs::into([&](const ecs::World& world) {
                               if (frame != 2) return;
                               fg::RenderContext render;
                               fg::RunnerContext runner{world.resource<fg::FrameGraph>(), render, world};
                               auto done = runner.subgraph(TestGraph::View, {}).run_node(TestNode::Counter);
                               ASSERT_TRUE(done) << fg::to_string(done.error());
                           }).in_set(DeclareSystems::VisitGraph));

    for (unsigned i = 0; i < 2; ++i) {
        app->update();
        render_app.extract(*app);
        ASSERT_TRUE(render_app.run_schedule(Render));
    }
    EXPECT_EQ(observed, 42u);
}

TEST(render_plugin_graph, cleanup_retires_transient_nodes_and_preserves_retained_edges_in_subgraphs) {
    // The root and child visitors can run in parallel.
    std::array<FailureControlState, 2> retained;
    std::array<CounterState, 2> transient;
    auto app = make_render_test_app(false);
    if (!app) GTEST_SKIP() << "Failed to request WebGPU adapter";
    auto& render_app = app->sub_app_mut(Render);
    auto& root = render_app.world_mut().resource_mut<fg::FrameGraph>();
    auto child = root.add_sub_graph(TestGraph::View);
    ASSERT_TRUE(child);
    const std::array graphs{&root, &child->get()};
    for (std::size_t i = 0; i < graphs.size(); ++i) {
        auto* graph = graphs[i];
        ASSERT_TRUE(graph->add_node(TestNode::Counter, std::make_unique<CounterNode>(transient[i]),
                                    fg::NodeLifetime::Transient));
        ASSERT_TRUE(graph->add_node<ControlledNode>(TestNode::Lead, retained[i], true));
        ASSERT_TRUE(graph->add_node<ControlledNode>(TestNode::Tail, retained[i], false));
        ASSERT_TRUE(graph->add_edge(TestNode::Counter, TestNode::Lead));
        ASSERT_TRUE(graph->add_edge(TestNode::Lead, TestNode::Tail));
    }
    visit(render_app, TestNode::Tail);
    render_app.add_systems(Render, ecs::into([](const ecs::World& world) {
                               fg::RenderContext render;
                               fg::RunnerContext runner{world.resource<fg::FrameGraph>(), render, world};
                               auto done = runner.subgraph(TestGraph::View, {}).run_node(TestNode::Tail);
                               ASSERT_TRUE(done) << fg::to_string(done.error());
                           }).in_set(DeclareSystems::VisitGraph));

    const auto step = [&] {
        app->update();
        render_app.extract(*app);
        ASSERT_TRUE(render_app.run_schedule(Render));
    };
    step();
    for (std::size_t i = 0; i < graphs.size(); ++i) {
        EXPECT_EQ(transient[i].run_calls, 1u);
        EXPECT_EQ(retained[i].lead_runs, 1u);
        EXPECT_EQ(retained[i].tail_runs, 1u);
    }
    const auto& graph = render_app.world().resource<fg::FrameGraph>();
    const auto view = graph.get_sub_graph(TestGraph::View);
    ASSERT_TRUE(view);
    for (const auto* scope : {&graph, &view->get()}) {
        EXPECT_FALSE(scope->contains_node(TestNode::Counter));
        EXPECT_EQ(scope->edge_count(), 1u);
        EXPECT_TRUE(scope->contains_edge(TestNode::Lead, TestNode::Tail));
    }
    step();
    for (std::size_t i = 0; i < graphs.size(); ++i) {
        EXPECT_EQ(transient[i].run_calls, 1u);
        EXPECT_EQ(retained[i].lead_runs, 2u);
        EXPECT_EQ(retained[i].tail_runs, 2u);
    }
}
