#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <concepts>
#include <cstdint>
#include <epix/app.hpp>
#include <epix/ecs.hpp>
#include <epix/render/frame_graph.hpp>
#include <epix/render/schedule.hpp>
#include <future>
#include <latch>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace fg = epix::render::graph;

namespace {

enum class SceneGraph { MainView, Preview, PostProcess, Shadows };
enum class PassNode { CameraDriver, Shadows, Lead, Color, Tonemap, Alpha, Depth, Tail, Probe, QueryConsumer };

struct AliveTracker {
    int* counter     = nullptr;
    int* constructed = nullptr;
    explicit AliveTracker(int* ptr = nullptr, int* constructed_ptr = nullptr) noexcept
        : counter(ptr), constructed(constructed_ptr) {
        if (counter) ++(*counter);
        if (constructed) ++(*constructed);
    }
    AliveTracker(const AliveTracker& other) noexcept : counter(other.counter), constructed(other.constructed) {
        if (counter) ++(*counter);
    }
    AliveTracker(AliveTracker&& other) noexcept
        : counter(std::exchange(other.counter, nullptr)), constructed(std::exchange(other.constructed, nullptr)) {}
    AliveTracker& operator=(const AliveTracker& other) noexcept {
        if (this == &other) return *this;
        if (counter) --(*counter);
        counter     = other.counter;
        constructed = other.constructed;
        if (counter) ++(*counter);
        return *this;
    }
    AliveTracker& operator=(AliveTracker&& other) noexcept {
        if (this == &other) return *this;
        if (counter) --(*counter);
        counter     = std::exchange(other.counter, nullptr);
        constructed = std::exchange(other.constructed, nullptr);
        return *this;
    }
    ~AliveTracker() {
        if (counter) --(*counter);
    }
};

struct TrackedNode final : fg::Node {
    const std::uint32_t value;
    std::unique_ptr<int> token;
    AliveTracker alive;

    explicit TrackedNode(std::uint32_t v = 1, int* alive_count = nullptr, int* constructed_count = nullptr)
        : value(v), token(std::make_unique<int>(v)), alive(alive_count, constructed_count) {}

    STDEXEC::task<std::expected<void, fg::RunError>> run(fg::GraphContext&,
                                                         fg::RenderContext&,
                                                         const epix::ecs::World&,
                                                         std::optional<epix::ecs::Entity>) const override {
        co_return std::expected<void, fg::RunError>{};
    }
};

struct ImmovableNode final : fg::Node {
    const std::uint32_t samples;
    AliveTracker alive;

    explicit ImmovableNode(std::uint32_t sample_count, int* alive_count) : samples(sample_count), alive(alive_count) {}
    ImmovableNode(const ImmovableNode&)            = delete;
    ImmovableNode& operator=(const ImmovableNode&) = delete;
    ImmovableNode(ImmovableNode&&)                 = delete;
    ImmovableNode& operator=(ImmovableNode&&)      = delete;

    STDEXEC::task<std::expected<void, fg::RunError>> run(fg::GraphContext&,
                                                         fg::RenderContext&,
                                                         const epix::ecs::World&,
                                                         std::optional<epix::ecs::Entity>) const override {
        co_return std::expected<void, fg::RunError>{};
    }
};

struct MissingRunNode final : fg::Node {};

struct NonConstRunAttempt final : fg::Node {
    using fg::Node::run;
    STDEXEC::task<std::expected<void, fg::RunError>> run(fg::GraphContext&,
                                                         fg::RenderContext&,
                                                         const epix::ecs::World&,
                                                         std::optional<epix::ecs::Entity>) {
        co_return std::expected<void, fg::RunError>{};
    }
};

struct NonConstWorldRunAttempt final : fg::Node {
    using fg::Node::run;
    STDEXEC::task<std::expected<void, fg::RunError>> run(fg::GraphContext&,
                                                         fg::RenderContext&,
                                                         epix::ecs::World&,
                                                         std::optional<epix::ecs::Entity>) const {
        co_return std::expected<void, fg::RunError>{};
    }
};

template <typename T, typename... Args>
concept CanAddInPlace = requires(fg::FrameGraph& g, fg::NodeLabel label, Args&&... args) {
    g.add_node<T>(label, std::forward<Args>(args)...);
};

namespace alias_probe_fallback {
struct FrameGraph {};
}  // namespace alias_probe_fallback

namespace alias_probe {
using namespace alias_probe_fallback;
using namespace epix::render;
// Fails with ambiguity if epix::render::FrameGraph exists.
using Selected = FrameGraph;
static_assert(std::same_as<Selected, alias_probe_fallback::FrameGraph>);
}  // namespace alias_probe

static_assert(!std::same_as<fg::GraphLabel, fg::NodeLabel>);
static_assert(!std::convertible_to<fg::GraphLabel, fg::NodeLabel>);
static_assert(!std::convertible_to<fg::NodeLabel, fg::GraphLabel>);
static_assert(!std::constructible_from<fg::NodeLabel, fg::GraphLabel>);
static_assert(!std::constructible_from<fg::GraphLabel, fg::NodeLabel>);

static_assert(std::is_abstract_v<fg::Node>);
static_assert(!std::copy_constructible<fg::Node>);

static_assert(!std::is_copy_constructible_v<fg::RunnerContext>);
static_assert(!std::is_move_constructible_v<fg::RunnerContext>);
static_assert(!std::is_copy_assignable_v<fg::RunnerContext>);
static_assert(!std::is_move_assignable_v<fg::RunnerContext>);

static_assert(std::constructible_from<fg::RunnerContext, const fg::FrameGraph&,
                                      const epix::ecs::World&>);
static_assert(!std::constructible_from<fg::RunnerContext, fg::FrameGraph&&,
                                       const epix::ecs::World&>);
static_assert(!std::constructible_from<fg::RunnerContext, const fg::FrameGraph&&,
                                       const epix::ecs::World&>);
static_assert(!std::constructible_from<fg::RunnerContext, const fg::FrameGraph&,
                                       epix::ecs::World&&>);
static_assert(!std::constructible_from<fg::RunnerContext, const fg::FrameGraph&,
                                       const epix::ecs::World&&>);

static_assert(!std::default_initializable<fg::RunnerContext::Scope>);
static_assert(std::is_nothrow_copy_constructible_v<fg::RunnerContext::Scope>);
static_assert(std::is_nothrow_move_constructible_v<fg::RunnerContext::Scope>);
static_assert(!std::is_copy_assignable_v<fg::RunnerContext::Scope>);
static_assert(!std::is_move_assignable_v<fg::RunnerContext::Scope>);

static_assert(!std::default_initializable<fg::GraphContext>);
static_assert(std::is_nothrow_copy_constructible_v<fg::GraphContext>);
static_assert(std::is_nothrow_move_constructible_v<fg::GraphContext>);
static_assert(!std::is_copy_assignable_v<fg::GraphContext>);
static_assert(!std::is_move_assignable_v<fg::GraphContext>);

static_assert(!std::default_initializable<fg::RenderContext>);
static_assert(!std::constructible_from<fg::RenderContext, const epix::ecs::World&>);
static_assert(!std::copy_constructible<fg::RenderContext>);

static_assert(std::movable<fg::FrameGraph>);
static_assert(std::is_nothrow_default_constructible_v<fg::FrameGraph>);
static_assert(std::is_nothrow_move_constructible_v<fg::FrameGraph>);
static_assert(std::is_nothrow_move_assignable_v<fg::FrameGraph>);

static_assert(!std::movable<TrackedNode>);
static_assert(!std::is_move_assignable_v<TrackedNode>);
static_assert(CanAddInPlace<TrackedNode, std::uint32_t, int*>);
static_assert(CanAddInPlace<TrackedNode, std::uint32_t, int*, int*>);

static_assert(!std::is_move_constructible_v<ImmovableNode>);
static_assert(!std::is_move_assignable_v<ImmovableNode>);
static_assert(CanAddInPlace<ImmovableNode, std::uint32_t, int*>);

static_assert(std::derived_from<MissingRunNode, fg::Node>);
static_assert(std::is_abstract_v<MissingRunNode>);
static_assert(!CanAddInPlace<MissingRunNode>);

static_assert(std::derived_from<NonConstRunAttempt, fg::Node>);
static_assert(std::is_abstract_v<NonConstRunAttempt>);
static_assert(!CanAddInPlace<NonConstRunAttempt>);

static_assert(std::derived_from<NonConstWorldRunAttempt, fg::Node>);
static_assert(std::is_abstract_v<NonConstWorldRunAttempt>);
static_assert(!CanAddInPlace<NonConstWorldRunAttempt>);

template <typename T>
concept HasMessageMethod = requires(const T& value) { value.message(); };

template <typename T>
concept HasAdlToString = requires(const T& value) {
    { to_string(value) } -> std::same_as<std::string>;
};

static_assert(!std::constructible_from<fg::NodeRunError, std::string>);
static_assert(!std::constructible_from<fg::NodeRunError, const char*>);
static_assert(!HasMessageMethod<fg::TopologyError>);
static_assert(HasAdlToString<fg::TopologyError>);
static_assert(HasAdlToString<fg::NodeRunError>);
static_assert(HasAdlToString<fg::RunError>);

template <typename T>
concept HasPublicPrepare = requires(T& graph, epix::ecs::World& world) { graph.prepare(world); };

template <typename T>
concept HasPublicTransientCleanup = requires(T& graph) { graph.clear_transient_nodes(); };

static_assert(!HasPublicPrepare<fg::FrameGraph>);
static_assert(!HasPublicTransientCleanup<fg::FrameGraph>);

using Status = std::expected<void, fg::RunError>;
using Task   = STDEXEC::task<Status>;
using View   = std::optional<epix::ecs::Entity>;
struct Probe : fg::Node {
    std::function<Task(fg::GraphContext&, View)> body;
    explicit Probe(std::function<Task(fg::GraphContext&, View)> fn) : body(std::move(fn)) {}
    Task run(fg::GraphContext& ctx, fg::RenderContext&, const epix::ecs::World&, View view) const override {
        return body(ctx, view);
    }
};

struct GraphTest : testing::Test {
    epix::ecs::World world;
    fg::FrameGraph root;

    fg::RunnerContext runner() { return {root, world}; }
    static void add(fg::FrameGraph& graph,
                    PassNode label,
                    std::function<Task(fg::GraphContext&, View)> fn) {
        ASSERT_TRUE(graph.add_node<Probe>(label, std::move(fn)));
    }
};
Status evaluate(const fg::FrameGraph& graph, const epix::ecs::World& world, PassNode endpoint) {
    return fg::RunnerContext{graph, world}.run_node(endpoint);
}
}  // namespace
TEST(frame_graph_retained, edge_editing_node_removal_and_replacement) {
    int alive = 0;
    {
        fg::FrameGraph graph;
        const auto null_node = graph.add_node(PassNode::Lead, nullptr);
        ASSERT_FALSE(null_node);
        EXPECT_TRUE(std::holds_alternative<fg::TopologyError::NullNode>(null_node.error().data));
        ASSERT_TRUE(graph.add_node<TrackedNode>(PassNode::Lead, 1u, &alive).has_value());
        ASSERT_TRUE(graph.add_node<TrackedNode>(PassNode::Color, 4u, &alive).has_value());
        ASSERT_TRUE(graph.add_node<TrackedNode>(PassNode::Alpha, 4u, &alive).has_value());
        ASSERT_TRUE(graph.add_node<TrackedNode>(PassNode::Tail, 1u, &alive).has_value());
        EXPECT_EQ(alive, 4);

        auto miss_from = graph.add_edge(PassNode::Depth, PassNode::Color);
        ASSERT_FALSE(miss_from.has_value());
        EXPECT_TRUE(std::holds_alternative<fg::TopologyError::MissingNode>(miss_from.error().data));

        auto miss_to = graph.add_edge(PassNode::Color, PassNode::Depth);
        ASSERT_FALSE(miss_to.has_value());
        EXPECT_TRUE(std::holds_alternative<fg::TopologyError::MissingNode>(miss_to.error().data));

        ASSERT_TRUE(graph.add_edge(PassNode::Lead, PassNode::Color).has_value());
        ASSERT_TRUE(graph.add_edge(PassNode::Color, PassNode::Alpha).has_value());
        ASSERT_TRUE(graph.add_edge(PassNode::Lead, PassNode::Tail).has_value());
        EXPECT_EQ(graph.edge_count(), 3u);

        auto dup_edge = graph.add_edge(PassNode::Lead, PassNode::Color);
        ASSERT_FALSE(dup_edge.has_value());
        EXPECT_TRUE(std::holds_alternative<fg::TopologyError::DuplicateEdge>(dup_edge.error().data));
        EXPECT_EQ(graph.edge_count(), 3u);

        ASSERT_TRUE(graph.remove_edge(PassNode::Lead, PassNode::Color).has_value());
        EXPECT_FALSE(graph.contains_edge(PassNode::Lead, PassNode::Color));
        EXPECT_EQ(graph.edge_count(), 2u);

        auto miss_edge = graph.remove_edge(PassNode::Lead, PassNode::Color);
        ASSERT_FALSE(miss_edge.has_value());
        EXPECT_TRUE(std::holds_alternative<fg::TopologyError::MissingEdge>(miss_edge.error().data));

        ASSERT_TRUE(graph.add_edge(PassNode::Lead, PassNode::Color).has_value());
        EXPECT_EQ(graph.edge_count(), 3u);
        ASSERT_TRUE(graph.add_edge(PassNode::Alpha, PassNode::Tail).has_value());

        // Removing a node destroys its owned instance and strips only incident edges.
        ASSERT_TRUE(graph.remove_node(PassNode::Color).has_value());
        EXPECT_EQ(alive, 3);
        EXPECT_FALSE(graph.contains_node(PassNode::Color));
        EXPECT_FALSE(graph.contains_edge(PassNode::Lead, PassNode::Color));
        EXPECT_FALSE(graph.contains_edge(PassNode::Color, PassNode::Alpha));
        EXPECT_TRUE(graph.contains_edge(PassNode::Lead, PassNode::Tail));
        EXPECT_TRUE(graph.contains_edge(PassNode::Alpha, PassNode::Tail));
        EXPECT_EQ(graph.edge_count(), 2u);

        auto miss_node = graph.remove_node(PassNode::Color);
        ASSERT_FALSE(miss_node.has_value());
        EXPECT_TRUE(std::holds_alternative<fg::TopologyError::MissingNode>(miss_node.error().data));

        // Re-adding a replacement node does not implicitly restore removed edges.
        ASSERT_TRUE(graph.add_node<ImmovableNode>(PassNode::Color, 1u, &alive).has_value());
        EXPECT_EQ(alive, 4);
        EXPECT_FALSE(graph.contains_edge(PassNode::Lead, PassNode::Color));
        ASSERT_TRUE(graph.add_edge(PassNode::Lead, PassNode::Color).has_value());
        ASSERT_TRUE(graph.add_edge(PassNode::Color, PassNode::Alpha).has_value());
        EXPECT_EQ(graph.edge_count(), 4u);
    }
    EXPECT_EQ(alive, 0);
}

TEST(frame_graph_retained, ownership_across_move_and_ecs_world_lifecycle) {
    int alive = 0;
    {
        epix::ecs::World world;
        world.init_resource<fg::FrameGraph>();

        auto& graph = world.resource_mut<fg::FrameGraph>();
        ASSERT_TRUE(graph.add_node<TrackedNode>(PassNode::CameraDriver, 2u, &alive).has_value());
        auto& view = graph.add_sub_graph(SceneGraph::MainView)->get();
        auto& post = view.add_sub_graph(SceneGraph::PostProcess)->get();
        ASSERT_TRUE(post.add_node<TrackedNode>(PassNode::Tonemap, 1u, &alive).has_value());
        EXPECT_EQ(alive, 2);

        fg::FrameGraph moved(std::move(graph));
        EXPECT_EQ(alive, 2);
        EXPECT_TRUE(moved.contains_node(PassNode::CameraDriver));
        auto moved_view = moved.get_sub_graph(SceneGraph::MainView);
        ASSERT_TRUE(moved_view.has_value());
        auto moved_post = moved_view->get().get_sub_graph(SceneGraph::PostProcess);
        ASSERT_TRUE(moved_post.has_value());
        EXPECT_TRUE(moved_post->get().contains_node(PassNode::Tonemap));

        world.resource_mut<fg::FrameGraph>() = std::move(moved);
        EXPECT_EQ(alive, 2);

        const auto& ro = world.resource<fg::FrameGraph>();
        EXPECT_TRUE(ro.contains_node(PassNode::CameraDriver));
        EXPECT_EQ(ro.sub_graph_count(), 1u);
    }
    EXPECT_EQ(alive, 0);
}

TEST(frame_graph_retained, detaching_child_by_move_leaves_valid_empty_slot_and_preserves_ownership) {
    int alive = 0;
    {
        fg::FrameGraph root;
        ASSERT_TRUE(root.add_node<TrackedNode>(PassNode::CameraDriver, 1u, &alive).has_value());

        {
            auto& view = root.add_sub_graph(SceneGraph::MainView)->get();
            ASSERT_TRUE(view.add_node<TrackedNode>(PassNode::Lead, 2u, &alive).has_value());
            ASSERT_TRUE(view.add_node<TrackedNode>(PassNode::Tail, 3u, &alive).has_value());
            ASSERT_TRUE(view.add_edge(PassNode::Lead, PassNode::Tail).has_value());
            ASSERT_TRUE(view.add_edge(PassNode::Tail, PassNode::Lead).has_value());

            auto& post = view.add_sub_graph(SceneGraph::PostProcess)->get();
            ASSERT_TRUE(post.add_node<TrackedNode>(PassNode::Tonemap, 1u, &alive).has_value());
            EXPECT_EQ(alive, 4);

            // Moving out an in-tree child keeps the parent slot in a valid empty state with zero null dereferences.
            fg::FrameGraph detached(std::move(view));
            EXPECT_EQ(alive, 4);
            EXPECT_TRUE(root.contains_sub_graph(SceneGraph::MainView));

            EXPECT_EQ(view.node_count(), 0u);
            EXPECT_EQ(view.edge_count(), 0u);
            EXPECT_EQ(view.sub_graph_count(), 0u);
            EXPECT_FALSE(view.contains_node(PassNode::Lead));
            EXPECT_FALSE(view.contains_edge(PassNode::Lead, PassNode::Tail));
            EXPECT_FALSE(view.contains_sub_graph(SceneGraph::PostProcess));
            EXPECT_FALSE(view.get_sub_graph(SceneGraph::PostProcess).has_value());
            EXPECT_FALSE(std::as_const(view).get_sub_graph(SceneGraph::PostProcess).has_value());

            auto rem_node = view.remove_node(PassNode::Lead);
            ASSERT_FALSE(rem_node.has_value());
            EXPECT_TRUE(std::holds_alternative<fg::TopologyError::MissingNode>(rem_node.error().data));

            auto add_e = view.add_edge(PassNode::Lead, PassNode::Tail);
            ASSERT_FALSE(add_e.has_value());
            EXPECT_TRUE(std::holds_alternative<fg::TopologyError::MissingNode>(add_e.error().data));

            auto rem_e = view.remove_edge(PassNode::Lead, PassNode::Tail);
            ASSERT_FALSE(rem_e.has_value());
            EXPECT_TRUE(std::holds_alternative<fg::TopologyError::MissingNode>(rem_e.error().data));

            auto rem_sub = view.remove_sub_graph(SceneGraph::PostProcess);
            ASSERT_FALSE(rem_sub.has_value());
            EXPECT_TRUE(std::holds_alternative<fg::TopologyError::MissingSubGraph>(rem_sub.error().data));

            epix::ecs::World world;
            EXPECT_TRUE(evaluate(root, world, PassNode::CameraDriver));
            auto detached_err = evaluate(detached, world, PassNode::Tail);
            ASSERT_FALSE(detached_err);
            EXPECT_TRUE(std::holds_alternative<fg::RunError::Cycle>(detached_err.error().data));
            ASSERT_TRUE(detached.remove_edge(PassNode::Tail, PassNode::Lead));
            EXPECT_TRUE(evaluate(detached, world, PassNode::Tail));
            auto detached_post = detached.get_sub_graph(SceneGraph::PostProcess);
            ASSERT_TRUE(detached_post.has_value());
            EXPECT_TRUE(detached_post->get().contains_node(PassNode::Tonemap));

            // Re-populating the moved-from child lazily allocates fresh state; self-move assignment is safe.
            ASSERT_TRUE(view.add_node<TrackedNode>(PassNode::Alpha, 5u, &alive).has_value());
            EXPECT_EQ(alive, 5);
            fg::FrameGraph* self_alias = &view;
            view                       = std::move(*self_alias);
            EXPECT_TRUE(view.contains_node(PassNode::Alpha));

            ASSERT_TRUE(root.remove_sub_graph(SceneGraph::MainView).has_value());
            EXPECT_EQ(alive, 4);
        }

        // Detached subtree destroyed; only root's CameraDriver remains.
        EXPECT_EQ(alive, 1);
    }
    EXPECT_EQ(alive, 0);
}

TEST(frame_graph_retained, move_assignment_can_promote_a_child) {
    // Safe promotion of direct child into root (root = std::move(view)):
    // previous root + sibling subgraphs are destroyed cleanly without touching detached child state.
    {
        int alive = 0;
        {
            fg::FrameGraph root;
            ASSERT_TRUE(root.add_node<TrackedNode>(PassNode::CameraDriver, 1u, &alive).has_value());
            auto& preview = root.add_sub_graph(SceneGraph::Preview)->get();
            ASSERT_TRUE(preview.add_node<TrackedNode>(PassNode::Alpha, 2u, &alive).has_value());

            auto& view = root.add_sub_graph(SceneGraph::MainView)->get();
            ASSERT_TRUE(view.add_node<TrackedNode>(PassNode::Lead, 2u, &alive).has_value());
            ASSERT_TRUE(view.add_node<TrackedNode>(PassNode::Tail, 2u, &alive).has_value());
            ASSERT_TRUE(view.add_edge(PassNode::Lead, PassNode::Tail).has_value());

            auto& post = view.add_sub_graph(SceneGraph::PostProcess)->get();
            ASSERT_TRUE(post.add_node<TrackedNode>(PassNode::Tonemap, 1u, &alive).has_value());
            EXPECT_EQ(alive, 5);

            root = std::move(view);
            EXPECT_EQ(alive, 3);
            EXPECT_FALSE(root.contains_node(PassNode::CameraDriver));
            EXPECT_FALSE(root.contains_sub_graph(SceneGraph::Preview));
            EXPECT_TRUE(root.contains_node(PassNode::Lead));
            EXPECT_TRUE(root.contains_node(PassNode::Tail));
            EXPECT_EQ(root.sub_graph_count(), 1u);

            auto promoted_post = root.get_sub_graph(SceneGraph::PostProcess);
            ASSERT_TRUE(promoted_post.has_value());
            EXPECT_TRUE(promoted_post->get().contains_node(PassNode::Tonemap));

            epix::ecs::World world;
            EXPECT_TRUE(evaluate(root, world, PassNode::Tail));
        }
        EXPECT_EQ(alive, 0);
    }

    // Safe promotion of deeper grandchild into root (root = std::move(post)):
    // multi-level ancestors and intermediate nodes are torn down cleanly while grandchild becomes root.
    {
        int alive = 0;
        {
            fg::FrameGraph root;
            ASSERT_TRUE(root.add_node<TrackedNode>(PassNode::CameraDriver, 1u, &alive).has_value());
            auto& view = root.add_sub_graph(SceneGraph::MainView)->get();
            ASSERT_TRUE(view.add_node<TrackedNode>(PassNode::Lead, 2u, &alive).has_value());

            auto& post = view.add_sub_graph(SceneGraph::PostProcess)->get();
            ASSERT_TRUE(post.add_node<TrackedNode>(PassNode::Tonemap, 3u, &alive).has_value());
            ASSERT_TRUE(post.add_node<TrackedNode>(PassNode::Color, 4u, &alive).has_value());
            ASSERT_TRUE(post.add_edge(PassNode::Color, PassNode::Tonemap).has_value());
            EXPECT_EQ(alive, 4);

            root = std::move(post);
            EXPECT_EQ(alive, 2);
            EXPECT_EQ(root.node_count(), 2u);
            EXPECT_EQ(root.sub_graph_count(), 0u);
            EXPECT_TRUE(root.contains_node(PassNode::Color));
            EXPECT_TRUE(root.contains_node(PassNode::Tonemap));

            epix::ecs::World world;
            EXPECT_TRUE(evaluate(root, world, PassNode::Tonemap));
        }
        EXPECT_EQ(alive, 0);
    }
}

TEST_F(GraphTest, pull_two_outputs_once_per_runner_and_only_on_the_taken_branch) {
    auto& child    = root.add_sub_graph(SceneGraph::PostProcess)->get();
    unsigned seeds = 0, relays = 0, copies = 0, unused = 0;
    add(root, PassNode::Lead, [&](fg::GraphContext& ctx, View) -> Task {
        ++seeds;
        if (auto r = ctx.set_slot("a", {epix::ecs::Entity::from_index(11)}); !r) co_return r;
        co_return ctx.set_slot("b", {epix::ecs::Entity::from_index(22)});
    });
    add(child, PassNode::Color, [&](fg::GraphContext& ctx, View) -> Task {
        ++relays;
        for (auto [src, dst] : {std::pair{"b", "first"}, std::pair{"a", "second"}}) {
            auto input = co_await ctx.get_slot(PassNode::Lead, src);
            if (!input) co_return std::unexpected(input.error());
            if (auto r = ctx.set_slot(dst, *input); !r) co_return r;
        }
        co_return Status{};
    });
    std::vector<std::size_t> observed;
    add(root, PassNode::Tail, [&](fg::GraphContext& ctx, View) -> Task {
        ++copies;
        for (std::string name : {"first", "second"}) {
            // The task survives the temporary lookup handle.
            auto pending =
                ctx.subgraph(SceneGraph::PostProcess, std::nullopt).get_slot(PassNode::Color, std::move(name));
            auto result = co_await std::move(pending);
            if (!result) co_return std::unexpected(result.error());
            observed.push_back(std::get<epix::ecs::Entity>(result->data).index);
        }
        co_return Status{};
    });
    add(root, PassNode::Depth, [&](auto&, View) -> Task {
        ++unused;
        co_return Status{};
    });
    auto first = runner();
    EXPECT_EQ(seeds, 0u);
    auto slot = first.subgraph(SceneGraph::PostProcess, {}).get_slot(PassNode::Color, "first");
    ASSERT_TRUE(slot);
    EXPECT_EQ(std::get<epix::ecs::Entity>(slot->data).index, 22u);
    EXPECT_EQ(copies, 0u);
    ASSERT_TRUE(first.run_node(PassNode::Tail));
    ASSERT_TRUE(first.get_slot(PassNode::Lead, "a"));
    ASSERT_TRUE(first.run_node(PassNode::Tail));
    EXPECT_EQ(observed, (std::vector<std::size_t>{22, 11}));
    EXPECT_EQ(seeds, 1u);
    EXPECT_EQ(relays, 1u);
    EXPECT_EQ(copies, 1u);
    ASSERT_TRUE(runner().run_node(PassNode::Tail));
    EXPECT_EQ(seeds, 2u);
    EXPECT_EQ(relays, 2u);
    EXPECT_EQ(copies, 2u);
    EXPECT_EQ(unused, 0u);
}

TEST_F(GraphTest, run_all_visits_top_level_nodes_and_reuses_explicit_requests) {
    auto& child = root.add_sub_graph(SceneGraph::PostProcess)->get();
    std::mutex mutex;
    std::vector<PassNode> visits;
    auto record = [&](PassNode label) {
        std::lock_guard lock(mutex);
        visits.push_back(label);
    };
    auto note = [&](PassNode label) {
        return [&, label](auto&, View view) -> Task {
            EXPECT_FALSE(view);
            record(label);
            co_return Status{};
        };
    };
    add(root, PassNode::Tail, [&](auto& ctx, View view) -> Task {
        if (auto done = co_await ctx.run_node(PassNode::Alpha); !done) co_return done;
        EXPECT_FALSE(view);
        record(PassNode::Tail);
        co_return Status{};
    });
    add(root, PassNode::Lead, note(PassNode::Lead));
    add(root, PassNode::Alpha, note(PassNode::Alpha));
    add(root, PassNode::Depth, note(PassNode::Depth));
    add(child, PassNode::Color, note(PassNode::Color));
    ASSERT_TRUE(root.add_edge(PassNode::Lead, PassNode::Tail));

    auto eval = runner();
    ASSERT_TRUE(eval.run_all());
    EXPECT_LT(std::ranges::find(visits, PassNode::Lead), std::ranges::find(visits, PassNode::Tail));
    EXPECT_LT(std::ranges::find(visits, PassNode::Alpha), std::ranges::find(visits, PassNode::Tail));
    auto sorted = visits;
    std::ranges::sort(sorted);
    EXPECT_EQ(sorted, (std::vector{PassNode::Lead, PassNode::Alpha, PassNode::Depth, PassNode::Tail}));
    ASSERT_TRUE(eval.run_node(PassNode::Lead));
    ASSERT_TRUE(eval.subgraph(SceneGraph::PostProcess, std::nullopt).run_node(PassNode::Color));
    ASSERT_TRUE(eval.run_all());
    ASSERT_EQ(visits.size(), 5u);
    EXPECT_EQ(visits.back(), PassNode::Color);
}

TEST_F(GraphTest, slot_request_outlives_the_subgraph_context_and_slot_name) {
    auto& child = root.add_sub_graph(SceneGraph::PostProcess)->get();
    const std::string slot_name(256, 's');
    const auto view = epix::ecs::Entity::from_parts(17, 3);
    unsigned runs = 0;
    add(child, PassNode::Color, [&](auto& ctx, View selected_view) -> Task {
        ++runs;
        co_return ctx.set_slot(slot_name, {selected_view.value()});
    });
    add(root, PassNode::Tail, [&](auto& ctx, View) -> Task {
        // The caller's name and lookup handle are both destroyed before the task starts.
        auto pending = [&] {
            const auto scope = ctx.subgraph(SceneGraph::PostProcess, view);
            const auto name  = slot_name;
            return scope.get_slot(PassNode::Color, name);
        }();
        auto missing_slot = ctx.subgraph(SceneGraph::PostProcess, view)
                                .get_slot(PassNode::Color, std::string(256, 'x'));
        auto missing_node = ctx.subgraph(SceneGraph::PostProcess, view).run_node(PassNode::Depth);
        EXPECT_EQ(runs, 0u);
        auto bad_slot = co_await std::move(missing_slot);
        EXPECT_FALSE(bad_slot);
        if (!bad_slot) {
            const auto* invalid = std::get_if<fg::RunError::InvalidSlot>(&bad_slot.error().data);
            EXPECT_NE(invalid, nullptr);
            if (invalid) EXPECT_EQ(invalid->slot, fg::SlotLabel{std::string(256, 'x')});
        }
        auto bad_node = co_await std::move(missing_node);
        EXPECT_FALSE(bad_node);
        if (!bad_node) EXPECT_TRUE(std::holds_alternative<fg::RunError::MissingNode>(bad_node.error().data));
        EXPECT_EQ(runs, 1u);
        auto input = co_await std::move(pending);
        if (!input) co_return std::unexpected(std::move(input).error());
        co_return ctx.set_slot("observed", *input);
    });

    auto run = runner();
    const auto result = run.get_slot(PassNode::Tail, "observed");
    ASSERT_TRUE(result) << fg::to_string(result.error());
    EXPECT_EQ(std::get<epix::ecs::Entity>(result->data), view);
    EXPECT_EQ(runs, 1u);
}

TEST_F(GraphTest, pending_lookup_and_active_output_survive_growth_during_evaluation) {
    using Entity = epix::ecs::Entity;
    constexpr std::uint32_t view_count = 256;
    const auto first_view = Entity::from_parts(0, 3);
    auto& child = root.add_sub_graph(SceneGraph::PostProcess)->get();
    unsigned runs = 0;
    add(child, PassNode::Color, [&](auto& ctx, View view) -> Task {
        ++runs;
        co_return ctx.set_slot("view", {view.value()});
    });
    add(root, PassNode::Tail, [&](auto& ctx, View) -> Task {
        auto first = ctx.subgraph(SceneGraph::PostProcess, first_view).get_slot(PassNode::Color, "view");
        // Grow both lookup and execution storage while Tail holds a draft and a pending task.
        for (std::uint32_t i = 1; i < view_count; ++i) {
            const auto view = Entity::from_parts(i, 3);
            auto result = co_await ctx.subgraph(SceneGraph::PostProcess, view).get_slot(PassNode::Color, "view");
            if (!result) co_return std::unexpected(std::move(result).error());
            EXPECT_EQ(std::get<Entity>(result->data), view);
        }
        auto result = co_await std::move(first);
        if (!result) co_return std::unexpected(std::move(result).error());
        co_return ctx.set_slot("first", *result);
    });

    auto run = runner();
    auto first = run.get_slot(PassNode::Tail, "first");
    ASSERT_TRUE(first) << fg::to_string(first.error());
    EXPECT_EQ(std::get<Entity>(first->data), first_view);
    auto cached = run.subgraph(SceneGraph::PostProcess, first_view).get_slot(PassNode::Color, "view");
    ASSERT_TRUE(cached);
    EXPECT_EQ(*cached, *first);
    EXPECT_EQ(runs, view_count);
}

TEST_F(GraphTest, scope_uses_definition_and_full_view_and_falls_back_to_owners_view) {
    using Entity = epix::ecs::Entity;
    Entity l = Entity::from_parts(3, 1), r = Entity::from_parts(3, 2);
    auto& scene = root.add_sub_graph(SceneGraph::MainView)->get();
    auto& post  = scene.add_sub_graph(SceneGraph::PostProcess)->get();
    auto& other = root.add_sub_graph(SceneGraph::Preview)->get().add_sub_graph(SceneGraph::PostProcess)->get();
    std::vector<View> shadow, base, paint;
    add(root, PassNode::Shadows, [&](auto&, View v) -> Task {
        shadow.push_back(v);
        co_return Status{};
    });
    add(scene, PassNode::Color, [&](auto& ctx, View v) -> Task {
        base.push_back(v);
        co_return co_await ctx.run_node(PassNode::Shadows);
    });
    add(post, PassNode::Probe, [&](auto& ctx, View v) -> Task {
        paint.push_back(v);
        co_return co_await ctx.run_node(PassNode::Color);
    });
    add(other, PassNode::Probe, [&](auto&, View v) -> Task {
        paint.push_back(v);
        co_return Status{};
    });
    auto run = runner();
    auto left = run.subgraph(SceneGraph::MainView, l).subgraph(SceneGraph::PostProcess, l);
    ASSERT_TRUE(left.run_node(PassNode::Probe));
    auto copied = left;
    auto moved = std::move(copied);
    ASSERT_TRUE(moved.run_node(PassNode::Probe));
    ASSERT_TRUE(run.subgraph(SceneGraph::MainView, r).subgraph(SceneGraph::PostProcess, r).run_node(PassNode::Probe));
    ASSERT_TRUE(run.subgraph(SceneGraph::Preview, l).subgraph(SceneGraph::PostProcess, l).run_node(PassNode::Probe));
    EXPECT_EQ(shadow, (std::vector<View>{std::nullopt}));
    EXPECT_EQ(base, (std::vector<View>{l, r}));
    EXPECT_EQ(paint, (std::vector<View>{l, r, l}));
}

TEST_F(GraphTest, nested_scope_keeps_its_parent_view_when_the_child_view_matches) {
    using Entity = epix::ecs::Entity;
    const auto left = Entity::from_parts(3, 1), right = Entity::from_parts(3, 2);
    auto& scene = root.add_sub_graph(SceneGraph::MainView)->get();
    auto& post  = scene.add_sub_graph(SceneGraph::PostProcess)->get();
    add(scene, PassNode::Color, [](auto& ctx, View view) -> Task {
        co_return ctx.set_slot("view", {view.value()});
    });
    unsigned calls = 0;
    add(post, PassNode::Probe, [&](auto&, View view) -> Task {
        EXPECT_FALSE(view);
        ++calls;
        co_return Status{};
    });

    auto run = runner();
    for (auto parent : {left, right, left}) {
        auto scope = run.subgraph(SceneGraph::MainView, parent).subgraph(SceneGraph::PostProcess, {});
        auto result = scope.get_slot(PassNode::Color, "view");
        ASSERT_TRUE(result);
        EXPECT_EQ(std::get<Entity>(result->data), parent);
        ASSERT_TRUE(scope.run_node(PassNode::Probe));
    }
    EXPECT_EQ(calls, 1u);  // The two scopes still share the same child execution.
}

TEST_F(GraphTest, nearest_declaration_wins_and_unresolved_paths_never_fall_back) {
    auto& scene = root.add_sub_graph(SceneGraph::MainView)->get();
    int calls   = 0;
    add(root, PassNode::Color, [&](auto& ctx, View) -> Task {
        ++calls;
        co_return ctx.set_slot("x", {epix::ecs::Entity::from_index(1)});
    });
    add(scene, PassNode::Color, [&](auto&, View) -> Task {
        ++calls;
        co_return Status{};
    });
    add(root, PassNode::Tail, [](auto& ctx, View) -> Task {
        auto slot = co_await ctx.subgraph(SceneGraph::MainView, {}).get_slot(PassNode::Color, "x");
        if (!slot) co_return std::unexpected(std::move(slot).error());
        co_return Status{};
    });
    auto run = runner();
    const auto check_unknown_slot = [](const auto& result) {
        ASSERT_FALSE(result);
        const auto* slot = std::get_if<fg::RunError::InvalidSlot>(&result.error().data);
        ASSERT_NE(slot, nullptr);
        EXPECT_EQ(slot->reason, fg::RunError::InvalidSlot::Reason::Unknown);
        EXPECT_EQ(slot->slot, fg::SlotLabel{"x"});
        ASSERT_TRUE(result.error().location);
        EXPECT_EQ(result.error().location->graph_path, (std::vector<fg::GraphLabel>{SceneGraph::MainView}));
    };
    check_unknown_slot(run.subgraph(SceneGraph::MainView, {}).get_slot(PassNode::Color, "x"));
    check_unknown_slot(run.run_node(PassNode::Tail));
    auto missing =
        run.subgraph(SceneGraph::PostProcess, {}).subgraph(SceneGraph::Shadows, {}).run_node(PassNode::Color);
    ASSERT_FALSE(missing);
    EXPECT_EQ(std::get<fg::RunError::MissingSubGraph>(missing.error().data).path,
              (std::vector<fg::GraphLabel>{SceneGraph::PostProcess, SceneGraph::Shadows}));
    auto absent = run.run_node(PassNode::Depth);
    ASSERT_FALSE(absent);
    EXPECT_TRUE(std::holds_alternative<fg::RunError::MissingNode>(absent.error().data));
    EXPECT_EQ(calls, 1);  // The local node ran, but it did not publish "x". The parent was not used.
}

TEST_F(GraphTest, effect_edges_force_predecessors_and_cycle_witness_follows_live_waits) {
    unsigned seeds = 0, sinks = 0, relays = 0;
    auto& child = root.add_sub_graph(SceneGraph::PostProcess)->get();
    add(root, PassNode::Lead, [&](auto&, View) -> Task {
        ++seeds;
        co_return Status{};
    });
    add(child, PassNode::Color, [&](auto& ctx, View) -> Task {
        ++relays;
        co_return co_await ctx.run_node(PassNode::Lead);
    });
    add(root, PassNode::Tail, [&](auto& ctx, View) -> Task {
        ++sinks;
        co_return co_await ctx.subgraph(SceneGraph::PostProcess, {}).run_node(PassNode::Color);
    });
    ASSERT_TRUE(root.add_edge(PassNode::Tail, PassNode::Lead));
    {
        auto run    = runner();
        auto result = run.subgraph(SceneGraph::PostProcess, {}).run_node(PassNode::Color);
        ASSERT_FALSE(result);
        const auto& path = std::get<fg::RunError::Cycle>(result.error().data).path;
        ASSERT_EQ(path.size(), 4u);
        EXPECT_EQ(path.front(), path.back());
        EXPECT_EQ(path[0].node, PassNode::Color);
        EXPECT_EQ(path[1].node, PassNode::Lead);
        EXPECT_EQ(path[2].node, PassNode::Tail);
        EXPECT_EQ(path[0].graph_path, (std::vector<fg::GraphLabel>{SceneGraph::PostProcess}));
        EXPECT_TRUE(path[1].graph_path.empty());
        EXPECT_FALSE(run.run_node(PassNode::Lead));  // cached failure, not a new visit
        EXPECT_EQ(seeds, 0u);
        EXPECT_EQ(relays, 1u);
        EXPECT_EQ(sinks, 1u);
    }
    ASSERT_TRUE(root.remove_edge(PassNode::Tail, PassNode::Lead));
    ASSERT_TRUE(runner().run_node(PassNode::Tail));
    EXPECT_EQ(seeds, 1u);
    EXPECT_EQ(relays, 2u);
    EXPECT_EQ(sinks, 2u);
}

TEST_F(GraphTest, diamond_runs_the_common_effect_once_and_unrequested_cycles_do_not_run) {
    std::vector<PassNode> seen;
    for (auto n : {PassNode::Lead, PassNode::Color, PassNode::Alpha, PassNode::Tail, PassNode::Depth})
        add(root, n, [&, n](auto&, View) -> Task {
            seen.push_back(n);
            co_return Status{};
        });
    ASSERT_TRUE(root.add_edge(PassNode::Lead, PassNode::Color));
    ASSERT_TRUE(root.add_edge(PassNode::Lead, PassNode::Alpha));
    ASSERT_TRUE(root.add_edge(PassNode::Color, PassNode::Tail));
    ASSERT_TRUE(root.add_edge(PassNode::Alpha, PassNode::Tail));
    ASSERT_TRUE(root.add_edge(PassNode::Depth, PassNode::Depth));
    auto run = runner();
    ASSERT_TRUE(run.run_node(PassNode::Tail));
    EXPECT_EQ(seen, (std::vector<PassNode>{PassNode::Lead, PassNode::Color, PassNode::Alpha, PassNode::Tail}));
    EXPECT_FALSE(run.run_node(PassNode::Depth));
}

namespace {
class TwoBranchGate {
    std::mutex mutex_;
    std::condition_variable ready_;
    unsigned arrived_ = 0;

   public:
    bool meet() {
        std::unique_lock lock(mutex_);
        if (++arrived_ == 2) ready_.notify_all();
        return ready_.wait_for(lock, std::chrono::seconds(3), [&] { return arrived_ == 2; });
    }
};
}  // namespace

TEST_F(GraphTest, run_all_overlaps_roots_and_evaluates_their_shared_producer_once) {
    TwoBranchGate parallel;
    const auto entity = world.spawn().id();
    std::atomic<unsigned> calls = 0;
    for (auto label : {PassNode::Lead, PassNode::Tail}) {
        add(root, label, [&](auto& ctx, View) -> Task {
            if (!parallel.meet()) throw std::runtime_error("top-level nodes did not overlap");
            auto value = co_await ctx.get_slot(PassNode::Color, "entity");
            if (!value) co_return std::unexpected(std::move(value).error());
            EXPECT_EQ(*value, fg::SlotValue{entity});
            co_return Status{};
        });
    }
    add(root, PassNode::Color, [&](auto& ctx, View) -> Task {
        ++calls;
        co_return ctx.set_slot("entity", {entity});
    });
    auto eval = runner();
    ASSERT_TRUE(eval.run_all());
    const auto value = eval.get_slot(PassNode::Color, "entity");
    ASSERT_TRUE(value);
    EXPECT_EQ(*value, fg::SlotValue{entity});
    ASSERT_TRUE(eval.run_all());
    EXPECT_EQ(calls.load(), 1u);
}

TEST_F(GraphTest, run_all_joins_started_work_before_propagating_an_exception) {
    TwoBranchGate parallel;
    std::promise<void> unwound;
    std::latch release_sibling{1};
    std::atomic<unsigned> completed = 0;
    auto& child = root.add_sub_graph(SceneGraph::PostProcess)->get();
    add(child, PassNode::Probe, [&](auto&, View) -> Task {
        release_sibling.wait();
        co_return Status{};
    });
    add(root, PassNode::Lead, [&](auto&, View) -> Task {
        if (!parallel.meet()) throw std::runtime_error("top-level nodes did not overlap");
        struct NotifyOnUnwind {
            std::promise<void>& signal;
            ~NotifyOnUnwind() { signal.set_value(); }
        } notify{unwound};
        throw std::logic_error("failed root");
        co_return Status{};
    });
    add(root, PassNode::Tail, [&](auto& ctx, View) -> Task {
        if (!parallel.meet()) throw std::runtime_error("top-level nodes did not overlap");
        // Even if this root starts on the caller, it suspends before waiting
        // for the latch. Without the join, the caller could return early.
        if (auto result = co_await ctx.subgraph(SceneGraph::PostProcess, {}).run_node(PassNode::Probe); !result)
            co_return result;
        ++completed;
        co_return Status{};
    });
    auto eval = runner();
    auto failure = unwound.get_future();
    auto run = std::async(std::launch::async, [&] { return eval.run_all(); });
    const auto signaled = failure.wait_for(std::chrono::seconds(4));
    const auto premature = run.wait_for(std::chrono::milliseconds(10));
    release_sibling.count_down();
    EXPECT_EQ(signaled, std::future_status::ready);
    EXPECT_EQ(premature, std::future_status::timeout);
    EXPECT_THROW((void)run.get(), std::logic_error);
    EXPECT_EQ(completed.load(), 1u);
    EXPECT_TRUE(eval.run_node(PassNode::Tail));
    EXPECT_EQ(completed.load(), 1u);
}

TEST_F(GraphTest, run_all_checks_other_edges_in_a_direct_chain) {
    std::vector<PassNode> seen;
    for (auto node : {PassNode::Lead, PassNode::Color, PassNode::Tail}) {
        add(root, node, [&, node](auto&, View) -> Task {
            seen.push_back(node);
            co_return Status{};
        });
    }
    ASSERT_TRUE(root.add_edge(PassNode::Lead, PassNode::Color));
    ASSERT_TRUE(root.add_edge(PassNode::Color, PassNode::Tail));
    ASSERT_TRUE(root.add_edge(PassNode::Tail, PassNode::Color));

    auto eval = runner();
    const auto result = eval.run_all();
    ASSERT_FALSE(result);
    EXPECT_TRUE(std::holds_alternative<fg::RunError::Cycle>(result.error().data));
    EXPECT_EQ(seen, (std::vector<PassNode>{PassNode::Lead}));
}

TEST_F(GraphTest, run_all_visits_pending_roots_before_a_cached_failure) {
    unsigned before = 0;
    unsigned after = 0;
    add(root, PassNode::Lead, [&](auto&, View) -> Task {
        ++before;
        co_return Status{};
    });
    add(root, PassNode::Color, [](auto&, View) -> Task {
        co_return std::unexpected(fg::RunError{fg::NodeRunError::MissingView{}});
    });
    add(root, PassNode::Tail, [&](auto&, View) -> Task {
        ++after;
        co_return Status{};
    });

    auto eval = runner();
    ASSERT_FALSE(eval.run_node(PassNode::Color));
    for (int i = 0; i < 2; ++i) {
        const auto result = eval.run_all();
        ASSERT_FALSE(result);
        ASSERT_TRUE(result.error().location);
        EXPECT_EQ(result.error().location->node, PassNode::Color);
        EXPECT_EQ(before, 1u);
        EXPECT_EQ(after, 0u);
    }
}

TEST_F(GraphTest, run_all_detects_cycles_between_top_level_requests) {
    TwoBranchGate parallel;
    add(root, PassNode::Lead, [&](auto& ctx, View) -> Task {
        if (!parallel.meet()) throw std::runtime_error("top-level nodes did not overlap");
        co_return co_await ctx.run_node(PassNode::Tail);
    });
    add(root, PassNode::Tail, [&](auto& ctx, View) -> Task {
        if (!parallel.meet()) throw std::runtime_error("top-level nodes did not overlap");
        co_return co_await ctx.run_node(PassNode::Lead);
    });
    auto eval = runner();
    const auto result = eval.run_all();
    ASSERT_FALSE(result);
    const auto* cycle = std::get_if<fg::RunError::Cycle>(&result.error().data);
    ASSERT_NE(cycle, nullptr);
    ASSERT_EQ(cycle->path.size(), 3u);
    EXPECT_EQ(cycle->path.front(), cycle->path.back());
    EXPECT_NE(cycle->path[0].node, cycle->path[1].node);
}

TEST_F(GraphTest, when_all_runs_independent_views_in_parallel_and_shares_a_root_producer) {
    TwoBranchGate before_dependency, after_dependency;
    std::atomic<unsigned> shadow_calls{0};
    const auto left = world.spawn().id();
    const auto right = world.spawn().id();
    const auto shadow = world.spawn().id();
    auto& views = root.add_sub_graph(SceneGraph::MainView)->get();
    add(root, PassNode::Shadows, [&](auto& ctx, View) -> Task {
        ++shadow_calls;
        co_return ctx.set_slot("map", fg::SlotValue{shadow});
    });
    add(views, PassNode::Color, [&](auto& ctx, View view) -> Task {
        if (!before_dependency.meet()) throw std::runtime_error("view nodes did not overlap");
        auto result = co_await ctx.get_slot(PassNode::Shadows, "map");
        if (!result) co_return std::unexpected(std::move(result).error());
        EXPECT_EQ(*result, fg::SlotValue{shadow});
        if (!after_dependency.meet()) throw std::runtime_error("views did not resume independently");
        co_return ctx.set_slot("view", fg::SlotValue{*view});
    });
    add(root, PassNode::Tail, [&](auto& ctx, View) -> Task {
        auto [a, b] = co_await STDEXEC::when_all(ctx.subgraph(SceneGraph::MainView, left).get_slot(PassNode::Color, "view"),
                                                ctx.subgraph(SceneGraph::MainView, right).get_slot(PassNode::Color, "view"));
        if (!a) co_return std::unexpected(std::move(a).error());
        if (!b) co_return std::unexpected(std::move(b).error());
        EXPECT_EQ(*a, fg::SlotValue{left});
        EXPECT_EQ(*b, fg::SlotValue{right});
        co_return Status{};
    });
    auto run = runner();
    ASSERT_TRUE(run.run_node(PassNode::Tail));
    EXPECT_TRUE(run.subgraph(SceneGraph::MainView, left).run_node(PassNode::Color));
    EXPECT_TRUE(run.subgraph(SceneGraph::MainView, right).run_node(PassNode::Color));
    EXPECT_EQ(shadow_calls.load(), 1u);
}

TEST_F(GraphTest, when_all_can_request_two_outputs_from_one_producer) {
    unsigned calls = 0;
    const auto first = world.spawn().id();
    const auto second = world.spawn().id();
    add(root, PassNode::Color, [&](auto& ctx, View) -> Task {
        ++calls;
        if (auto published = ctx.set_slot("first", fg::SlotValue{first}); !published) co_return published;
        co_return ctx.set_slot("second", fg::SlotValue{second});
    });
    add(root, PassNode::Tail, [&](auto& ctx, View) -> Task {
        auto [a, b] = co_await STDEXEC::when_all(ctx.get_slot(PassNode::Color, "first"),
                                                ctx.get_slot(PassNode::Color, 1u));
        if (!a) co_return std::unexpected(std::move(a).error());
        if (!b) co_return std::unexpected(std::move(b).error());
        EXPECT_EQ(*a, fg::SlotValue{first});
        EXPECT_EQ(*b, fg::SlotValue{second});
        co_return Status{};
    });
    ASSERT_TRUE(runner().run_node(PassNode::Tail));
    EXPECT_EQ(calls, 1u);
}

TEST_F(GraphTest, when_all_detects_wait_cycles_between_sibling_branches) {
    TwoBranchGate parallel;
    const auto add_branch = [&](PassNode self, PassNode other) {
        add(root, self, [&, other](auto& ctx, View) -> Task {
            if (!parallel.meet()) throw std::runtime_error("dependent branches did not overlap");
            co_return co_await ctx.run_node(other);
        });
    };
    add_branch(PassNode::Lead, PassNode::Color);
    add_branch(PassNode::Color, PassNode::Lead);
    add(root, PassNode::Tail, [](auto& ctx, View) -> Task {
        auto [a, b] = co_await STDEXEC::when_all(ctx.run_node(PassNode::Lead), ctx.run_node(PassNode::Color));
        EXPECT_FALSE(a);
        EXPECT_FALSE(b);
        co_return a;
    });
    auto run = runner();
    auto failed = run.run_node(PassNode::Tail);
    ASSERT_FALSE(failed);
    const auto* cycle = std::get_if<fg::RunError::Cycle>(&failed.error().data);
    ASSERT_NE(cycle, nullptr);
    ASSERT_EQ(cycle->path.size(), 3u);
    EXPECT_EQ(cycle->path.front(), cycle->path.back());
    EXPECT_NE(cycle->path[0].node, cycle->path[1].node);
    EXPECT_NE(cycle->path[0].node, PassNode::Tail);
    EXPECT_NE(cycle->path[1].node, PassNode::Tail);
    EXPECT_FALSE(run.run_node(PassNode::Lead));
    EXPECT_FALSE(run.run_node(PassNode::Color));
}

TEST_F(GraphTest, an_exception_in_when_all_does_not_cancel_another_started_producer) {
    TwoBranchGate parallel;
    std::atomic<unsigned> finished{0};
    add(root, PassNode::Lead, [&](auto&, View) -> Task {
        if (!parallel.meet()) throw std::runtime_error("dependent branches did not overlap");
        throw std::logic_error("failed branch");
        co_return Status{};
    });
    add(root, PassNode::Color, [&](auto&, View) -> Task {
        if (!parallel.meet()) throw std::runtime_error("dependent branches did not overlap");
        ++finished;
        co_return Status{};
    });
    add(root, PassNode::Tail, [](auto& ctx, View) -> Task {
        co_await STDEXEC::when_all(ctx.run_node(PassNode::Lead), ctx.run_node(PassNode::Color));
        co_return Status{};
    });
    auto run = runner();
    EXPECT_THROW((void)run.run_node(PassNode::Tail), std::logic_error);
    EXPECT_EQ(finished.load(), 1u);
    EXPECT_TRUE(run.run_node(PassNode::Color));
    EXPECT_EQ(finished.load(), 1u);
}

TEST_F(GraphTest, existing_edges_survive_growth_and_replacement_does_not_restore_removed_edges) {
    std::vector<PassNode> seen;
    const auto add_effect = [&](PassNode label) {
        add(root, label, [&, label](auto&, View) -> Task {
            seen.push_back(label);
            co_return Status{};
        });
    };
    for (auto label : {PassNode::Lead, PassNode::Color, PassNode::Tail}) add_effect(label);
    ASSERT_TRUE(root.add_edge(PassNode::Lead, PassNode::Tail));
    ASSERT_TRUE(root.add_edge(PassNode::Color, PassNode::Tail));

    for (int i = 0; i < 256; ++i) ASSERT_TRUE(root.add_node<TrackedNode>(i));
    ASSERT_TRUE(runner().run_node(PassNode::Tail));
    EXPECT_EQ(seen, (std::vector<PassNode>{PassNode::Lead, PassNode::Color, PassNode::Tail}));

    ASSERT_TRUE(root.remove_node(PassNode::Lead));
    add_effect(PassNode::Lead);
    seen.clear();
    ASSERT_TRUE(runner().run_node(PassNode::Tail));
    EXPECT_EQ(seen, (std::vector<PassNode>{PassNode::Color, PassNode::Tail}));
}

TEST_F(GraphTest, failed_publication_does_not_expose_a_partial_result) {
    using Reason = fg::RunError::InvalidSlot::Reason;
    int calls = 0;
    add(root, PassNode::Lead, [](auto&, View) -> Task { co_return Status{}; });
    add(root, PassNode::Probe, [&](auto& ctx, View) -> Task {
        ++calls;
        const auto entity = epix::ecs::Entity::from_index(9);
        if (auto wrote = ctx.set_slot("ok", {entity}); !wrote) co_return wrote;
        if (auto done = co_await ctx.run_node(PassNode::Lead); !done) co_return done;
        co_return ctx.set_slot("ok", {entity});
    });
    const auto expect_producer_error = [](const std::expected<fg::SlotValue, fg::RunError>& result) {
        ASSERT_FALSE(result);
        const auto* error = std::get_if<fg::RunError::InvalidSlot>(&result.error().data);
        ASSERT_NE(error, nullptr);
        EXPECT_EQ(error->reason, Reason::AlreadySet);
        EXPECT_EQ(error->slot, fg::SlotLabel{"ok"});
        ASSERT_TRUE(result.error().location);
        EXPECT_EQ(result.error().location->node, PassNode::Probe);
    };
    add(root, PassNode::Tail, [&](auto& ctx, View) -> Task {
        auto [published, missing] = co_await STDEXEC::when_all(ctx.get_slot(PassNode::Probe, 0u),
                                                             ctx.get_slot(PassNode::Probe, "unknown"));
        expect_producer_error(published);
        expect_producer_error(missing);
        co_return Status{};
    });

    auto run = runner();
    ASSERT_TRUE(run.run_node(PassNode::Tail));
    for (auto label : {fg::SlotLabel{"ok"}, fg::SlotLabel{0u}, fg::SlotLabel{"unknown"}})
        expect_producer_error(run.get_slot(PassNode::Probe, std::move(label)));
    EXPECT_EQ(calls, 1);
}

TEST_F(GraphTest, null_native_handles_do_not_consume_names_or_indices) {
    using Reason = fg::RunError::InvalidSlot::Reason;
    add(root, PassNode::Probe, [](auto& ctx, View) -> Task {
        const auto publish = [&](fg::SlotValue value) {
            const auto rejected = ctx.set_slot("resource", std::move(value));
            EXPECT_FALSE(rejected);
            if (rejected) return;
            const auto* error = std::get_if<fg::RunError::InvalidSlot>(&rejected.error().data);
            ASSERT_NE(error, nullptr);
            EXPECT_EQ(error->reason, Reason::NullResource);
            EXPECT_EQ(error->slot, fg::SlotLabel{"resource"});
        };
        publish({wgpu::Buffer{}});
        publish({wgpu::TextureView{}});
        publish({wgpu::Texture{}});
        co_return ctx.set_slot("resource", fg::SlotValue::absent());
    });
    auto run = runner();
    const auto result = run.get_slot(PassNode::Probe, 0u);
    ASSERT_TRUE(result);
    EXPECT_TRUE(result->is_absent());
    EXPECT_FALSE(run.get_slot(PassNode::Probe, 1u));
}

TEST_F(GraphTest, numeric_publication_does_not_require_a_name_or_dense_indices) {
    using Reason = fg::RunError::InvalidSlot::Reason;
    const auto named     = world.spawn().id();
    const auto indexed   = world.spawn().id();
    const auto after_gap = world.spawn().id();
    constexpr auto sparse = std::numeric_limits<std::size_t>::max();
    add(root, PassNode::Probe, [&](auto& ctx, View) -> Task {
        if (auto r = ctx.set_slot(sparse, {indexed}); !r) co_return r;
        if (auto r = ctx.set_slot(2u, fg::SlotValue::absent()); !r) co_return r;
        if (auto r = ctx.set_slot("named", {named}); !r) co_return r;
        for (const auto index : {std::size_t{0}, sparse}) {
            const auto duplicate = ctx.set_slot(index, {after_gap});
            EXPECT_FALSE(duplicate);
            if (!duplicate) {
                const auto& error = std::get<fg::RunError::InvalidSlot>(duplicate.error().data);
                EXPECT_EQ(error.reason, Reason::AlreadySet);
                EXPECT_EQ(error.slot, fg::SlotLabel{index});
            }
        }
        if (auto r = ctx.set_slot(1u, fg::SlotValue::absent()); !r) co_return r;
        co_return ctx.set_slot("next", {after_gap});
    });

    auto run = runner();
    EXPECT_EQ(run.get_slot(PassNode::Probe, sparse), fg::SlotValue{indexed});
    EXPECT_FALSE(run.get_slot(PassNode::Probe, std::to_string(sparse)));
    EXPECT_EQ(run.get_slot(PassNode::Probe, 0u), fg::SlotValue{named});
    EXPECT_EQ(run.get_slot(PassNode::Probe, "named"), fg::SlotValue{named});
    EXPECT_EQ(run.get_slot(PassNode::Probe, 1u), fg::SlotValue::absent());
    EXPECT_EQ(run.get_slot(PassNode::Probe, 2u), fg::SlotValue::absent());
    EXPECT_EQ(run.get_slot(PassNode::Probe, 3u), fg::SlotValue{after_gap});
    EXPECT_FALSE(run.get_slot(PassNode::Probe, 4u));
    EXPECT_FALSE(run.get_slot(PassNode::Probe, sparse - 1));
}

TEST_F(GraphTest, each_view_publishes_its_own_outputs_and_indices) {
    using epix::ecs::Entity;
    using Reason = fg::RunError::InvalidSlot::Reason;
    auto& child = root.add_sub_graph(SceneGraph::Preview)->get();
    ASSERT_TRUE(child.add_sub_graph(SceneGraph::PostProcess));
    const auto left = Entity::from_index(6);
    const auto right = Entity::from_index(7);
    unsigned calls = 0;
    add(child, PassNode::Probe, [&](auto& ctx, View view) -> Task {
        ++calls;
        // A different lookup scope must not redirect publication.
        auto scoped = ctx.subgraph(SceneGraph::PostProcess, view);
        if (view == left) {
            if (auto done = scoped.set_slot("z", fg::SlotValue::absent()); !done) co_return done;
        }
        co_return scoped.set_slot("a", {*view});
    });

    auto run = runner();
    auto left_scope = run.subgraph(SceneGraph::Preview, left);
    auto right_scope = run.subgraph(SceneGraph::Preview, right);

    // Missing is distinct from an explicit absent value. A first lookup by an invalid
    // index still runs the node, since its published outputs are only known afterward.
    const auto missing = right_scope.get_slot(PassNode::Probe, 1u);
    ASSERT_FALSE(missing);
    const auto* error = std::get_if<fg::RunError::InvalidSlot>(&missing.error().data);
    ASSERT_NE(error, nullptr);
    EXPECT_EQ(error->reason, Reason::Unknown);
    EXPECT_EQ(error->slot, fg::SlotLabel{1u});
    EXPECT_NE(fg::to_string(missing.error()).find("#1"), std::string::npos);
    EXPECT_EQ(calls, 1);
    EXPECT_FALSE(right_scope.get_slot(PassNode::Probe, "z"));

    const auto explicit_absent = left_scope.get_slot(PassNode::Probe, "z");
    ASSERT_TRUE(explicit_absent);
    EXPECT_TRUE(explicit_absent->is_absent());
    EXPECT_EQ(left_scope.get_slot(PassNode::Probe, 0u).value(), *explicit_absent);

    const auto left_value = left_scope.get_slot(PassNode::Probe, "a");
    const auto right_value = right_scope.get_slot(PassNode::Probe, "a");
    ASSERT_TRUE(left_value);
    ASSERT_TRUE(right_value);
    EXPECT_EQ(std::get<Entity>(left_value->data), left);
    EXPECT_EQ(std::get<Entity>(right_value->data), right);
    EXPECT_EQ(left_scope.get_slot(PassNode::Probe, 1u).value(), *left_value);
    EXPECT_EQ(right_scope.get_slot(PassNode::Probe, 0u).value(), *right_value);
    EXPECT_EQ(calls, 2);
}

TEST_F(GraphTest, local_failure_keeps_original_producer_and_diagnostics_through_a_consumer) {
    auto& view = root.add_sub_graph(SceneGraph::MainView)->get();
    auto v     = epix::ecs::Entity::from_parts(8, 4);
    int calls  = 0;
    const fg::NodeRunError cause =
        fg::NodeRunError::Custom{std::make_error_code(std::errc::invalid_argument), "bad format"};
    add(view, PassNode::Color, [&](auto&, View) -> Task {
        ++calls;
        co_return std::unexpected(cause);
    });
    add(root, PassNode::Tail, [&](auto& ctx, View) -> Task {
        co_return co_await ctx.subgraph(SceneGraph::MainView, v).run_node(PassNode::Color);
    });
    auto run = runner();
    for (int i = 0; i < 2; i++) {
        auto done = run.run_node(PassNode::Tail);
        ASSERT_FALSE(done);
        const auto* error = std::get_if<fg::NodeRunError>(&done.error().data);
        ASSERT_NE(error, nullptr);
        EXPECT_EQ(*error, cause);
        ASSERT_TRUE(done.error().location);
        EXPECT_EQ(done.error().location->node, PassNode::Color);
        EXPECT_EQ(done.error().location->view, v);
        EXPECT_NE(fg::to_string(done.error()).find("bad format"), std::string::npos);
    }
    const auto slot = run.subgraph(SceneGraph::MainView, v).get_slot(PassNode::Color, "color");
    ASSERT_FALSE(slot);
    const auto* error = std::get_if<fg::NodeRunError>(&slot.error().data);
    ASSERT_NE(error, nullptr);
    EXPECT_EQ(*error, cause);
    EXPECT_EQ(calls, 1);
}

TEST_F(GraphTest, stopped_and_thrown_tasks_do_not_leave_spurious_active_cycles) {
    unsigned throws = 0, stops = 0;
    add(root, PassNode::Lead, [&](auto&, View) -> Task {
        ++throws;
        throw std::runtime_error("node exception");
        co_return Status{};
    });
    add(root, PassNode::Tail, [&](auto&, View) -> Task {
        ++stops;
        co_await STDEXEC::just_stopped();
        co_return Status{};
    });
    for (auto blocked : {PassNode::Color, PassNode::Alpha}) {
        add(root, blocked, [](auto&, View) -> Task {
            ADD_FAILURE() << "node ran despite a failed predecessor";
            co_return Status{};
        });
    }
    ASSERT_TRUE(root.add_edge(PassNode::Lead, PassNode::Color));
    ASSERT_TRUE(root.add_edge(PassNode::Tail, PassNode::Alpha));
    add(root, PassNode::Probe, [](auto&, View) -> Task { co_return Status{}; });
    auto run = runner();
    for (int i = 0; i < 2; i++) {
        EXPECT_THROW((void)run.run_node(PassNode::Color), std::runtime_error);
        EXPECT_THROW((void)run.run_node(PassNode::Lead), std::runtime_error);
        for (auto node : {PassNode::Alpha, PassNode::Tail}) {
            auto stopped = run.run_node(node);
            ASSERT_FALSE(stopped);
            EXPECT_TRUE(std::holds_alternative<fg::RunError::Stopped>(stopped.error().data));
            ASSERT_TRUE(stopped.error().location);
            EXPECT_EQ(stopped.error().location->node, PassNode::Tail);
        }
    }
    EXPECT_TRUE(run.run_node(PassNode::Probe));
    EXPECT_EQ(throws, 1u);
    EXPECT_EQ(stops, 1u);
}

TEST_F(GraphTest, first_await_selects_the_next_producer_and_a_rejected_write_can_be_handled) {
    std::uint32_t choice = 0;
    std::vector<PassNode> effects;
    add(root, PassNode::Probe, [&](auto& ctx, View) -> Task {
        if (auto first = ctx.set_slot("selection", {epix::ecs::Entity::from_index(choice)}); !first) co_return first;
        auto duplicate = ctx.set_slot("selection", {epix::ecs::Entity::from_index(1 - choice)});
        EXPECT_FALSE(duplicate);  // handled locally: publication must retain the original value
        co_return Status{};
    });
    for (auto label : {PassNode::Lead, PassNode::Depth})
        add(root, label, [&, label](auto&, View) -> Task {
            effects.push_back(label);
            co_return Status{};
        });
    add(root, PassNode::Tail, [](auto& ctx, View) -> Task {
        auto lead  = ctx.run_node(PassNode::Lead);
        auto depth = ctx.run_node(PassNode::Depth);
        auto pick = co_await ctx.get_slot(PassNode::Probe, "selection");
        if (!pick) co_return std::unexpected(pick.error());
        if (std::get<epix::ecs::Entity>(pick->data).index == 0) co_return co_await std::move(lead);
        co_return co_await std::move(depth);
    });
    ASSERT_TRUE(runner().run_node(PassNode::Tail));
    EXPECT_EQ(effects, (std::vector<PassNode>{PassNode::Lead}));
    choice = 1;
    ASSERT_TRUE(runner().run_node(PassNode::Tail));
    EXPECT_EQ(effects, (std::vector<PassNode>{PassNode::Lead, PassNode::Depth}));
}
