#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/extract.hpp>
#include <epix/render.hpp>
#include <epix/render/window.hpp>
#include <epix/shader.hpp>
#include <epix/task.hpp>
#include <epix/time.hpp>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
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

std::optional<app::App> make_render_test_app(bool synchronous, bool camera_views = true) {
    task::IoTaskPool::get_or_init(task::TaskPoolBuilder{}.num_threads(4).build());
    auto app = app::App::create();
    try {
        app.add_plugins(time::TimePlugin{}, assets::AssetPlugin{},
                        RenderPlugin{.synchronous_pipeline_compilation = synchronous, .camera_views = camera_views});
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
    bool p1_pending_in_queue     = false;
    bool p1_ready_in_prepare     = false;
    bool p1_ready_in_node        = false;
    bool p2_pending_in_cleanup   = false;
    bool p2_ready_frame2_prepare = false;
    int prepared_draw_count      = -1;
    int seen_binding_version     = -1;
    int seen_draw_count          = -1;
    std::optional<CachedComputePipelineId> p1;
    std::optional<CachedComputePipelineId> p2;
};

struct OrderingProbeNode final : fg::Node {
    OrderingProbeState& state;
    explicit OrderingProbeNode(OrderingProbeState& s) : state(s) {}

    void prepare(ecs::World& world) override {
        if (const auto drawers = world.get_resource<PublishedDrawerData>()) {
            state.prepared_draw_count = drawers->get().draw_count;
        }
    }

    STDEXEC::task<std::expected<void, fg::RunError>> run(fg::GraphContext&,
                                                         fg::RenderContext&,
                                                         const ecs::World& world,
                                                         std::optional<ecs::Entity> view) const override {
        state.stages.emplace_back("encode");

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

struct ExtractedProbe {
    int value;
};
struct PersistentValue {
    int value;
};
struct LifetimeResource {
    int value;
};
struct GatheredValue {};
struct RemovedValue {};
struct ScratchValue {};
struct SparseScratch {};

struct DemoteOnRemove {
    ecs::Entity target;

    static void on_remove(ecs::World& world, ecs::HookContext ctx) {
        const auto target = world.entity(ctx.entity).get<DemoteOnRemove>()->get().target;
        world.command_queue().push([target](ecs::World& w) {
            if (auto row = w.get_entity_mut(target)) row->remove<RetainedRenderEntity>();
        });
    }
};

}  // namespace

template <>
struct epix::ecs::sparse_component<SparseScratch> : std::true_type {};

TEST(render_plugin_graph, b01_encode_runs_retained_root_without_camera_integration) {
    CounterState state;
    std::vector<unsigned> runs_seen_in_cleanup;
    unsigned graph_add_events    = 0;
    unsigned graph_remove_events = 0;

    auto app_opt = make_render_test_app(false, false);
    if (!app_opt) GTEST_SKIP() << "Failed to request WebGPU adapter";
    auto& main = *app_opt;

    auto& render_app = main.sub_app_mut(Render);
    const auto camera = main.world_mut().spawn(epix::camera::Camera{}, transform::GlobalTransform{}).id();
    EXPECT_FALSE(main.world().entity(camera).contains<extract::SyncToWorld>());
    EXPECT_FALSE(main.world().entity(camera).contains<view::Msaa>());
    EXPECT_FALSE(main.world().get_resource<texture::ManualTextureViews>());
    EXPECT_FALSE(render_app.world().get_resource<render::camera::SortedCameras>());
    EXPECT_FALSE(render_app.world().get_resource<render::window::ExtractedWindows>());
    EXPECT_FALSE(render_app.world().get_resource<view::ViewTargetAttachments>());
    EXPECT_TRUE(render_app.world().get_resource<wgpu::Device>());
    EXPECT_TRUE(render_app.world().get_resource<PipelineServer>());
    render_app.add_systems(Render, ecs::into([](ecs::World& w) {
                                       // Structural edits precede every node's QueryState refresh.
                                       const auto owner = w.resource_entity<fg::FrameGraph>();
                                       ASSERT_TRUE(owner);
                                       w.entity_mut(*owner).insert(PreparedGraphRow{});
                                   }).in_set(RenderSystems::Queue));
    ASSERT_TRUE(render_app.world().get_resource<fg::FrameGraph>().has_value());
    render_app.world_mut()
        .add_observer([&](ecs::On<ecs::Add, fg::FrameGraph>) { ++graph_add_events; })
        .insert(RetainedRenderEntity{});
    render_app.world_mut()
        .add_observer([&](ecs::On<ecs::Remove, fg::FrameGraph>) { ++graph_remove_events; })
        .insert(RetainedRenderEntity{});
    {
        auto& graph = render_app.world_mut().resource_mut<fg::FrameGraph>();
        ASSERT_TRUE(graph.add_node<CounterNode>(TestNode::Counter, state));
    }
    render_app.add_systems(
        Render, ecs::into([&]() { runs_seen_in_cleanup.push_back(state.run_calls); }).in_set(RenderSystems::Cleanup));

    main.set_runner(std::make_unique<TwoFrames>());
    main.run();

    EXPECT_EQ(state.prepare_calls, 2u);
    EXPECT_EQ(state.run_calls, 2u);
    EXPECT_EQ(state.observed_views, (std::vector<std::optional<ecs::Entity>>{std::nullopt, std::nullopt}));
    EXPECT_EQ(state.observed_counters, (std::vector<unsigned>{1u, 2u}));
    EXPECT_EQ(runs_seen_in_cleanup, (std::vector<unsigned>{1u, 2u}));
    EXPECT_EQ(graph_add_events, 0u);
    EXPECT_EQ(graph_remove_events, 0u);
    EXPECT_TRUE(render_app.world().get_resource<fg::FrameGraph>().has_value());
    EXPECT_FALSE(render_app.world().try_query<const render::camera::ExtractedCamera&>());
    EXPECT_FALSE(render_app.world().try_query<const InViews&>());
}

TEST(texture_cache, loans_are_exclusive_per_frame_and_idle_entries_expire) {
    auto main = make_render_test_app(false, false);
    if (!main) GTEST_SKIP() << "Failed to request WebGPU adapter";
    auto& app = main->sub_app_mut(Render);
    using render_resource::CachedTexture;
    using render_resource::TextureCache;

    const auto descriptor = wgpu::TextureDescriptor{}
                                .setLabel("pool reuse")
                                .setSize({8, 8, 1})
                                .setFormat(wgpu::TextureFormat::eRGBA8Unorm)
                                .setUsage(wgpu::TextureUsage::eRenderAttachment);
    std::array<CachedTexture, 2> loans;
    std::size_t requested = 2;
    app.add_systems(Render, ecs::into([&](ecs::Res<TextureCache> cache) {
                            for (std::size_t i = 0; i < requested; ++i) loans[i] = cache->get(descriptor);
                        }).in_set(RenderSystems::Prepare));
    const auto frame = [&] { return app.run_schedule(Render); };
    const auto& cache = app.world().resource<TextureCache>();

    EXPECT_TRUE(cache.is_empty());
    ASSERT_TRUE(frame());
    const auto [first, spare] = loans;
    ASSERT_TRUE(first.texture && first.default_view);
    ASSERT_TRUE(spare.texture && spare.default_view);
    EXPECT_NE(first.texture.raw(), spare.texture.raw());
    EXPECT_NE(first.default_view.raw(), spare.default_view.raw());

    requested = 1;
    ASSERT_TRUE(frame());
    EXPECT_EQ(loans[0].texture.raw(), first.texture.raw());
    EXPECT_EQ(loans[0].default_view.raw(), first.default_view.raw());

    // Borrow the spare again just before it would expire, resetting its age.
    requested = 2;
    ASSERT_TRUE(frame());
    EXPECT_EQ(loans[1].texture.raw(), spare.texture.raw());
    EXPECT_EQ(loans[1].default_view.raw(), spare.default_view.raw());

    requested = 1;
    ASSERT_TRUE(frame());
    ASSERT_TRUE(frame());

    requested = 2;
    ASSERT_TRUE(frame());
    EXPECT_EQ(loans[0].texture.raw(), first.texture.raw());
    ASSERT_TRUE(loans[1].texture && loans[1].default_view);
    EXPECT_NE(loans[1].texture.raw(), spare.texture.raw());
    EXPECT_NE(loans[1].texture.raw(), first.texture.raw());

    requested = 0;
    ASSERT_TRUE(frame());
    EXPECT_FALSE(cache.is_empty());
    ASSERT_TRUE(frame());
    EXPECT_TRUE(cache.is_empty());
}

TEST(texture_cache, descriptor_variants_reuse_only_matching_texture_and_view) {
    auto main = make_render_test_app(false, false);
    if (!main) GTEST_SKIP() << "Failed to request WebGPU adapter";
    auto& app = main->sub_app_mut(Render);
    using render_resource::CachedTexture;
    using render_resource::TextureCache;
    using Format = wgpu::TextureFormat;
    using Usage = wgpu::TextureUsage;

    const auto base = wgpu::TextureDescriptor{}
                          .setLabel("pool identity")
                          .setSize({8, 8, 1})
                          .setDimension(wgpu::TextureDimension::e2D)
                          .setFormat(Format::eRGBA8Unorm)
                          .setUsage(Usage::eRenderAttachment);
    const std::array descriptors{
        base,
        wgpu::TextureDescriptor(base).setSize({16, 8, 1}),
        wgpu::TextureDescriptor(base).setSize({8, 16, 1}),
        wgpu::TextureDescriptor(base).setSize({8, 8, 2}),
        wgpu::TextureDescriptor(base).setMipLevelCount(2),
        wgpu::TextureDescriptor(base).setSampleCount(4),
        wgpu::TextureDescriptor(base).setFormat(Format::eBGRA8Unorm),
        wgpu::TextureDescriptor(base).setUsage(Usage::eCopySrc),
        wgpu::TextureDescriptor(base).setUsage(Usage::eCopySrc).setDimension(wgpu::TextureDimension::e3D),
        wgpu::TextureDescriptor(base).setLabel("other label"),
        wgpu::TextureDescriptor(base).setViewFormats(std::array{Format::eRGBA8UnormSrgb}),
    };
    std::array<CachedTexture, descriptors.size()> loans;
    bool reverse = false;
    app.add_systems(Render, ecs::into([&](ecs::Res<TextureCache> cache) {
                            for (std::size_t i = 0; i < descriptors.size(); ++i) {
                                const auto index = reverse ? descriptors.size() - 1 - i : i;
                                loans[index] = cache->get(descriptors[index]);
                            }
                        }).in_set(RenderSystems::Prepare));

    ASSERT_TRUE(app.run_schedule(Render));
    const auto first_frame = loans;
    // Reverse the loan order: an omitted field in the cache key would swap the
    // texture identities for any descriptors that collide.
    reverse = true;
    ASSERT_TRUE(app.run_schedule(Render));
    for (std::size_t i = 0; i < descriptors.size(); ++i) {
        SCOPED_TRACE(i);
        ASSERT_TRUE(first_frame[i].texture && first_frame[i].default_view);
        EXPECT_EQ(loans[i].texture.raw(), first_frame[i].texture.raw());
        EXPECT_EQ(loans[i].default_view.raw(), first_frame[i].default_view.raw());
    }
}

TEST(texture_cache, parallel_graph_nodes_borrow_distinct_textures_and_reuse_them_next_frame) {
    using render_resource::CachedTexture;
    using render_resource::TextureCache;
    using Result = std::expected<void, fg::RunError>;
    enum class Pass { First, Second, End };

    struct Gate {
        std::mutex mutex;
        std::condition_variable ready;
        unsigned arrived = 0;
    } gate;
    struct Borrow final : fg::Node {
        const wgpu::TextureDescriptor& descriptor;
        Gate& gate;

        Borrow(const wgpu::TextureDescriptor& descriptor, Gate& gate) : descriptor(descriptor), gate(gate) {}

        STDEXEC::task<Result> run(fg::GraphContext& ctx,
                                  fg::RenderContext&,
                                  const ecs::World& world,
                                  std::optional<ecs::Entity>) const override {
            {
                std::unique_lock lock(gate.mutex);
                if (++gate.arrived == 2) gate.ready.notify_all();
                if (!gate.ready.wait_for(lock, std::chrono::seconds(3), [&] { return gate.arrived == 2; }))
                    throw std::runtime_error("both texture borrowers must be able to run at once");
            }
            auto texture = world.resource<TextureCache>().get(descriptor);
            co_return ctx.set_slot("view", {std::move(texture.default_view)});
        }
    };
    struct Join final : fg::Node {
        std::array<wgpu::TextureView, 2>& views;

        explicit Join(std::array<wgpu::TextureView, 2>& views) : views(views) {}

        STDEXEC::task<Result> run(fg::GraphContext& ctx,
                                  fg::RenderContext&,
                                  const ecs::World&,
                                  std::optional<ecs::Entity>) const override {
            auto [first, second] =
                co_await STDEXEC::when_all(ctx.subgraph(TestGraph::View, {}).get_slot(Pass::First, "view"),
                                           ctx.subgraph(TestGraph::View, {}).get_slot(Pass::Second, "view"));
            if (!first) co_return std::unexpected(std::move(first.error()));
            if (!second) co_return std::unexpected(std::move(second.error()));
            views = {std::get<wgpu::TextureView>(std::move(first->data)),
                     std::get<wgpu::TextureView>(std::move(second->data))};
            co_return Result{};
        }
    };

    auto main = make_render_test_app(false, false);
    if (!main) GTEST_SKIP() << "Failed to request WebGPU adapter";
    auto& app       = main->sub_app_mut(Render);
    auto descriptor = wgpu::TextureDescriptor{}
                          .setSize({8, 8, 1})
                          .setFormat(wgpu::TextureFormat::eRGBA8Unorm)
                          .setUsage(wgpu::TextureUsage::eStorageBinding);
    CachedTexture prepared;
    bool borrow_in_prepare = false;
    std::array<wgpu::TextureView, 2> views;
    auto& graph = app.world_mut().resource_mut<fg::FrameGraph>();
    auto child = graph.add_sub_graph(TestGraph::View);
    ASSERT_TRUE(child);
    ASSERT_TRUE(child->get().add_node<Borrow>(Pass::First, descriptor, gate));
    ASSERT_TRUE(child->get().add_node<Borrow>(Pass::Second, descriptor, gate));
    ASSERT_TRUE(graph.add_node<Join>(Pass::End, views));
    app.add_systems(Render, ecs::into([&](ecs::Res<TextureCache> cache) {
                                gate.arrived = 0;
                                if (borrow_in_prepare) prepared = cache->get(descriptor);
                            }).in_set(RenderSystems::Prepare));

    // Exercise both concurrent first insertion and an existing, fully borrowed pool.
    for (const bool prepare_first : {false, true}) {
        SCOPED_TRACE(prepare_first);
        borrow_in_prepare = prepare_first;
        descriptor.setSize({prepare_first ? 16u : 8u, 8, 1});
        ASSERT_TRUE(app.run_schedule(Render));
        ASSERT_TRUE(views[0] && views[1]);
        EXPECT_NE(views[0].raw(), views[1].raw());
        if (prepare_first) {
            ASSERT_TRUE(prepared.default_view);
            EXPECT_NE(prepared.default_view.raw(), views[0].raw());
            EXPECT_NE(prepared.default_view.raw(), views[1].raw());
        }
        const auto first_prepared = prepared.default_view;
        const auto first_views    = views;
        views                     = {};
        ASSERT_TRUE(app.run_schedule(Render));
        EXPECT_EQ(prepared.default_view.raw(), first_prepared.raw());
        EXPECT_TRUE((views[0].raw() == first_views[0].raw() && views[1].raw() == first_views[1].raw()) ||
                    (views[0].raw() == first_views[1].raw() && views[1].raw() == first_views[0].raw()));
    }
}

TEST(render_plugin_graph, queue_prepare_encode_apply_commands_and_publish_pipelines_in_order) {
    OrderingProbeState state;
    unsigned render_frame = 0;

    auto app_opt = make_render_test_app(true);
    if (!app_opt) GTEST_SKIP() << "Failed to request WebGPU adapter";
    auto& main = *app_opt;

    const auto shader_handle = main.resource_mut<assets::Assets<shader::Shader>>().add(simple_compute_shader());

    auto& render_app = main.sub_app_mut(Render);
    ASSERT_TRUE(render_app.world_mut()
                    .resource_mut<fg::FrameGraph>()
                    .add_node<OrderingProbeNode>(TestNode::Lead, state)
                    .has_value());

    render_app
        .add_systems(
            Render, ecs::into([&](ecs::Res<PipelineServer> server) {
                        ++render_frame;
                        state.stages.clear();
                        state.stages.emplace_back("queue");
                        if (render_frame == 1u) {
                            state.p1 = server->queue_compute_pipeline({.label         = "probe-p1",
                                                                       .layout_policy = PipelineLayoutPolicy::Reflected,
                                                                       .shader        = shader_handle,
                                                                       .entry_point   = "main"});
                            auto res = server->get_compute_pipeline(*state.p1);
                            state.p1_pending_in_queue =
                                !res.has_value() && std::holds_alternative<GetPipelineNotReady>(res.error());
                        }
                    }).in_set(RenderSystems::Queue))
        .add_systems(
            Render,
            ecs::into(
                [&](ecs::Commands commands, ecs::Res<PipelineServer> server) {
                    state.stages.emplace_back("known_bindings");
                    commands.insert_resource(
                        PublishedBindingData{.binding_version = static_cast<int>(render_frame * 10u)});
                    if (render_frame == 1u && state.p1) {
                        state.p1_ready_in_prepare = server->get_compute_pipeline(*state.p1).has_value();
                    }
                    if (render_frame == 2u && state.p2) {
                        state.p2_ready_frame2_prepare = server->get_compute_pipeline(*state.p2).has_value();
                    }
                },
                [&](ecs::Commands commands) {
                    state.stages.emplace_back("refresh_drawers");
                    commands.insert_resource(PublishedDrawerData{.draw_count = static_cast<int>(render_frame + 5u)});
                })
                .chain()
                .in_set(RenderSystems::Prepare))
        .add_systems(
            Render, ecs::into([&](ecs::Res<PipelineServer> server) {
                        state.stages.emplace_back("cleanup");
                        if (render_frame == 1u) {
                            state.p2 = server->queue_compute_pipeline({.label         = "probe-p2",
                                                                       .layout_policy = PipelineLayoutPolicy::Reflected,
                                                                       .shader        = shader_handle,
                                                                       .entry_point   = "main"});
                            const auto res = server->get_compute_pipeline(*state.p2);
                            state.p2_pending_in_cleanup =
                                !res.has_value() && std::holds_alternative<GetPipelineNotReady>(res.error());
                        }
                    }).in_set(RenderSystems::Cleanup));

    // A queued pipeline is available in Prepare and Encode. Queuing after Encode leaves it pending.
    main.update();
    render_app.extract(main);
    render_app.update();

    EXPECT_EQ(state.stages, (std::vector<std::string>{"queue", "known_bindings", "refresh_drawers", "encode", "cleanup"}));
    EXPECT_TRUE(state.p1_pending_in_queue);
    EXPECT_TRUE(state.p1_ready_in_prepare);
    EXPECT_TRUE(state.p1_ready_in_node);
    EXPECT_TRUE(state.p2_pending_in_cleanup);
    EXPECT_EQ(state.prepared_draw_count, 6);
    EXPECT_EQ(state.seen_binding_version, 10);
    EXPECT_EQ(state.seen_draw_count, 6);

    // The next frame processes P2 and refreshes the data used by graph nodes.
    main.update();
    render_app.extract(main);
    render_app.update();

    EXPECT_TRUE(state.p2_ready_frame2_prepare);
    EXPECT_EQ(state.prepared_draw_count, 7);
    EXPECT_EQ(state.seen_binding_version, 20);
    EXPECT_EQ(state.seen_draw_count, 7);
}

TEST(render_plugin_graph, node_error_and_runner_cycle_run_cleanup_and_recover_next_frame) {
    FailureControlState state;

    auto app_opt = make_render_test_app(false);
    if (!app_opt) GTEST_SKIP() << "Failed to request WebGPU adapter";
    auto& main       = *app_opt;
    auto& render_app = main.sub_app_mut(Render);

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
    const auto temporary = render_app.world_mut().spawn(PreparedGraphRow{}).id();
    state.fail_lead_run = true;
    step_frame();
    EXPECT_EQ(state.lead_prepares, 2u);
    EXPECT_EQ(state.lead_runs, 2u);
    EXPECT_EQ(state.tail_prepares, 2u);
    EXPECT_EQ(state.tail_runs, 1u);
    EXPECT_EQ(state.cleanup_runs, 2u);
    EXPECT_FALSE(render_app.world().get_entity(temporary));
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
}

TEST(render_plugin_graph, cpp_exception_from_node_leaves_the_root_installed_and_retires_transients) {
    FailureControlState state;
    std::array<CounterState, 2> transient;
    unsigned frame = 0;

    auto app_opt = make_render_test_app(false);
    if (!app_opt) GTEST_SKIP() << "Failed to request WebGPU adapter";
    auto& main       = *app_opt;
    auto& render_app = main.sub_app_mut(Render);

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
                }).in_set(RenderSystems::Queue));
    state.throw_lead_run = true;
    main.update();
    render_app.extract(main);
    ASSERT_NO_THROW(EXPECT_TRUE(render_app.run_schedule(Render)));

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
                           }).in_set(RenderSystems::Queue));
    render_app.add_systems(Render, ecs::into([&](const ecs::World& world) {
                               if (frame != 2) return;
                               fg::RunnerContext runner{world.resource<fg::FrameGraph>(), world};
                               auto done = runner.subgraph(TestGraph::View, {}).run_node(TestNode::Counter);
                               ASSERT_TRUE(done) << fg::to_string(done.error());
                           }).in_set(RenderSystems::Encode));

    for (unsigned i = 0; i < 2; ++i) {
        app->update();
        render_app.extract(*app);
        ASSERT_TRUE(render_app.run_schedule(Render));
    }
    EXPECT_EQ(observed, 42u);
}

TEST(render_plugin_graph, prepares_a_shared_drawer_once_per_frame_for_both_phases) {
    using namespace ecs;
    using namespace epix::render::phase;
    struct Color {};
    struct Depth {};
    struct Row {
        int value;
    };
    struct SecondFrame {};
    struct Trace {
        int prepares = 0;
        std::vector<std::pair<Entity, int>> draws;
    };
    struct Reader final : DrawFunction {
        std::optional<QueryState<const Row&>> query;
        Trace& trace;

        explicit Reader(Trace& trace) : trace(trace) {}

        void prepare(World& world) override {
            ++trace.prepares;
            if (query)
                query->update_archetypes(world);
            else
                query.emplace(world.query<const Row&>());
        }

        std::expected<void, DrawError> draw(const DrawCall& call) const override {
            const auto row = query->get_manual(call.world, call.entity);
            if (!row) return std::unexpected(DrawError{DrawError::Skip{}});
            trace.draws.emplace_back(call.view, row->get().value);
            return {};
        }
    };
    struct ConsumePhases final : fg::Node {
        STDEXEC::task<std::expected<void, fg::RunError>> run(
            fg::GraphContext&, fg::RenderContext&, const World& world, std::optional<Entity> view) const override {
            if (!view) co_return std::unexpected(fg::NodeRunError{fg::NodeRunError::MissingView{}});
            const auto row = world.entity(*view);
            const wgpu::RenderPassEncoder pass;  // The probe drawer only reads ECS.
            const auto color = row.get<RenderPhase<Color>>();
            const auto depth = row.get<RenderPhase<Depth>>();
            EXPECT_TRUE(color);
            if (color) {
                EXPECT_TRUE(color->get().render(pass, world, *view));
            }
            if (depth) {
                EXPECT_TRUE(depth->get().render(pass, world, *view));
            }
            co_return std::expected<void, fg::RunError>{};
        }
    };

    Trace trace;
    Trace unused;
    auto main = make_render_test_app(false, false);
    if (!main) GTEST_SKIP() << "Failed to request WebGPU adapter";
    auto& target = main->sub_app_mut(Render);
    target.add_plugins(RenderPhasePlugin<Color>{}, RenderPhasePlugin<Depth>{});
    auto& world = target.world_mut();
    const auto left  = world.spawn(RetainedRenderEntity{}, RenderPhase<Color>{}, RenderPhase<Depth>{}).id();
    const auto right = world.spawn(RetainedRenderEntity{}, RenderPhase<Color>{}).id();
    const auto source = world.spawn(RetainedRenderEntity{}).id();

    const auto& registry = target.world().resource<DrawFunctions>();
    registry.add<Reader>(unused);
    const auto id = registry.add<Reader>(trace);
    auto child = world.resource_mut<fg::FrameGraph>().add_sub_graph(TestGraph::View);
    ASSERT_TRUE(child);
    ASSERT_TRUE(child->get().add_node<ConsumePhases>(TestNode::Counter));

    target.add_systems(
        Render, into([=](Query<Mut<RenderPhase<Color>>> colors, Query<Mut<RenderPhase<Depth>>> depths) {
                   for (auto color : colors.iter()) {
                       EXPECT_TRUE(color.get().items.empty());
                       color->items.push_back({id, source});
                   }
                   for (auto depth : depths.iter()) {
                       EXPECT_TRUE(depth.get().items.empty());
                       depth->items.push_back({id, source});
                   }
               }).in_set(RenderSystems::Queue));
    int frame = 0;
    target.add_systems(Render, into([&](Commands commands) {
                               // Both values appear in new archetypes, via deferred edits.
                               if (++frame == 1) {
                                   commands.entity(source).insert(Row{11});
                               } else {
                                   commands.entity(source).insert(Row{22}, SecondFrame{});
                               }
                           }).in_set(RenderSystems::Prepare));
    target.add_systems(Render, into([=](const World& world) {
                               fg::RunnerContext runner{world.resource<fg::FrameGraph>(), world};
                               for (const auto view : {left, right}) {
                                   const auto done = runner.subgraph(TestGraph::View, view).run_node(TestNode::Counter);
                                   ASSERT_TRUE(done) << fg::to_string(done.error());
                               }
                           }).in_set(RenderSystems::Encode));

    for (const int i : {1, 2}) {
        main->update();
        target.extract(*main);
        ASSERT_TRUE(target.run_schedule(Render));
        EXPECT_EQ(trace.prepares, i);
        EXPECT_EQ(unused.prepares, i);
        EXPECT_TRUE(unused.draws.empty());
        const auto value = i * 11;
        EXPECT_EQ(trace.draws, (std::vector{std::pair{left, value}, std::pair{left, value}, std::pair{right, value}}));
        trace.draws.clear();
    }
}

TEST(render_plugin_graph, phase_ranges_can_sample_a_snapshot_taken_between_passes) {
    using namespace ecs;
    using namespace epix::render::phase;
    struct SceneColor {};
    struct PreparedDraw {
        wgpu::RenderPipeline pipeline;
        wgpu::BindGroup snapshot;
    };
    struct DrawTrace {
        std::vector<Entity> entities;
        std::size_t first_pass_end = 0;
    } trace;
    struct Draw final : DrawFunction {
        DrawTrace& trace;
        explicit Draw(DrawTrace& trace) : trace(trace) {}

        std::expected<void, DrawError> draw(const DrawCall& call) const override {
            const auto row = call.world.entity(call.entity).get<PreparedDraw>();
            if (!row) return std::unexpected(DrawError{DrawError::Skip{}});
            trace.entities.push_back(call.entity);
            const auto& [pipeline, snapshot] = row->get();
            call.pass.setPipeline(pipeline);
            if (snapshot) {
                call.pass.setScissorRect(1, 0, 1, 1);
                call.pass.setBindGroup(0, snapshot, std::span<const std::uint32_t>{});
            }
            call.pass.draw(3, 1, 0, 0);
            if (snapshot) call.pass.setScissorRect(0, 0, 2, 1);
            return {};
        }
    };
    struct Record final : fg::Node {
        wgpu::Texture scene;
        wgpu::Texture snapshot;
        wgpu::Buffer readback;
        DrawTrace& trace;

        Record(wgpu::Texture scene, wgpu::Texture snapshot, wgpu::Buffer readback, DrawTrace& trace)
            : scene(std::move(scene)), snapshot(std::move(snapshot)), readback(std::move(readback)), trace(trace) {}

        STDEXEC::task<std::expected<void, fg::RunError>> run(fg::GraphContext&,
                                                             fg::RenderContext& render,
                                                             const World& world,
                                                             std::optional<Entity> view) const override {
            if (!view) co_return std::unexpected(fg::NodeRunError{fg::NodeRunError::MissingView{}});
            const auto& phase     = world.entity(*view).get<RenderPhase<SceneColor>>().value().get();
            const auto& encoder   = render.command_encoder();
            const auto scene_view = scene.createView();
            auto attachment       = wgpu::RenderPassColorAttachment{}
                                        .setView(scene_view)
                                        .setDepthSlice(~0u)
                                        .setLoadOp(wgpu::LoadOp::eClear)
                                        .setStoreOp(wgpu::StoreOp::eStore);
            const auto draw_range = [&](std::size_t first, std::size_t last) {
                const auto pass = encoder.beginRenderPass(
                    wgpu::RenderPassDescriptor{}.setColorAttachments(std::span{&attachment, 1}));
                auto result = phase.render_range(pass, world, *view, first, last);
                pass.end();
                return result;
            };
            if (auto result = draw_range(0, 1); !result)
                co_return std::unexpected(fg::NodeRunError{fg::NodeRunError::Custom{{}, to_string(result.error())}});
            trace.first_pass_end = trace.entities.size();
            encoder.copyTextureToTexture(wgpu::TexelCopyTextureInfo{}.setTexture(scene),
                                         wgpu::TexelCopyTextureInfo{}.setTexture(snapshot), {2, 1, 1});
            attachment.setLoadOp(wgpu::LoadOp::eLoad);
            if (auto result = draw_range(1, 2); !result)
                co_return std::unexpected(fg::NodeRunError{fg::NodeRunError::Custom{{}, to_string(result.error())}});
            encoder.copyTextureToBuffer(wgpu::TexelCopyTextureInfo{}.setTexture(scene),
                                        wgpu::TexelCopyBufferInfo{}.setBuffer(readback).setLayout(
                                            wgpu::TexelCopyBufferLayout{}.setBytesPerRow(256).setRowsPerImage(1)),
                                        {2, 1, 1});
            co_return std::expected<void, fg::RunError>{};
        }
    };

    auto main = make_render_test_app(true, false);
    if (!main) GTEST_SKIP() << "Failed to request WebGPU adapter";
    auto& target = main->sub_app_mut(Render);
    target.add_plugins(RenderPhasePlugin<SceneColor>{});
    auto& world           = target.world_mut();
    const auto& device    = world.resource<wgpu::Device>();
    constexpr auto format = wgpu::TextureFormat::eRGBA8Unorm;
    const auto texture    = [&](wgpu::TextureUsage usage) {
        return device.createTexture(wgpu::TextureDescriptor{}.setSize({2, 1, 1}).setFormat(format).setUsage(usage));
    };
    const auto scene    = texture(wgpu::TextureUsage::eRenderAttachment | wgpu::TextureUsage::eCopySrc);
    const auto snapshot = texture(wgpu::TextureUsage::eCopyDst | wgpu::TextureUsage::eTextureBinding);
    const auto readback = device.createBuffer(
        wgpu::BufferDescriptor{}.setSize(8).setUsage(wgpu::BufferUsage::eMapRead | wgpu::BufferUsage::eCopyDst));
    constexpr auto shader_source = R"slang(
[[vk::binding(0, 0)]] Texture2D<float4> snapshot;

[shader("vertex")]
float4 fullscreen(uint index : SV_VulkanVertexID) : SV_Position {
    float2 xy = float2((index << 1u) & 2u, index & 2u);
    return float4(xy * 2.0 - 1.0, 0.0, 1.0);
}

[shader("fragment")]
float4 red() : SV_Target0 { return float4(1, 0, 0, 1); }

[shader("fragment")]
float4 from_snapshot() : SV_Target0 {
    return float4(0, snapshot.Load(int3(0, 0, 0)).r, 0, 1);
}
)slang";
    const auto shader            = main->resource_mut<assets::Assets<shader::Shader>>().add(
        shader::Shader::from_slang(shader_source, "phase_snapshot.slang"));
    const auto& server = world.resource<PipelineServer>();
    const auto queue   = [&](const char* entry) {
        return server.queue_render_pipeline({
            .label         = entry,
            .layout_policy = PipelineLayoutPolicy::Reflected,
            .vertex        = {.shader = shader, .entry_point = "fullscreen"},
            .primitive     = wgpu::PrimitiveState{}.setTopology(wgpu::PrimitiveTopology::eTriangleList),
            .multisample   = wgpu::MultisampleState{}.setCount(1).setMask(~0u),
            .fragment      = FragmentState{.shader      = shader,
                                           .entry_point = entry,
                                           .targets     = {wgpu::ColorTargetState{}.setFormat(format).setWriteMask(
                                               wgpu::ColorWriteMask::eAll)}},
        });
    };
    const auto red    = queue("red");
    const auto sample = queue("from_snapshot");

    const auto view   = world.spawn(RetainedRenderEntity{}, RenderPhase<SceneColor>{}).id();
    const auto first  = world.spawn(RetainedRenderEntity{}).id();
    const auto second = world.spawn(RetainedRenderEntity{}).id();
    const auto draw   = world.resource<DrawFunctions>().add<Draw>(trace);
    auto child        = world.resource_mut<fg::FrameGraph>().add_sub_graph(TestGraph::View);
    ASSERT_TRUE(child);
    ASSERT_TRUE(child->get().add_node<Record>(TestNode::Counter, scene, snapshot, readback, trace));
    target.add_systems(Render, into([=](Query<Mut<RenderPhase<SceneColor>>> phases) {
                                   auto phase   = phases.get(view).value();
                                   phase->items = {{draw, first}, {draw, second}};
                               }).in_set(RenderSystems::Queue));
    target.add_systems(Render,
                       into([=](Commands commands, Res<PipelineServer> server, Res<wgpu::Device> device) {
                           const auto base    = server->get_render_pipeline(red);
                           const auto overlay = server->get_render_pipeline(sample);
                           ASSERT_TRUE(base);
                           ASSERT_TRUE(overlay);
                           auto args = ShaderArguments::create(overlay->get(), 0);
                           ASSERT_TRUE(args);
                           const auto binding = args->binding("snapshot");
                           ASSERT_TRUE(binding);
                           ASSERT_TRUE(args->texture(*binding, snapshot));
                           auto group = args->build_group(*device);
                           ASSERT_TRUE(group);
                           commands.entity(first).insert(PreparedDraw{base->get().pipeline(), {}});
                           commands.entity(second).insert(PreparedDraw{overlay->get().pipeline(), std::move(*group)});
                       }).in_set(RenderSystems::Prepare));
    target.add_systems(Render, into([=](const World& world) {
                                   fg::RunnerContext runner{world.resource<fg::FrameGraph>(), world};
                                   auto result = runner.subgraph(TestGraph::View, view).run_node(TestNode::Counter);
                                   ASSERT_TRUE(result) << fg::to_string(result.error());
                                   const auto commands = runner.finish_commands();
                                   ASSERT_FALSE(commands.empty());
                                   world.resource<wgpu::Queue>().submit(commands);
                               }).in_set(RenderSystems::Encode));
    main->update();
    target.extract(*main);
    ASSERT_TRUE(target.run_schedule(Render));

    EXPECT_EQ(trace.first_pass_end, 1u);
    EXPECT_EQ(trace.entities, (std::vector{first, second}));
    std::array<std::uint8_t, 8> pixels{};
    std::optional<wgpu::MapAsyncStatus> mapped;
    readback.mapAsync(wgpu::MapMode::eRead, 0, pixels.size(),
                      wgpu::BufferMapCallbackInfo{}
                          .setMode(wgpu::CallbackMode::eAllowProcessEvents)
                          .setCallback([&](wgpu::MapAsyncStatus status, wgpu::StringView) { mapped = status; }));
    device.poll(wgpu::Bool{true});
    ASSERT_EQ(mapped, wgpu::MapAsyncStatus::eSuccess);
    std::memcpy(pixels.data(), readback.getConstMappedRange(0, pixels.size()), pixels.size());
    readback.unmap();
    EXPECT_EQ(pixels, (std::array<std::uint8_t, 8>{255, 0, 0, 255, 0, 255, 0, 255}));
}

TEST(render_plugin_graph, consumer_copies_and_samples_textures_from_graph_slots) {
    using Result = std::expected<void, fg::RunError>;
    enum class Pass { Produce, Copy, Sample };
    struct Produce final : fg::Node {

        STDEXEC::task<Result> run(fg::GraphContext& ctx,
                                  fg::RenderContext& render,
                                  const ecs::World& world,
                                  std::optional<ecs::Entity>) const override {
            const auto source = world.resource<render_resource::TextureCache>().get(
                wgpu::TextureDescriptor{}
                    .setSize({1, 1, 1})
                    .setFormat(wgpu::TextureFormat::eRGBA8Unorm)
                    .setUsage(wgpu::TextureUsage::eCopySrc | wgpu::TextureUsage::eRenderAttachment));
            const auto attachment = wgpu::RenderPassColorAttachment{}
                                        .setView(source.default_view)
                                        .setDepthSlice(~0u)
                                        .setLoadOp(wgpu::LoadOp::eClear)
                                        .setStoreOp(wgpu::StoreOp::eStore)
                                        .setClearValue({1, 0, 1, 1});
            render.command_encoder()
                .beginRenderPass(wgpu::RenderPassDescriptor{}.setColorAttachments(std::span{&attachment, 1}))
                .end();
            co_return ctx.set_slot("color", {source.texture});
        }
    };

    struct Copy final : fg::Node {

        STDEXEC::task<Result> run(fg::GraphContext& ctx,
                                  fg::RenderContext& render,
                                  const ecs::World& world,
                                  std::optional<ecs::Entity>) const override {
            auto slot = co_await ctx.get_slot(Pass::Produce, "color");
            if (!slot) co_return std::unexpected(std::move(slot.error()));
            const auto& source = std::get<wgpu::Texture>(slot->data);
            const wgpu::Extent3D extent{source.getWidth(), source.getHeight(), 1};
            const auto destination = world.resource<render_resource::TextureCache>().get(
                wgpu::TextureDescriptor{}
                    .setSize(extent)
                    .setFormat(source.getFormat())
                    .setUsage(wgpu::TextureUsage::eCopyDst | wgpu::TextureUsage::eTextureBinding));
            render.command_encoder().copyTextureToTexture(wgpu::TexelCopyTextureInfo{}.setTexture(source),
                                                          wgpu::TexelCopyTextureInfo{}.setTexture(destination.texture),
                                                          extent);
            co_return ctx.set_slot(0u, {destination.default_view});
        }
    };

    struct Sample final : fg::Node {
        CachedComputePipelineId id;
        wgpu::Sampler sampler;
        wgpu::Buffer output;
        wgpu::Buffer readback;

        Sample(CachedComputePipelineId id, wgpu::Sampler sampler, wgpu::Buffer output, wgpu::Buffer readback)
            : id(id), sampler(std::move(sampler)), output(std::move(output)), readback(std::move(readback)) {}

        STDEXEC::task<Result> run(fg::GraphContext& ctx,
                                  fg::RenderContext& render,
                                  const ecs::World& world,
                                  std::optional<ecs::Entity>) const override {
            const auto failure = [](std::string message) {
                return std::unexpected(fg::RunError{fg::NodeRunError::Custom{{}, std::move(message)}});
            };
            auto slot = co_await ctx.get_slot(Pass::Copy, 0u);
            if (!slot) co_return std::unexpected(std::move(slot.error()));
            const auto pipeline = world.resource<PipelineServer>().get_compute_pipeline(id);
            if (!pipeline) co_return failure("sample pipeline not ready");
            auto args = ShaderArguments::create(pipeline->get(), 0);
            if (!args) co_return failure("could not create reflected shader arguments");

            const auto color  = args->binding("source_color");
            const auto filter = args->binding("source_sampler");
            const auto result = args->binding("result");
            if (!color || !filter || !result) co_return failure("sample shader binding missing");
            if (!args->texture(*color, std::get<wgpu::TextureView>(slot->data)))
                co_return failure("could not bind the texture from graph slot");
            if (!args->sampler(*filter, sampler)) co_return failure("could not bind the sampler");
            if (!args->storage_buffer(*result, BufferBinding{output, 0, 4}))
                co_return failure("could not bind the storage buffer");

            auto group = args->build_group(world.resource<wgpu::Device>());
            if (!group) co_return failure("could not build the sample bind group");
            const auto& encoder = render.command_encoder();
            const auto pass     = encoder.beginComputePass();
            pass.setPipeline(pipeline->get().pipeline());
            pass.setBindGroup(0, *group, std::span<const std::uint32_t>{});
            pass.dispatchWorkgroups(1, 1, 1);
            pass.end();
            encoder.copyBufferToBuffer(output, 0, readback, 0, 4);
            co_return Result{};
        }
    };

    auto main = make_render_test_app(true, false);
    if (!main) GTEST_SKIP() << "Failed to request WebGPU adapter";
    auto& target       = main->sub_app_mut(Render);
    const auto& device = target.world().resource<wgpu::Device>();
    const auto output  = device.createBuffer(
        wgpu::BufferDescriptor{}.setSize(4).setUsage(wgpu::BufferUsage::eStorage | wgpu::BufferUsage::eCopySrc));
    const auto readback = device.createBuffer(
        wgpu::BufferDescriptor{}.setSize(4).setUsage(wgpu::BufferUsage::eCopyDst | wgpu::BufferUsage::eMapRead));
    const auto sampler = device.createSampler(wgpu::SamplerDescriptor{});
    const auto shader =
        main->resource_mut<assets::Assets<shader::Shader>>().add(shader::Shader::from_slang(R"slang(
[[vk::binding(0, 0)]] Texture2D<float4> source_color;
[[vk::binding(1, 0)]] SamplerState source_sampler;
[[vk::binding(2, 0)]] RWStructuredBuffer<uint> result;

[shader("compute")]
[numthreads(1, 1, 1)]
void sample_color() {
    float4 value = source_color.SampleLevel(source_sampler, float2(0.5, 0.5), 0);
    uint4 rgba = uint4(round(value * 255));
    result[0] = rgba.x | (rgba.y << 8) | (rgba.z << 16) | (rgba.w << 24);
}
)slang",
                                                                                            "graph_slot_sample.slang"));
    const auto pipeline = target.world().resource<PipelineServer>().queue_compute_pipeline({
        .label         = "sample graph texture",
        .layout_policy = PipelineLayoutPolicy::Reflected,
        .shader        = shader,
        .entry_point   = "sample_color",
    });
    auto& root          = target.world_mut().resource_mut<fg::FrameGraph>();
    ASSERT_TRUE(root.add_node<Sample>(Pass::Sample, pipeline, sampler, output, readback));
    ASSERT_TRUE(root.add_node<Copy>(Pass::Copy));
    ASSERT_TRUE(root.add_node<Produce>(Pass::Produce));
    // Slot requests are the only dependencies; the test uses the built-in Encode and submit.
    main->update();
    target.extract(*main);
    ASSERT_TRUE(target.run_schedule(Render));

    std::optional<wgpu::MapAsyncStatus> status;
    readback.mapAsync(wgpu::MapMode::eRead, 0, 4,
                      wgpu::BufferMapCallbackInfo{}
                          .setMode(wgpu::CallbackMode::eAllowProcessEvents)
                          .setCallback([&](wgpu::MapAsyncStatus value, wgpu::StringView) { status = value; }));
    device.poll(true);
    ASSERT_EQ(status, wgpu::MapAsyncStatus::eSuccess);
    std::uint32_t pixel = 0;
    const auto* bytes   = readback.getConstMappedRange(0, sizeof(pixel));
    ASSERT_NE(bytes, nullptr);
    std::memcpy(&pixel, bytes, sizeof(pixel));
    readback.unmap();
    EXPECT_EQ(pixel, 0xffff00ffu);
}

TEST(render_plugin_graph, headless_compute_passes_storage_outputs_through_graph_slots) {
    using Result = std::expected<void, fg::RunError>;
    enum class Pass { WriteBuffer, WriteTexture, CopyResult };
    constexpr auto byte_count = sizeof(std::uint32_t);
    static constexpr auto fail = [](std::string message) {
        return std::unexpected(fg::NodeRunError{fg::NodeRunError::Custom{{}, std::move(message)}});
    };

    struct WriteBuffer final : fg::Node {
        explicit WriteBuffer(CachedComputePipelineId id) : id(id) {}
        CachedComputePipelineId id;

        STDEXEC::task<Result> run(fg::GraphContext& ctx,
                                  fg::RenderContext& render,
                                  const ecs::World& world,
                                  std::optional<ecs::Entity>) const override {
            const auto pipeline = world.resource<PipelineServer>().get_compute_pipeline(id);
            if (!pipeline) co_return fail("buffer writer pipeline not ready");
            const auto& device = world.resource<wgpu::Device>();
            auto buffer = device.createBuffer(
                wgpu::BufferDescriptor{}.setSize(byte_count).setUsage(wgpu::BufferUsage::eStorage));
            auto args = ShaderArguments::create(pipeline->get(), 0);
            if (!args) co_return fail("could not create buffer writer arguments");
            const auto out = args->binding("out_buf");
            if (!out || !args->storage_buffer(*out, BufferBinding{buffer}))
                co_return fail("could not bind the storage buffer for writing");
            const auto group = args->build_group(device);
            if (!group) co_return fail("could not build the buffer writer bind group");

            const auto pass = render.command_encoder().beginComputePass();
            pass.setPipeline(pipeline->get().pipeline());
            pass.setBindGroup(0, *group, std::span<const std::uint32_t>{});
            pass.dispatchWorkgroups(1, 1, 1);
            pass.end();
            co_return ctx.set_slot("values", {std::move(buffer)});
        }
    };

    struct WriteTexture final : fg::Node {
        explicit WriteTexture(CachedComputePipelineId id) : id(id) {}
        CachedComputePipelineId id;

        STDEXEC::task<Result> run(fg::GraphContext& ctx,
                                  fg::RenderContext& render,
                                  const ecs::World& world,
                                  std::optional<ecs::Entity>) const override {
            const auto input = co_await ctx.get_slot(Pass::WriteBuffer, "values");
            if (!input) co_return std::unexpected(input.error());
            const auto pipeline = world.resource<PipelineServer>().get_compute_pipeline(id);
            if (!pipeline) co_return fail("texture writer pipeline not ready");
            const auto output = world.resource<render_resource::TextureCache>().get(
                wgpu::TextureDescriptor{}
                    .setSize({1, 1, 1})
                    .setFormat(wgpu::TextureFormat::eR32Uint)
                    .setUsage(wgpu::TextureUsage::eStorageBinding | wgpu::TextureUsage::eCopySrc));
            auto args = ShaderArguments::create(pipeline->get(), 0);
            if (!args) co_return fail("could not create texture writer arguments");
            const auto src = args->binding("values");
            const auto dst = args->binding("image");
            if (!src || !args->storage_buffer(*src, BufferBinding{std::get<wgpu::Buffer>(input->data)}))
                co_return fail("could not bind the storage buffer from the producer");
            if (!dst || !args->texture(*dst, output.default_view))
                co_return fail("could not bind the storage texture");
            const auto group = args->build_group(world.resource<wgpu::Device>());
            if (!group) co_return fail("could not build the texture writer bind group");

            const auto pass = render.command_encoder().beginComputePass();
            pass.setPipeline(pipeline->get().pipeline());
            pass.setBindGroup(0, *group, std::span<const std::uint32_t>{});
            pass.dispatchWorkgroups(1, 1, 1);
            pass.end();
            co_return ctx.set_slot(0u, {output.texture});
        }
    };

    struct CopyResult final : fg::Node {
        explicit CopyResult(wgpu::Buffer readback) : readback(std::move(readback)) {}
        wgpu::Buffer readback;

        STDEXEC::task<Result> run(fg::GraphContext& ctx,
                                  fg::RenderContext& render,
                                  const ecs::World&,
                                  std::optional<ecs::Entity>) const override {
            auto slot = co_await ctx.get_slot(Pass::WriteTexture, 0u);
            if (!slot) co_return std::unexpected(std::move(slot.error()));
            render.command_encoder().copyTextureToBuffer(
                wgpu::TexelCopyTextureInfo{}.setTexture(std::get<wgpu::Texture>(slot->data)),
                wgpu::TexelCopyBufferInfo{}.setBuffer(readback), {1, 1, 1});
            co_return Result{};
        }
    };

    auto main = make_render_test_app(true, false);
    if (!main) GTEST_SKIP() << "Failed to request WebGPU adapter";
    auto& target = main->sub_app_mut(Render);
    auto& shaders = main->resource_mut<assets::Assets<shader::Shader>>();
    const auto buffer_shader = shaders.add(simple_compute_shader());
    const auto texture_shader = shaders.add(shader::Shader::from_slang(R"slang(
[[vk::binding(0, 0)]] StructuredBuffer<uint> values;
[[vk::binding(1, 0)]] [format("r32ui")] WTexture2D<uint> image;

[shader("compute")] [numthreads(1, 1, 1)]
void write_pixel() { image.Store(uint2(0, 0), values[0] * 3u + 4u); }
)slang", "graph_storage_texture.slang"));
    const auto& server = target.world().resource<PipelineServer>();
    const auto write_buffer = server.queue_compute_pipeline({
        .layout_policy = PipelineLayoutPolicy::Reflected,
        .shader = buffer_shader,
        .entry_point = "main",
    });
    const auto write_texture = server.queue_compute_pipeline({
        .layout_policy = PipelineLayoutPolicy::Reflected,
        .shader = texture_shader,
        .entry_point = "write_pixel",
    });
    const auto& device = target.world().resource<wgpu::Device>();
    const auto readback = device.createBuffer(wgpu::BufferDescriptor{}
                                                  .setSize(byte_count)
                                                  .setUsage(wgpu::BufferUsage::eCopyDst | wgpu::BufferUsage::eMapRead));
    auto& root = target.world_mut().resource_mut<fg::FrameGraph>();
    // Install in reverse dependency order. Encode must order both producers by their slot requests.
    ASSERT_TRUE(root.add_node<CopyResult>(Pass::CopyResult, readback));
    ASSERT_TRUE(root.add_node<WriteTexture>(Pass::WriteTexture, write_texture));
    ASSERT_TRUE(root.add_node<WriteBuffer>(Pass::WriteBuffer, write_buffer));
    main->update();
    target.extract(*main);
    ASSERT_TRUE(target.run_schedule(Render));

    std::optional<wgpu::MapAsyncStatus> status;
    readback.mapAsync(wgpu::MapMode::eRead, 0, byte_count,
                      wgpu::BufferMapCallbackInfo{}
                          .setMode(wgpu::CallbackMode::eAllowProcessEvents)
                          .setCallback([&](wgpu::MapAsyncStatus value, wgpu::StringView) { status = value; }));
    device.poll(true);
    ASSERT_EQ(status, wgpu::MapAsyncStatus::eSuccess);
    const auto* bytes = readback.getConstMappedRange(0, byte_count);
    ASSERT_NE(bytes, nullptr);
    std::uint32_t pixel = 0;
    std::memcpy(&pixel, bytes, byte_count);
    readback.unmap();
    EXPECT_EQ(pixel, 103u);
}

TEST(render_plugin_graph, cleanup_retires_transient_nodes_and_preserves_retained_edges_in_subgraphs) {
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
    render_app.add_systems(Render, ecs::into([](const ecs::World& world) {
                               fg::RunnerContext runner{world.resource<fg::FrameGraph>(), world};
                               auto done = runner.subgraph(TestGraph::View, {}).run_node(TestNode::Tail);
                               ASSERT_TRUE(done) << fg::to_string(done.error());
                           }).in_set(RenderSystems::Encode));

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

TEST(render_plugin_graph, retained_layout_preserves_extracted_peers_and_resource_rows) {
    using namespace ecs;
    using extract::SyncToWorld;
    auto app_opt = make_render_test_app(false);
    if (!app_opt) GTEST_SKIP() << "Failed to request WebGPU adapter";
    auto& main   = *app_opt;
    auto& target = main.sub_app_mut(Render);
    auto& world  = target.world_mut();
    target.add_plugins(extract::ExtractComponentPlugin<ExtractedProbe>{});

    const auto routed       = main.world_mut().spawn(SyncToWorld{world.id()}, ExtractedProbe{17}).id();
    const auto bare         = main.world_mut().spawn(SyncToWorld{world.id()}).id();
    const auto never_routed = main.world_mut().spawn(ExtractedProbe{42}).id();
    const auto retained     = world.spawn(RetainedRenderEntity{}, PersistentValue{1}, RemovedValue{}).id();
    const auto unmarked     = world.spawn(PersistentValue{1}).id();
    world.insert_resource(LifetimeResource{1});
    const auto resource_row = *world.resource_entity<LifetimeResource>();
    auto peer_query         = world.query<Item<Entity, extract::SourceEntity>>();
    auto peer_for           = [&](Entity source) -> std::optional<Entity> {
        for (auto [peer, link] : peer_query.iter(world))
            if (link.id() == source) return peer;
        return std::nullopt;
    };

    target.add_systems(Render, into([=](Commands commands,
                                        Query<Item<Entity, extract::SourceEntity, Has<RetainedRenderEntity>>> peers) {
                                   for (auto [id, link, is_retained] : peers.iter()) {
                                       EXPECT_TRUE(is_retained);
                                       commands.entity(id).insert_if_new(GatheredValue{});
                                   }
                                   commands.entity(retained).insert_if_new(GatheredValue{});
                               }).in_set(RenderSystems::Gather));

    Entity cleanup_spawn{};
    unsigned frames = 0;
    target.add_systems(Render, into([&](World& w) {
                                   ++frames;
                                   auto row = w.entity_mut(retained);
                                   EXPECT_TRUE(row.contains<GatheredValue>());
                                   // Replacing the marker must not reset the layout. Replacing a retained
                                   // value persists, while a removed type is never reconstructed.
                                   row.remove<PersistentValue, RemovedValue>();
                                   row.insert(RetainedRenderEntity{}, PersistentValue{static_cast<int>(frames + 1)},
                                              ScratchValue{});
                               }).in_set(RenderSystems::Queue));
    target.add_systems(Render, into([&](Commands commands) {
                                   cleanup_spawn = commands.spawn(ScratchValue{}).id();
                                   commands.entity(retained).insert(SparseScratch{});
                                   if (frames == 1) {
                                       commands.remove_resource<LifetimeResource>();
                                       commands.entity(resource_row).insert(ScratchValue{});
                                   } else {
                                       commands.insert_resource(LifetimeResource{2});
                                   }
                               }).in_set(RenderSystems::Cleanup));

    target.extract(main);
    const auto peer      = peer_for(routed);
    const auto bare_peer = peer_for(bare);
    ASSERT_TRUE(peer);
    ASSERT_TRUE(bare_peer);
    ASSERT_FALSE(peer_for(never_routed));

    target.update();
    EXPECT_FALSE(world.get_entity(unmarked));
    EXPECT_FALSE(world.get_entity(cleanup_spawn));
    ASSERT_TRUE(world.get_entity(retained));
    EXPECT_EQ(world.entity(retained).get<PersistentValue>()->get().value, 2);
    EXPECT_TRUE(world.entity(retained).contains<GatheredValue>());
    EXPECT_FALSE(world.entity(retained).contains<RemovedValue>());
    EXPECT_FALSE(world.entity(retained).contains<ScratchValue>());
    EXPECT_FALSE(world.entity(retained).contains<SparseScratch>());
    EXPECT_TRUE(world.entity(*peer).contains<RetainedRenderEntity>());
    EXPECT_EQ(world.entity(*peer).get<ExtractedProbe>()->get().value, 17);
    EXPECT_TRUE(world.entity(*bare_peer).contains<RetainedRenderEntity>());
    EXPECT_FALSE(world.entity(*bare_peer).contains<ExtractedProbe>());
    EXPECT_FALSE(world.get_resource<LifetimeResource>());
    EXPECT_TRUE(world.entity(resource_row).contains<IsResource>());
    EXPECT_TRUE(world.entity(resource_row).contains<ScratchValue>());

    main.world_mut().entity_mut(routed).remove<SyncToWorld>();
    target.extract(main);
    target.update();
    EXPECT_FALSE(world.get_entity(*peer));
    EXPECT_EQ(peer_for(bare), bare_peer);
    EXPECT_TRUE(world.entity(*bare_peer).contains<GatheredValue>());
    EXPECT_EQ(world.entity(retained).get<PersistentValue>()->get().value, 3);
    EXPECT_FALSE(world.entity(retained).contains<SparseScratch>());
    EXPECT_FALSE(world.get_entity(cleanup_spawn));
    EXPECT_EQ(world.resource_entity<LifetimeResource>(), resource_row);
    EXPECT_EQ(world.resource<LifetimeResource>().value, 2);
    EXPECT_TRUE(world.entity(resource_row).contains<ScratchValue>());
}

TEST(render_plugin_graph, frame_cleanup_detaches_children_and_drains_hook_demotions) {
    using namespace ecs;
    auto app_opt = make_render_test_app(false);
    if (!app_opt) GTEST_SKIP() << "Failed to request WebGPU adapter";
    auto& main   = *app_opt;
    auto& target = main.sub_app_mut(Render);
    auto& world  = target.world_mut();

    const auto parent          = world.spawn().id();
    const auto retained_child  = world.spawn(Parent{parent}, RetainedRenderEntity{}, PersistentValue{3}).id();
    const auto temporary_child = world.spawn(Parent{parent}).id();
    world.insert_resource(LifetimeResource{4});
    const auto resource_child = *world.resource_entity<LifetimeResource>();
    world.entity_mut(resource_child).insert(Parent{parent});

    auto demotable = world.spawn(RetainedRenderEntity{});
    const auto demoted_by_despawn = demotable.id();
    // Pre-create the unmarked archetype so cleanup visits it before the trigger runs.
    demotable.remove<RetainedRenderEntity>();
    const auto unmarked_archetype = demotable.archetype().id();
    demotable.insert(RetainedRenderEntity{});

    const auto demoted_by_trim = world.spawn(RetainedRenderEntity{}).id();
    const auto trigger         = world.spawn(DemoteOnRemove{demoted_by_despawn}).id();
    ASSERT_LT(unmarked_archetype.get(), world.entity(trigger).archetype().id().get());
    const auto retained = world.spawn(RetainedRenderEntity{}).id();
    target.add_systems(Render, into([=](Commands commands) {
                                   commands.entity(retained).insert(DemoteOnRemove{demoted_by_trim});
                               }).in_set(RenderSystems::Cleanup));

    target.extract(main);
    target.update();
    EXPECT_FALSE(world.get_entity(parent));
    EXPECT_FALSE(world.get_entity(temporary_child));
    EXPECT_FALSE(world.get_entity(trigger));
    EXPECT_FALSE(world.get_entity(demoted_by_despawn));
    EXPECT_FALSE(world.get_entity(demoted_by_trim));
    ASSERT_TRUE(world.get_entity(retained_child));
    EXPECT_FALSE(world.entity(retained_child).contains<Parent>());
    EXPECT_EQ(world.entity(retained_child).get<PersistentValue>()->get().value, 3);
    ASSERT_TRUE(world.get_entity(resource_child));
    EXPECT_FALSE(world.entity(resource_child).contains<Parent>());
    EXPECT_EQ(world.resource<LifetimeResource>().value, 4);
    ASSERT_TRUE(world.get_entity(retained));
    EXPECT_FALSE(world.entity(retained).contains<DemoteOnRemove>());
}

TEST(render_plugin_graph, late_mark_and_reused_index_do_not_inherit_retained_layout) {
    using namespace ecs;
    auto app_opt = make_render_test_app(false);
    if (!app_opt) GTEST_SKIP() << "Failed to request WebGPU adapter";
    auto& main          = *app_opt;
    auto& target        = main.sub_app_mut(Render);
    auto& world         = target.world_mut();
    const auto replaced = world.spawn(RetainedRenderEntity{}, PersistentValue{1}).id();
    const auto late     = world.spawn(PersistentValue{1}).id();

    Entity replacement{};
    unsigned frames = 0;
    target.add_systems(Render, into([&](World& w) {
                                   if (frames++ != 0) return;
                                   w.entity_mut(replaced).despawn();
                                   replacement = w.spawn(RetainedRenderEntity{}, PersistentValue{2}).id();
                                   w.entity_mut(late).insert(RetainedRenderEntity{});
                               }).in_set(RenderSystems::Queue));
    target.add_systems(Render, into([&](Commands commands) {
                                   if (frames == 1) commands.entity(late).insert(PersistentValue{3});
                               }).in_set(RenderSystems::Gather));

    target.extract(main);
    target.update();
    EXPECT_EQ(replacement.index, replaced.index);
    EXPECT_NE(replacement, replaced);
    EXPECT_FALSE(world.get_entity(replaced));
    ASSERT_TRUE(world.get_entity(replacement));
    EXPECT_TRUE(world.entity(replacement).contains<RetainedRenderEntity>());
    EXPECT_FALSE(world.entity(replacement).contains<PersistentValue>());
    EXPECT_TRUE(world.entity(late).contains<RetainedRenderEntity>());
    EXPECT_FALSE(world.entity(late).contains<PersistentValue>());

    target.extract(main);
    target.update();
    EXPECT_EQ(world.entity(late).get<PersistentValue>()->get().value, 3);
    EXPECT_TRUE(world.entity(replacement).contains<RetainedRenderEntity>());
}
