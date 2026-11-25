#include <epix/app.hpp>
#include <epix/ecs.hpp>
#include <epix/render/frame_graph.hpp>
#include <epix/render/schedule.hpp>

#include <gtest/gtest.h>

#include <concepts>
#include <cstdint>
#include <exception>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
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

    std::expected<void, fg::NodeRunError> run(fg::GraphContext&, fg::RenderContext&, const epix::ecs::World&) const override { return {}; }
};

struct ImmovableNode final : fg::Node {
    const std::uint32_t samples;
    AliveTracker alive;

    explicit ImmovableNode(std::uint32_t sample_count, int* alive_count)
        : samples(sample_count), alive(alive_count) {}
    ImmovableNode(const ImmovableNode&)            = delete;
    ImmovableNode& operator=(const ImmovableNode&) = delete;
    ImmovableNode(ImmovableNode&&)                 = delete;
    ImmovableNode& operator=(ImmovableNode&&)      = delete;

    std::expected<void, fg::NodeRunError> run(fg::GraphContext&, fg::RenderContext&, const epix::ecs::World&) const override { return {}; }
};

struct MissingRunNode final : fg::Node {};

struct NonConstRunAttempt final : fg::Node {
    using fg::Node::run;
    std::expected<void, fg::NodeRunError> run(fg::GraphContext&, fg::RenderContext&, const epix::ecs::World&) { return {}; }
};

struct NonConstWorldRunAttempt final : fg::Node {
    using fg::Node::run;
    std::expected<void, fg::NodeRunError> run(fg::GraphContext&, fg::RenderContext&, epix::ecs::World&) const { return {}; }
};

struct CountNode final : fg::Node {
    unsigned& count;
    fg::NodeLabel self_label;
    std::vector<fg::NodeLabel>* trace        = nullptr;
    std::vector<std::optional<epix::ecs::Entity>>* seen_views = nullptr;
    unsigned* prepare_count                  = nullptr;

    CountNode(unsigned& value,
              fg::NodeLabel label                                         = PassNode::CameraDriver,
              std::vector<fg::NodeLabel>* trace_out                       = nullptr,
              std::vector<std::optional<epix::ecs::Entity>>* views_out    = nullptr,
              unsigned* prepare_out                                       = nullptr)
        : count(value),
          self_label(label),
          trace(trace_out),
          seen_views(views_out),
          prepare_count(prepare_out) {}

    void prepare(epix::ecs::World&) override {
        if (prepare_count) ++(*prepare_count);
    }

    std::expected<void, fg::NodeRunError> run(fg::GraphContext& graph, fg::RenderContext&, const epix::ecs::World&) const override {
        ++count;
        if (seen_views) seen_views->push_back(graph.view());
        if (trace) trace->push_back(self_label);
        return {};
    }
};

struct RowComponent {
    std::uint32_t value = 0;
};

struct LateArchetypeTag {};

struct QueryNode final : fg::Node {
    epix::ecs::QueryState<epix::ecs::Item<const RowComponent&>> query;
    const epix::ecs::Entity* current_target = nullptr;
    std::vector<std::uint32_t>& observed;
    unsigned& prepare_count;

    QueryNode(epix::ecs::World& world,
              const epix::ecs::Entity* target_ptr,
              std::vector<std::uint32_t>& observed_out,
              unsigned& prep_out)
        : query(epix::ecs::QueryState<epix::ecs::Item<const RowComponent&>>::create_uninit(world)),
          current_target(target_ptr),
          observed(observed_out),
          prepare_count(prep_out) {}

    void prepare(epix::ecs::World& world) override {
        ++prepare_count;
        query.update_archetypes(world);
    }

    std::expected<void, fg::NodeRunError> run(fg::GraphContext&, fg::RenderContext&, const epix::ecs::World& world) const override {
        if (current_target) {
            if (auto row = query.get_manual(world, *current_target)) {
                const auto& [comp] = *row;
                observed.push_back(comp.value);
            }
        }
        return {};
    }
};

struct HookControlState {
    unsigned prepare_calls                     = 0;
    unsigned run_calls                         = 0;
    std::optional<fg::NodeRunError> next_error = std::nullopt;
    bool throw_on_run                          = false;
    fg::FrameGraph* frozen_root_probe          = nullptr;
    fg::FrameGraph* frozen_child_probe         = nullptr;
    bool probe_in_prepare                      = false;
    bool probe_in_run                          = false;
    bool probe_verified                        = false;
};

void verify_frozen_mutations_rejected(fg::FrameGraph& root, fg::FrameGraph* child, epix::ecs::World& world) {
    int candidate_alive                  = 0;
    std::unique_ptr<fg::Node> candidate  = std::make_unique<TrackedNode>(9u, &candidate_alive);
    EXPECT_EQ(candidate_alive, 1);
    auto add_ptr = root.add_node(PassNode::Alpha, std::move(candidate));
    ASSERT_FALSE(add_ptr.has_value());
    EXPECT_TRUE(std::holds_alternative<fg::TopologyError::Frozen>(add_ptr.error().data));
    EXPECT_EQ(candidate_alive, 0);

    int frozen_tpl_constructed = 0;
    auto add_tpl               = root.add_node<TrackedNode>(PassNode::Alpha, 9u, &candidate_alive, &frozen_tpl_constructed);
    ASSERT_FALSE(add_tpl.has_value());
    EXPECT_TRUE(std::holds_alternative<fg::TopologyError::Frozen>(add_tpl.error().data));
    EXPECT_EQ(frozen_tpl_constructed, 0);
    EXPECT_EQ(candidate_alive, 0);

    auto rem_node = root.remove_node(PassNode::Tail);
    ASSERT_FALSE(rem_node.has_value());
    EXPECT_TRUE(std::holds_alternative<fg::TopologyError::Frozen>(rem_node.error().data));

    auto add_e = root.add_edge(PassNode::Tail, PassNode::Lead);
    ASSERT_FALSE(add_e.has_value());
    EXPECT_TRUE(std::holds_alternative<fg::TopologyError::Frozen>(add_e.error().data));

    auto rem_e = root.remove_edge(PassNode::Lead, PassNode::Tail);
    ASSERT_FALSE(rem_e.has_value());
    EXPECT_TRUE(std::holds_alternative<fg::TopologyError::Frozen>(rem_e.error().data));

    auto add_sub = root.add_sub_graph(SceneGraph::Shadows);
    ASSERT_FALSE(add_sub.has_value());
    EXPECT_TRUE(std::holds_alternative<fg::TopologyError::Frozen>(add_sub.error().data));

    auto rem_sub = root.remove_sub_graph(SceneGraph::MainView);
    ASSERT_FALSE(rem_sub.has_value());
    EXPECT_TRUE(std::holds_alternative<fg::TopologyError::Frozen>(rem_sub.error().data));

    if (child) {
        auto child_add = child->add_node<TrackedNode>(PassNode::Alpha);
        ASSERT_FALSE(child_add.has_value());
        EXPECT_TRUE(std::holds_alternative<fg::TopologyError::Frozen>(child_add.error().data));
    }

    auto reentrant = fg::detail::run_root(root, world);
    ASSERT_FALSE(reentrant.has_value());
    const auto* topo_err = std::get_if<fg::TopologyError>(&reentrant.error());
    ASSERT_NE(topo_err, nullptr);
    EXPECT_TRUE(std::holds_alternative<fg::TopologyError::Frozen>(topo_err->data));

    fg::FrameGraph other;
    const std::string_view ancestor_msg(fg::InvalidFrameGraphMove{}.what());
    try {
        root = std::move(other);
        FAIL() << "Expected fg::InvalidFrameGraphMove when assigning into frozen graph";
    } catch (const fg::InvalidFrameGraphMove& ex) {
        const std::exception& base = ex;
        ASSERT_NE(base.what(), nullptr);
        EXPECT_FALSE(std::string_view(base.what()).empty());
        EXPECT_NE(std::string_view(base.what()), ancestor_msg);
    }
    try {
        other = std::move(root);
        FAIL() << "Expected fg::InvalidFrameGraphMove when moving from frozen graph";
    } catch (const fg::InvalidFrameGraphMove& ex) {
        const std::exception& base = ex;
        ASSERT_NE(base.what(), nullptr);
        EXPECT_FALSE(std::string_view(base.what()).empty());
        EXPECT_NE(std::string_view(base.what()), ancestor_msg);
    }
    EXPECT_TRUE(root.contains_node(PassNode::Lead));
}

struct HookProbeNode final : fg::Node {
    HookControlState& state;
    explicit HookProbeNode(HookControlState& s) : state(s) {}

    void prepare(epix::ecs::World& world) override {
        ++state.prepare_calls;
        if (state.probe_in_prepare && state.frozen_root_probe) {
            state.probe_in_prepare = false;
            verify_frozen_mutations_rejected(*state.frozen_root_probe, state.frozen_child_probe, world);
            state.probe_verified = true;
        }
    }

    std::expected<void, fg::NodeRunError> run(fg::GraphContext&, fg::RenderContext&, const epix::ecs::World& world) const override {
        ++state.run_calls;
        if (state.probe_in_run && state.frozen_root_probe) {
            state.probe_in_run = false;
            verify_frozen_mutations_rejected(*state.frozen_root_probe, state.frozen_child_probe,
                                             const_cast<epix::ecs::World&>(world));
            state.probe_verified = true;
        }
        if (state.throw_on_run) {
            state.throw_on_run = false;
            throw std::runtime_error("boom");
        }
        if (state.next_error) {
            auto err = std::move(*state.next_error);
            state.next_error.reset();
            return std::unexpected(std::move(err));
        }
        return {};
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
static_assert(!std::default_initializable<fg::GraphContext>);
static_assert(!std::default_initializable<fg::RenderContext>);
static_assert(!std::copy_constructible<fg::GraphContext>);
static_assert(!std::copy_constructible<fg::RenderContext>);

static_assert(std::movable<fg::FrameGraph>);
static_assert(std::is_nothrow_default_constructible_v<fg::FrameGraph>);
static_assert(std::is_nothrow_move_constructible_v<fg::FrameGraph>);
static_assert(std::derived_from<fg::InvalidFrameGraphMove, std::exception>);
static_assert(!std::derived_from<fg::InvalidFrameGraphMove, std::logic_error>);
static_assert(std::is_nothrow_default_constructible_v<fg::InvalidFrameGraphMove>);
static_assert(std::is_nothrow_copy_constructible_v<fg::InvalidFrameGraphMove>);
static_assert(!std::constructible_from<fg::InvalidFrameGraphMove, const char*>);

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
static_assert(HasAdlToString<fg::detail::RunError>);

struct RequiredExposureConfig {
    int stops = 1;
};

struct OtherProbeResource {
    int tag = 0;
};

class CustomPluginErrorCategory final : public std::error_category {
   public:
    const char* name() const noexcept override { return "test.plugin"; }
    std::string message(int ev) const override {
        switch (ev) {
            case 1: return "pass disabled";
            case 2: return "cache stale";
            default: return "unknown plugin failure";
        }
    }
};

const std::error_category& plugin_error_category() noexcept {
    static const CustomPluginErrorCategory instance;
    return instance;
}

struct TypedFailureConfig {
    bool require_view     = false;
    bool require_resource = false;
    std::optional<std::pair<std::error_code, std::string>> custom_error = std::nullopt;
};

struct TypedFailureNode final : fg::Node {
    const TypedFailureConfig& config;
    unsigned& runs;
    std::vector<std::optional<epix::ecs::Entity>>* observed_views = nullptr;

    TypedFailureNode(const TypedFailureConfig& cfg,
                     unsigned& run_count,
                     std::vector<std::optional<epix::ecs::Entity>>* views_out = nullptr)
        : config(cfg), runs(run_count), observed_views(views_out) {}

    std::expected<void, fg::NodeRunError> run(fg::GraphContext& g, fg::RenderContext&, const epix::ecs::World& world) const override {
        if (observed_views) observed_views->push_back(g.view());
        ++runs;
        if (config.require_view && !g.view().has_value()) {
            return std::unexpected(fg::NodeRunError::MissingView{});
        }
        if (config.require_resource && !world.get_resource<RequiredExposureConfig>()) {
            return std::unexpected(
                fg::NodeRunError::MissingResource{epix::meta::type_id<RequiredExposureConfig>{}});
        }
        if (config.custom_error) {
            std::string owned_detail = config.custom_error->second;
            return std::unexpected(
                fg::NodeRunError::Custom{config.custom_error->first, std::move(owned_detail)});
        }
        return {};
    }
};

}  // namespace

TEST(frame_graph_retained, nested_subgraphs_local_resolution_and_subtree_removal) {
    int alive = 0;
    {
        fg::FrameGraph root;
        EXPECT_EQ(root.node_count(), 0u);
        EXPECT_EQ(root.sub_graph_count(), 0u);

        ASSERT_TRUE(root.add_node<TrackedNode>(PassNode::CameraDriver, 2u, &alive).has_value());
        ASSERT_TRUE(root.add_node<TrackedNode>(PassNode::Color, 1u, &alive).has_value());
        EXPECT_EQ(alive, 2);

        auto& view         = root.add_sub_graph(SceneGraph::MainView)->get();
        auto& view_post    = view.add_sub_graph(SceneGraph::PostProcess)->get();
        auto& preview      = root.add_sub_graph(SceneGraph::Preview)->get();
        auto& preview_post = preview.add_sub_graph(SceneGraph::PostProcess)->get();

        ASSERT_TRUE(view.add_node<TrackedNode>(PassNode::Color, 4u, &alive).has_value());
        ASSERT_TRUE(view_post.add_node<TrackedNode>(PassNode::Color, 8u, &alive).has_value());
        ASSERT_TRUE(view_post.add_node<ImmovableNode>(PassNode::Tonemap, 1u, &alive).has_value());
        ASSERT_TRUE(preview_post.add_node<TrackedNode>(PassNode::Color, 2u, &alive).has_value());
        EXPECT_EQ(alive, 6);

        // GraphLabel lookup is direct-parent local only: no descendant search, sibling lookup, or root fallback.
        EXPECT_FALSE(root.get_sub_graph(SceneGraph::PostProcess).has_value());
        EXPECT_FALSE(view.get_sub_graph(SceneGraph::Preview).has_value());
        EXPECT_FALSE(view_post.get_sub_graph(SceneGraph::MainView).has_value());

        const fg::FrameGraph& const_view = view;
        auto found_view_post             = const_view.get_sub_graph(SceneGraph::PostProcess);
        ASSERT_TRUE(found_view_post.has_value());
        EXPECT_EQ(&found_view_post->get(), &view_post);
        EXPECT_NE(&found_view_post->get(), &preview_post);

        // NodeLabel uniqueness is local to each FrameGraph.
        EXPECT_TRUE(root.contains_node(PassNode::Color));
        EXPECT_TRUE(view.contains_node(PassNode::Color));
        EXPECT_TRUE(view_post.contains_node(PassNode::Color));
        EXPECT_TRUE(preview_post.contains_node(PassNode::Color));
        EXPECT_FALSE(preview.contains_node(PassNode::Color));

        // Duplicate subgraph does not clobber existing child or grandchild.
        auto dup_sub = root.add_sub_graph(SceneGraph::MainView);
        ASSERT_FALSE(dup_sub.has_value());
        EXPECT_TRUE(std::holds_alternative<fg::TopologyError::DuplicateSubGraph>(dup_sub.error().data));
        EXPECT_TRUE(view.contains_sub_graph(SceneGraph::PostProcess));
        EXPECT_EQ(alive, 6);

        // Duplicate template node keeps existing node (short-circuits before constructing candidate).
        int dup_constructed = 0;
        auto dup_node       = view_post.add_node<TrackedNode>(PassNode::Color, 16u, &alive, &dup_constructed);
        ASSERT_FALSE(dup_node.has_value());
        EXPECT_TRUE(std::holds_alternative<fg::TopologyError::DuplicateNode>(dup_node.error().data));
        EXPECT_EQ(dup_constructed, 0);
        EXPECT_EQ(alive, 6);

        // Explicit unique_ptr overload destroys rejected candidate immediately without replacing existing node.
        int candidate_alive                = 0;
        int candidate_constructed          = 0;
        std::unique_ptr<fg::Node> rejected = std::make_unique<TrackedNode>(16u, &candidate_alive, &candidate_constructed);
        EXPECT_EQ(candidate_constructed, 1);
        EXPECT_EQ(candidate_alive, 1);
        auto dup_ptr = view_post.add_node(PassNode::Color, std::move(rejected));
        ASSERT_FALSE(dup_ptr.has_value());
        EXPECT_TRUE(std::holds_alternative<fg::TopologyError::DuplicateNode>(dup_ptr.error().data));
        EXPECT_EQ(candidate_constructed, 1);
        EXPECT_EQ(candidate_alive, 0);
        EXPECT_EQ(alive, 6);

        // Null unique_ptr is rejected cleanly without mutating the graph.
        auto null_node = root.add_node(PassNode::Alpha, std::unique_ptr<fg::Node>{});
        ASSERT_FALSE(null_node.has_value());
        EXPECT_TRUE(std::holds_alternative<fg::TopologyError::NullNode>(null_node.error().data));
        EXPECT_FALSE(root.contains_node(PassNode::Alpha));

        // Removing MainView destroys its subtree (view + view_post) while Preview -> PostProcess remains usable.
        ASSERT_TRUE(root.remove_sub_graph(SceneGraph::MainView).has_value());
        EXPECT_FALSE(root.contains_sub_graph(SceneGraph::MainView));
        EXPECT_EQ(root.sub_graph_count(), 1u);
        EXPECT_EQ(alive, 3);  // root(2) + preview_post(1)

        ASSERT_TRUE(preview.contains_sub_graph(SceneGraph::PostProcess));
        EXPECT_TRUE(preview_post.contains_node(PassNode::Color));
        ASSERT_TRUE(preview_post.add_node<TrackedNode>(PassNode::Tonemap, 1u, &alive).has_value());
        EXPECT_EQ(alive, 4);

        auto missing_sub = preview.remove_sub_graph(SceneGraph::MainView);
        ASSERT_FALSE(missing_sub.has_value());
        EXPECT_TRUE(std::holds_alternative<fg::TopologyError::MissingSubGraph>(missing_sub.error().data));
    }
    EXPECT_EQ(alive, 0);
}

TEST(frame_graph_retained, edge_editing_node_removal_and_replacement) {
    int alive = 0;
    {
        fg::FrameGraph graph;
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

        // Removing a node destroys its owned instance and strips only incident edges.
        ASSERT_TRUE(graph.remove_node(PassNode::Color).has_value());
        EXPECT_EQ(alive, 3);
        EXPECT_FALSE(graph.contains_node(PassNode::Color));
        EXPECT_FALSE(graph.contains_edge(PassNode::Lead, PassNode::Color));
        EXPECT_FALSE(graph.contains_edge(PassNode::Color, PassNode::Alpha));
        EXPECT_TRUE(graph.contains_edge(PassNode::Lead, PassNode::Tail));
        EXPECT_EQ(graph.edge_count(), 1u);

        auto miss_node = graph.remove_node(PassNode::Color);
        ASSERT_FALSE(miss_node.has_value());
        EXPECT_TRUE(std::holds_alternative<fg::TopologyError::MissingNode>(miss_node.error().data));

        // Re-adding a replacement node does not implicitly restore removed edges.
        ASSERT_TRUE(graph.add_node<ImmovableNode>(PassNode::Color, 1u, &alive).has_value());
        EXPECT_EQ(alive, 4);
        EXPECT_FALSE(graph.contains_edge(PassNode::Lead, PassNode::Color));
        ASSERT_TRUE(graph.add_edge(PassNode::Lead, PassNode::Color).has_value());
        ASSERT_TRUE(graph.add_edge(PassNode::Color, PassNode::Alpha).has_value());
        EXPECT_EQ(graph.edge_count(), 3u);
    }
    EXPECT_EQ(alive, 0);
}

TEST(frame_graph_retained, grandchild_cycle_blocks_root_recovery_and_preserves_untouched_sibling) {
    fg::FrameGraph root;
    ASSERT_TRUE(root.add_node<TrackedNode>(PassNode::CameraDriver).has_value());

    auto& view         = root.add_sub_graph(SceneGraph::MainView)->get();
    auto& view_post    = view.add_sub_graph(SceneGraph::PostProcess)->get();
    auto& preview      = root.add_sub_graph(SceneGraph::Preview)->get();
    auto& preview_post = preview.add_sub_graph(SceneGraph::PostProcess)->get();

    // MainView/PostProcess registered as [Lead, Color, Alpha, Depth, Tail].
    ASSERT_TRUE(view_post.add_node<TrackedNode>(PassNode::Lead).has_value());
    ASSERT_TRUE(view_post.add_node<TrackedNode>(PassNode::Color).has_value());
    ASSERT_TRUE(view_post.add_node<TrackedNode>(PassNode::Alpha).has_value());
    ASSERT_TRUE(view_post.add_node<TrackedNode>(PassNode::Depth).has_value());
    ASSERT_TRUE(view_post.add_node<TrackedNode>(PassNode::Tail).has_value());
    ASSERT_TRUE(view_post.add_edge(PassNode::Lead, PassNode::Color).has_value());
    ASSERT_TRUE(view_post.add_edge(PassNode::Color, PassNode::Alpha).has_value());
    ASSERT_TRUE(view_post.add_edge(PassNode::Alpha, PassNode::Depth).has_value());
    ASSERT_TRUE(view_post.add_edge(PassNode::Color, PassNode::Tail).has_value());

    // Untouched sibling Preview/PostProcess registered as [Color, Alpha] with Alpha -> Color.
    ASSERT_TRUE(preview_post.add_node<TrackedNode>(PassNode::Color).has_value());
    ASSERT_TRUE(preview_post.add_node<TrackedNode>(PassNode::Alpha).has_value());
    ASSERT_TRUE(preview_post.add_edge(PassNode::Alpha, PassNode::Color).has_value());

    ASSERT_TRUE(root.validate_topology().has_value());
    auto preview_order = preview_post.topological_order();
    ASSERT_TRUE(preview_order.has_value());
    EXPECT_EQ((std::vector<fg::NodeLabel>(preview_order->begin(), preview_order->end())),
              (std::vector<fg::NodeLabel>{PassNode::Alpha, PassNode::Color}));
    const fg::NodeLabel* stable_preview_ptr = preview_order->data();

    // Introduce a cycle inside grandchild MainView/PostProcess: Color -> Alpha -> Depth -> Color.
    ASSERT_TRUE(view_post.add_edge(PassNode::Depth, PassNode::Color).has_value());

    auto root_err = root.validate_topology();
    ASSERT_FALSE(root_err.has_value());
    const auto* root_cycle = std::get_if<fg::TopologyError::Cycle>(&root_err.error().data);
    ASSERT_NE(root_cycle, nullptr);
    EXPECT_EQ(root_cycle->graph_path, (std::vector<fg::GraphLabel>{SceneGraph::MainView, SceneGraph::PostProcess}));
    EXPECT_EQ(root_cycle->path,
              (std::vector<fg::NodeLabel>{PassNode::Color, PassNode::Alpha, PassNode::Depth, PassNode::Color}));
    const std::string root_cycle_text = to_string(root_err.error());
    EXPECT_FALSE(root_cycle_text.empty());
    EXPECT_NE(root_cycle_text.find(fg::GraphLabel(SceneGraph::MainView).to_string()), std::string::npos);
    EXPECT_NE(root_cycle_text.find(fg::NodeLabel(PassNode::Color).to_string()), std::string::npos);

    // Validating from MainView reports path relative to MainView.
    auto view_err = view.validate_topology();
    ASSERT_FALSE(view_err.has_value());
    const auto* view_cycle = std::get_if<fg::TopologyError::Cycle>(&view_err.error().data);
    ASSERT_NE(view_cycle, nullptr);
    EXPECT_EQ(view_cycle->graph_path, (std::vector<fg::GraphLabel>{SceneGraph::PostProcess}));

    // root.topological_order() also rejects while grandchild cycle exists; preserved error remains until repaired.
    auto repeat_root = root.topological_order();
    ASSERT_FALSE(repeat_root.has_value());
    EXPECT_EQ(repeat_root.error(), root_err.error());

    // Untouched sibling remains valid and borrows the exact same cached buffer (zero re-sorting).
    auto sibling_during_err = preview_post.topological_order();
    ASSERT_TRUE(sibling_during_err.has_value());
    EXPECT_EQ(sibling_during_err->data(), stable_preview_ptr);

    // Repair grandchild cycle; root validates and sibling buffer stays untouched.
    ASSERT_TRUE(view_post.remove_edge(PassNode::Depth, PassNode::Color).has_value());
    ASSERT_TRUE(root.validate_topology().has_value());

    auto repaired_order = view_post.topological_order();
    ASSERT_TRUE(repaired_order.has_value());
    EXPECT_EQ((std::vector<fg::NodeLabel>(repaired_order->begin(), repaired_order->end())),
              (std::vector<fg::NodeLabel>{PassNode::Lead, PassNode::Color, PassNode::Alpha, PassNode::Depth,
                                          PassNode::Tail}));

    auto sibling_after_fix = preview_post.topological_order();
    ASSERT_TRUE(sibling_after_fix.has_value());
    EXPECT_EQ(sibling_after_fix->data(), stable_preview_ptr);

    // Self-loop and ancestor precedence: root cycle reports first, repairing root exposes preserved grandchild self-loop.
    ASSERT_TRUE(view_post.add_edge(PassNode::Tail, PassNode::Tail).has_value());
    auto dup_self = view_post.add_edge(PassNode::Tail, PassNode::Tail);
    ASSERT_FALSE(dup_self.has_value());
    EXPECT_TRUE(std::holds_alternative<fg::TopologyError::DuplicateEdge>(dup_self.error().data));

    ASSERT_TRUE(root.add_node<TrackedNode>(PassNode::Shadows).has_value());
    ASSERT_TRUE(root.add_edge(PassNode::CameraDriver, PassNode::Shadows).has_value());
    ASSERT_TRUE(root.add_edge(PassNode::Shadows, PassNode::CameraDriver).has_value());

    auto both_err = root.validate_topology();
    ASSERT_FALSE(both_err.has_value());
    const auto* both_cycle = std::get_if<fg::TopologyError::Cycle>(&both_err.error().data);
    ASSERT_NE(both_cycle, nullptr);
    EXPECT_TRUE(both_cycle->graph_path.empty());
    EXPECT_EQ(both_cycle->path,
              (std::vector<fg::NodeLabel>{PassNode::CameraDriver, PassNode::Shadows, PassNode::CameraDriver}));

    ASSERT_TRUE(root.remove_node(PassNode::Shadows).has_value());
    auto self_err = root.validate_topology();
    ASSERT_FALSE(self_err.has_value());
    const auto* self_cycle = std::get_if<fg::TopologyError::Cycle>(&self_err.error().data);
    ASSERT_NE(self_cycle, nullptr);
    EXPECT_EQ(self_cycle->graph_path, (std::vector<fg::GraphLabel>{SceneGraph::MainView, SceneGraph::PostProcess}));
    EXPECT_EQ(self_cycle->path, (std::vector<fg::NodeLabel>{PassNode::Tail, PassNode::Tail}));

    ASSERT_TRUE(view_post.remove_node(PassNode::Tail).has_value());
    ASSERT_TRUE(root.validate_topology().has_value());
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

            EXPECT_TRUE(view.validate_topology().has_value());
            auto empty_order = view.topological_order();
            ASSERT_TRUE(empty_order.has_value());
            EXPECT_TRUE(empty_order->empty());

            EXPECT_TRUE(root.validate_topology().has_value());
            auto root_order = root.topological_order();
            ASSERT_TRUE(root_order.has_value());
            EXPECT_EQ((std::vector<fg::NodeLabel>(root_order->begin(), root_order->end())),
                      (std::vector<fg::NodeLabel>{PassNode::CameraDriver}));

            // Detached graph retains ownership of its nodes, dirty cycle error, and nested children.
            auto detached_err = detached.validate_topology();
            ASSERT_FALSE(detached_err.has_value());
            EXPECT_TRUE(std::holds_alternative<fg::TopologyError::Cycle>(detached_err.error().data));
            ASSERT_TRUE(detached.remove_edge(PassNode::Tail, PassNode::Lead).has_value());
            auto detached_order = detached.topological_order();
            ASSERT_TRUE(detached_order.has_value());
            EXPECT_EQ((std::vector<fg::NodeLabel>(detached_order->begin(), detached_order->end())),
                      (std::vector<fg::NodeLabel>{PassNode::Lead, PassNode::Tail}));
            auto detached_post = detached.get_sub_graph(SceneGraph::PostProcess);
            ASSERT_TRUE(detached_post.has_value());
            EXPECT_TRUE(detached_post->get().contains_node(PassNode::Tonemap));

            // Re-populating the moved-from child lazily allocates fresh state; self-move assignment is safe.
            ASSERT_TRUE(view.add_node<TrackedNode>(PassNode::Alpha, 5u, &alive).has_value());
            EXPECT_EQ(alive, 5);
            fg::FrameGraph* self_alias = &view;
            view                       = std::move(*self_alias);
            EXPECT_TRUE(view.contains_node(PassNode::Alpha));
            auto repop_order = view.topological_order();
            ASSERT_TRUE(repop_order.has_value());
            EXPECT_EQ((std::vector<fg::NodeLabel>(repop_order->begin(), repop_order->end())),
                      (std::vector<fg::NodeLabel>{PassNode::Alpha}));

            ASSERT_TRUE(root.remove_sub_graph(SceneGraph::MainView).has_value());
            EXPECT_EQ(alive, 4);
        }

        // Detached subtree destroyed; only root's CameraDriver remains.
        EXPECT_EQ(alive, 1);
    }
    EXPECT_EQ(alive, 0);
}

TEST(frame_graph_retained, move_assignment_handles_ancestor_descendant_overlap) {
    // 1. Forbidden ancestor -> descendant move-assign throws InvalidFrameGraphMove (direct std::exception subclass)
    //    with strong exception guarantee (neither tree mutated, zero ownership cycle/leak).
    {
        int alive = 0;
        {
            fg::FrameGraph root;
            ASSERT_TRUE(root.add_node<TrackedNode>(PassNode::CameraDriver, 1u, &alive).has_value());
            auto& view = root.add_sub_graph(SceneGraph::MainView)->get();
            ASSERT_TRUE(view.add_node<TrackedNode>(PassNode::Lead, 2u, &alive).has_value());
            auto& post = view.add_sub_graph(SceneGraph::PostProcess)->get();
            ASSERT_TRUE(post.add_node<TrackedNode>(PassNode::Tonemap, 3u, &alive).has_value());
            EXPECT_EQ(alive, 3);

            try {
                view = std::move(root);
                FAIL() << "Expected fg::InvalidFrameGraphMove when moving ancestor root into child view";
            } catch (const fg::InvalidFrameGraphMove& ex) {
                const std::exception& base = ex;
                ASSERT_NE(base.what(), nullptr);
                EXPECT_FALSE(std::string_view(base.what()).empty());
            }
            EXPECT_EQ(alive, 3);
            EXPECT_TRUE(root.contains_node(PassNode::CameraDriver));
            EXPECT_TRUE(view.contains_node(PassNode::Lead));
            EXPECT_TRUE(post.contains_node(PassNode::Tonemap));
            EXPECT_TRUE(root.validate_topology().has_value());

            EXPECT_THROW(post = std::move(root), fg::InvalidFrameGraphMove);
            EXPECT_EQ(alive, 3);
            EXPECT_TRUE(root.contains_node(PassNode::CameraDriver));
            EXPECT_TRUE(view.contains_node(PassNode::Lead));
            EXPECT_TRUE(post.contains_node(PassNode::Tonemap));
            EXPECT_TRUE(root.validate_topology().has_value());

            // Even if the in-tree child slot has already been moved-from (impl_ == nullptr),
            // parent still owns that child object address and rejects ancestor -> child move assignment.
            fg::FrameGraph detached_view(std::move(view));
            EXPECT_EQ(alive, 3);
            EXPECT_THROW(view = std::move(root), fg::InvalidFrameGraphMove);
            EXPECT_EQ(alive, 3);
            EXPECT_TRUE(root.contains_node(PassNode::CameraDriver));
            EXPECT_EQ(view.node_count(), 0u);
            EXPECT_TRUE(detached_view.contains_node(PassNode::Lead));
            EXPECT_TRUE(root.validate_topology().has_value());
        }
        EXPECT_EQ(alive, 0);
    }

    // 2. Safe promotion of direct child into root (root = std::move(view)):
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

            auto order = root.topological_order();
            ASSERT_TRUE(order.has_value());
            EXPECT_EQ((std::vector<fg::NodeLabel>(order->begin(), order->end())),
                      (std::vector<fg::NodeLabel>{PassNode::Lead, PassNode::Tail}));
        }
        EXPECT_EQ(alive, 0);
    }

    // 3. Safe promotion of deeper grandchild into root (root = std::move(post)):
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

            auto order = root.topological_order();
            ASSERT_TRUE(order.has_value());
            EXPECT_EQ((std::vector<fg::NodeLabel>(order->begin(), order->end())),
                      (std::vector<fg::NodeLabel>{PassNode::Color, PassNode::Tonemap}));
        }
        EXPECT_EQ(alive, 0);
    }
}

TEST(frame_graph_retained, single_root_two_frame_schedule_prepare_and_topological_run) {
    struct TwoFrames final : epix::app::AppRunner {
        unsigned left = 2;
        bool step(epix::app::App& main) override {
            main.update();
            auto& sub = main.sub_app_mut(epix::render::Render);
            sub.extract(main);
            sub.update();
            return --left != 0;
        }
        void exit(epix::app::App& main) override {
            main.run_schedules(epix::app::PreExit, epix::app::Exit, epix::app::PostExit);
        }
    };

    unsigned count                                                 = 0;
    unsigned tail_count                                            = 0;
    unsigned child_prepare_count                                   = 0;
    unsigned child_run_count                                       = 0;
    unsigned query_prepare_count                                   = 0;
    unsigned run_root_calls                                        = 0;
    unsigned host_frame_index                                      = 0;
    epix::ecs::Entity query_target{};
    std::vector<fg::NodeLabel> trace;
    std::vector<std::optional<epix::ecs::Entity>> seen_views;
    std::vector<std::uint32_t> query_values;

    auto main = epix::app::App::create();
    main.add_sub_app(epix::render::Render);
    auto& target = main.sub_app_mut(epix::render::Render);
    target.add_schedule(epix::render::RenderT::render_schedule());
    target.schedule_order().insert_begin(epix::render::Render);
    target.world_mut().init_resource<fg::FrameGraph>();

    // Spawn frame-1 baseline archetype entity now; spawn a distinct late archetype before frame 2 in Render::Create.
    query_target = target.world_mut().spawn(RowComponent{42u}).id();

    target.add_systems(epix::render::Render,
                       epix::ecs::into([&](epix::ecs::World& world) {
                           ++host_frame_index;
                           if (host_frame_index == 2) {
                               query_target = world.spawn(RowComponent{77u}, LateArchetypeTag{}).id();
                           }
                       }).in_set(epix::render::RenderSystems::Create));

    target.add_systems(epix::render::Render,
                       epix::ecs::into([&](epix::ecs::World& world) {
                           bool ran = false;
                           auto scoped = world.resource_scope(
                               [&](fg::FrameGraph& graph, epix::ecs::World& w) {
                                   ran = true;
                                   ++run_root_calls;
                                   auto res = fg::detail::run_root(graph, w);
                                   EXPECT_TRUE(res.has_value());
                               });
                           EXPECT_TRUE(scoped.has_value());
                           EXPECT_TRUE(ran);
                       }).in_set(epix::render::RenderSystems::Declare));

    auto& root = target.world_mut().resource_mut<fg::FrameGraph>();
    // Register Lead first, Tail second, QueryConsumer third; force Tail -> Lead so topological execution differs.
    ASSERT_TRUE(root.add_node<CountNode>(PassNode::Lead, count, PassNode::Lead, &trace, &seen_views).has_value());
    ASSERT_TRUE(root.add_node<CountNode>(PassNode::Tail, tail_count, PassNode::Tail, &trace).has_value());
    ASSERT_TRUE(root.add_edge(PassNode::Tail, PassNode::Lead).has_value());
    ASSERT_TRUE(root.add_node<QueryNode>(PassNode::QueryConsumer, target.world_mut(), &query_target, query_values,
                                         query_prepare_count)
                    .has_value());

    // Child subgraph nodes prepare after structural changes, but do not run during root-only traversal.
    auto& child = root.add_sub_graph(SceneGraph::MainView)->get();
    ASSERT_TRUE(child.add_node<CountNode>(PassNode::Probe, child_run_count, PassNode::Probe, nullptr, nullptr,
                                          &child_prepare_count)
                    .has_value());

    main.set_runner(std::make_unique<TwoFrames>());
    main.run();

    EXPECT_EQ(run_root_calls, 2u);
    EXPECT_EQ(count, 2u);
    EXPECT_EQ(tail_count, 2u);
    EXPECT_EQ(trace,
              (std::vector<fg::NodeLabel>{PassNode::Tail, PassNode::Lead, PassNode::Tail, PassNode::Lead}));
    EXPECT_EQ(seen_views, (std::vector<std::optional<epix::ecs::Entity>>{std::nullopt, std::nullopt}));
    EXPECT_EQ(child_prepare_count, 2u);
    EXPECT_EQ(child_run_count, 0u);
    EXPECT_EQ(query_prepare_count, 2u);
    EXPECT_EQ(query_values, (std::vector<std::uint32_t>{42u, 77u}));
}

TEST(frame_graph_retained, invalid_topology_node_failure_frozen_rejection_and_exception_recovery) {
    epix::ecs::World world;
    fg::FrameGraph root;

    HookControlState lead_state;
    HookControlState tail_state;
    unsigned child_prepares = 0;
    unsigned child_runs     = 0;

    ASSERT_TRUE(root.add_node<HookProbeNode>(PassNode::Lead, lead_state).has_value());
    ASSERT_TRUE(root.add_node<HookProbeNode>(PassNode::Tail, tail_state).has_value());
    ASSERT_TRUE(root.add_edge(PassNode::Lead, PassNode::Tail).has_value());

    auto& child = root.add_sub_graph(SceneGraph::MainView)->get();
    ASSERT_TRUE(child.add_node<CountNode>(PassNode::Color, child_runs, PassNode::Color, nullptr, nullptr, &child_prepares)
                    .has_value());
    ASSERT_TRUE(child.add_node<TrackedNode>(PassNode::Depth).has_value());

    // Empty graph runs cleanly too.
    fg::FrameGraph empty_graph;
    EXPECT_TRUE(fg::detail::run_root(empty_graph, world).has_value());

    // 1. Healthy baseline frame.
    ASSERT_TRUE(fg::detail::run_root(root, world).has_value());
    EXPECT_EQ(lead_state.prepare_calls, 1u);
    EXPECT_EQ(lead_state.run_calls, 1u);
    EXPECT_EQ(tail_state.prepare_calls, 1u);
    EXPECT_EQ(tail_state.run_calls, 1u);
    EXPECT_EQ(child_prepares, 1u);
    EXPECT_EQ(child_runs, 0u);

    // 2. Root cycle blocks prepare/run completely (never falls back to stale cache).
    ASSERT_TRUE(root.add_edge(PassNode::Tail, PassNode::Lead).has_value());
    for (int attempt = 0; attempt < 2; ++attempt) {
        auto cyc = fg::detail::run_root(root, world);
        ASSERT_FALSE(cyc.has_value());
        const auto* topo = std::get_if<fg::TopologyError>(&cyc.error());
        ASSERT_NE(topo, nullptr);
        EXPECT_TRUE(std::holds_alternative<fg::TopologyError::Cycle>(topo->data));
    }
    EXPECT_EQ(lead_state.prepare_calls, 1u);
    EXPECT_EQ(lead_state.run_calls, 1u);
    EXPECT_EQ(tail_state.prepare_calls, 1u);
    EXPECT_EQ(tail_state.run_calls, 1u);
    EXPECT_EQ(child_prepares, 1u);

    ASSERT_TRUE(root.remove_edge(PassNode::Tail, PassNode::Lead).has_value());

    // 3. Descendant cycle also prevents root prepare/run.
    ASSERT_TRUE(child.add_edge(PassNode::Color, PassNode::Depth).has_value());
    ASSERT_TRUE(child.add_edge(PassNode::Depth, PassNode::Color).has_value());
    auto sub_cyc = fg::detail::run_root(root, world);
    ASSERT_FALSE(sub_cyc.has_value());
    const auto* sub_topo = std::get_if<fg::TopologyError>(&sub_cyc.error());
    ASSERT_NE(sub_topo, nullptr);
    const auto* sub_cycle_info = std::get_if<fg::TopologyError::Cycle>(&sub_topo->data);
    ASSERT_NE(sub_cycle_info, nullptr);
    EXPECT_EQ(sub_cycle_info->graph_path, (std::vector<fg::GraphLabel>{SceneGraph::MainView}));
    const std::string sub_cyc_text = to_string(sub_cyc.error());
    EXPECT_NE(sub_cyc_text.find(fg::GraphLabel(SceneGraph::MainView).to_string()), std::string::npos);
    EXPECT_NE(sub_cyc_text.find(fg::NodeLabel(PassNode::Color).to_string()), std::string::npos);
    EXPECT_EQ(lead_state.prepare_calls, 1u);
    EXPECT_EQ(lead_state.run_calls, 1u);

    ASSERT_TRUE(child.remove_edge(PassNode::Depth, PassNode::Color).has_value());
    ASSERT_TRUE(fg::detail::run_root(root, world).has_value());
    EXPECT_EQ(lead_state.prepare_calls, 2u);
    EXPECT_EQ(lead_state.run_calls, 2u);
    EXPECT_EQ(tail_state.prepare_calls, 2u);
    EXPECT_EQ(tail_state.run_calls, 2u);

    // 4. Synchronous NodeRunError attributes failing NodeLabel, halts downstream nodes, and unfreezes cleanly for edits/next frame.
    lead_state.next_error = fg::NodeRunError::MissingView{};
    auto run_err          = fg::detail::run_root(root, world);
    ASSERT_FALSE(run_err.has_value());
    const auto* failed = std::get_if<fg::detail::NodeFailed>(&run_err.error());
    ASSERT_NE(failed, nullptr);
    EXPECT_EQ(failed->node, fg::NodeLabel(PassNode::Lead));
    EXPECT_EQ(failed->cause, (fg::NodeRunError{fg::NodeRunError::MissingView{}}));
    EXPECT_TRUE(std::holds_alternative<fg::NodeRunError::MissingView>(failed->cause.data));
    const std::string failed_text = to_string(run_err.error());
    EXPECT_NE(failed_text.find(fg::NodeLabel(PassNode::Lead).to_string()), std::string::npos);
    EXPECT_NE(failed_text.find(to_string(failed->cause)), std::string::npos);
    EXPECT_EQ(lead_state.prepare_calls, 3u);
    EXPECT_EQ(lead_state.run_calls, 3u);
    EXPECT_EQ(tail_state.prepare_calls, 3u);
    EXPECT_EQ(tail_state.run_calls, 2u);  // Tail skipped after Lead error

    ASSERT_TRUE(fg::detail::run_root(root, world).has_value());
    EXPECT_EQ(tail_state.run_calls, 3u);

    // 5. Frozen state inside prepare() and run() rejects topology mutations, move-assignment, and re-entrant run_root.
    lead_state.frozen_root_probe  = &root;
    lead_state.frozen_child_probe = &child;
    lead_state.probe_in_prepare   = true;
    lead_state.probe_verified     = false;
    ASSERT_TRUE(fg::detail::run_root(root, world).has_value());
    EXPECT_TRUE(lead_state.probe_verified);

    lead_state.probe_in_run   = true;
    lead_state.probe_verified = false;
    ASSERT_TRUE(fg::detail::run_root(root, world).has_value());
    EXPECT_TRUE(lead_state.probe_verified);

    // 6. Exception unwinding from run() still unfreezes the entire tree cleanly.
    const unsigned tail_runs_before_throw = tail_state.run_calls;
    lead_state.throw_on_run               = true;
    EXPECT_THROW((void)fg::detail::run_root(root, world), std::runtime_error);
    EXPECT_EQ(tail_state.run_calls, tail_runs_before_throw);

    ASSERT_TRUE(child.add_node<TrackedNode>(PassNode::Alpha).has_value());
    ASSERT_TRUE(child.remove_node(PassNode::Alpha).has_value());
    ASSERT_TRUE(fg::detail::run_root(root, world).has_value());
    EXPECT_EQ(tail_state.run_calls, tail_runs_before_throw + 1u);
}

TEST(frame_graph_retained, node_run_error_typed_causes_attribution_and_display) {
    epix::ecs::World world;
    fg::FrameGraph graph;

    TypedFailureConfig lead_cfg;
    TypedFailureConfig tail_cfg;
    unsigned lead_runs = 0;
    unsigned tail_runs = 0;
    std::vector<std::optional<epix::ecs::Entity>> lead_views;
    std::vector<std::optional<epix::ecs::Entity>> tail_views;

    ASSERT_TRUE(graph.add_node<TypedFailureNode>(PassNode::Lead, lead_cfg, lead_runs, &lead_views).has_value());
    ASSERT_TRUE(graph.add_node<TypedFailureNode>(PassNode::Tail, tail_cfg, tail_runs, &tail_views).has_value());
    ASSERT_TRUE(graph.add_edge(PassNode::Lead, PassNode::Tail).has_value());

    // Viewless root execution is valid and must not fail automatically.
    ASSERT_TRUE(fg::detail::run_root(graph, world).has_value());
    EXPECT_EQ(lead_runs, 1u);
    EXPECT_EQ(tail_runs, 1u);
    EXPECT_EQ(lead_views, (std::vector<std::optional<epix::ecs::Entity>>{std::nullopt}));
    EXPECT_EQ(tail_views, (std::vector<std::optional<epix::ecs::Entity>>{std::nullopt}));

    // Identical MissingView failure on Lead vs Tail stays distinguishable via runner node attribution.
    lead_cfg.require_view = true;
    auto lead_mv          = fg::detail::run_root(graph, world);
    ASSERT_FALSE(lead_mv.has_value());
    const auto* lead_mv_fail = std::get_if<fg::detail::NodeFailed>(&lead_mv.error());
    ASSERT_NE(lead_mv_fail, nullptr);
    EXPECT_EQ(lead_mv_fail->node, fg::NodeLabel(PassNode::Lead));
    EXPECT_TRUE(std::holds_alternative<fg::NodeRunError::MissingView>(lead_mv_fail->cause.data));
    EXPECT_EQ(lead_runs, 2u);
    EXPECT_EQ(tail_runs, 1u);  // Tail skipped when Lead fails

    lead_cfg.require_view = false;
    tail_cfg.require_view = true;
    auto tail_mv          = fg::detail::run_root(graph, world);
    ASSERT_FALSE(tail_mv.has_value());
    const auto* tail_mv_fail = std::get_if<fg::detail::NodeFailed>(&tail_mv.error());
    ASSERT_NE(tail_mv_fail, nullptr);
    EXPECT_EQ(tail_mv_fail->node, fg::NodeLabel(PassNode::Tail));
    EXPECT_EQ(lead_runs, 3u);
    EXPECT_EQ(tail_runs, 2u);

    EXPECT_EQ(lead_mv_fail->cause, tail_mv_fail->cause);
    EXPECT_NE(lead_mv_fail->node, tail_mv_fail->node);
    EXPECT_NE(lead_mv.error(), tail_mv.error());
    const std::string lead_mv_text = to_string(lead_mv.error());
    const std::string tail_mv_text = to_string(tail_mv.error());
    EXPECT_NE(lead_mv_text, tail_mv_text);
    EXPECT_NE(lead_mv_text.find(fg::NodeLabel(PassNode::Lead).to_string()), std::string::npos);
    EXPECT_NE(lead_mv_text.find(to_string(lead_mv_fail->cause)), std::string::npos);
    EXPECT_NE(tail_mv_text.find(fg::NodeLabel(PassNode::Tail).to_string()), std::string::npos);
    EXPECT_NE(tail_mv_text.find(to_string(tail_mv_fail->cause)), std::string::npos);

    tail_cfg.require_view = false;
    ASSERT_TRUE(fg::detail::run_root(graph, world).has_value());
    EXPECT_EQ(lead_runs, 4u);
    EXPECT_EQ(tail_runs, 3u);

    // MissingResource preserves exact resource type identity and recovers once inserted.
    world.insert_resource(OtherProbeResource{7});
    lead_cfg.require_resource = true;
    auto miss_res             = fg::detail::run_root(graph, world);
    ASSERT_FALSE(miss_res.has_value());
    const auto* miss_res_fail = std::get_if<fg::detail::NodeFailed>(&miss_res.error());
    ASSERT_NE(miss_res_fail, nullptr);
    EXPECT_EQ(miss_res_fail->node, fg::NodeLabel(PassNode::Lead));
    const auto* missing_res_cause = std::get_if<fg::NodeRunError::MissingResource>(&miss_res_fail->cause.data);
    ASSERT_NE(missing_res_cause, nullptr);
    EXPECT_EQ(missing_res_cause->resource, epix::meta::type_index{epix::meta::type_id<RequiredExposureConfig>{}});
    EXPECT_NE(missing_res_cause->resource, epix::meta::type_index{epix::meta::type_id<OtherProbeResource>{}});
    const std::string miss_res_text = to_string(miss_res.error());
    EXPECT_NE(miss_res_text.find(fg::NodeLabel(PassNode::Lead).to_string()), std::string::npos);
    EXPECT_NE(miss_res_text.find(epix::meta::type_id<RequiredExposureConfig>::short_name()), std::string::npos);

    world.insert_resource(RequiredExposureConfig{3});
    ASSERT_TRUE(fg::detail::run_root(graph, world).has_value());
    lead_cfg.require_resource = false;

    // Custom supports existing std::error_code directly and preserves owned detail + attribution across nodes.
    const std::error_code std_code = std::make_error_code(std::errc::invalid_argument);
    lead_cfg.custom_error          = std::pair{std_code, std::string("missing lut binding")};
    auto lead_custom_res           = fg::detail::run_root(graph, world);
    ASSERT_FALSE(lead_custom_res.has_value());
    const auto* lead_custom_fail = std::get_if<fg::detail::NodeFailed>(&lead_custom_res.error());
    ASSERT_NE(lead_custom_fail, nullptr);
    EXPECT_EQ(lead_custom_fail->node, fg::NodeLabel(PassNode::Lead));
    const auto* lead_custom_cause = std::get_if<fg::NodeRunError::Custom>(&lead_custom_fail->cause.data);
    ASSERT_NE(lead_custom_cause, nullptr);
    EXPECT_EQ(lead_custom_cause->code, std_code);
    EXPECT_EQ(lead_custom_cause->code.category(), std_code.category());
    EXPECT_EQ(lead_custom_cause->detail, "missing lut binding");

    lead_cfg.custom_error.reset();
    tail_cfg.custom_error = std::pair{std_code, std::string("missing lut binding")};
    auto tail_custom_res  = fg::detail::run_root(graph, world);
    ASSERT_FALSE(tail_custom_res.has_value());
    const auto* tail_custom_fail = std::get_if<fg::detail::NodeFailed>(&tail_custom_res.error());
    ASSERT_NE(tail_custom_fail, nullptr);
    EXPECT_EQ(tail_custom_fail->node, fg::NodeLabel(PassNode::Tail));
    EXPECT_EQ(lead_custom_fail->cause, tail_custom_fail->cause);
    EXPECT_NE(lead_custom_res.error(), tail_custom_res.error());
    const std::string lead_custom_text = to_string(lead_custom_res.error());
    const std::string tail_custom_text = to_string(tail_custom_res.error());
    EXPECT_NE(lead_custom_text, tail_custom_text);
    EXPECT_NE(lead_custom_text.find(fg::NodeLabel(PassNode::Lead).to_string()), std::string::npos);
    EXPECT_NE(lead_custom_text.find(std_code.category().name()), std::string::npos);
    EXPECT_NE(lead_custom_text.find("missing lut binding"), std::string::npos);
    EXPECT_NE(tail_custom_text.find(fg::NodeLabel(PassNode::Tail).to_string()), std::string::npos);
    EXPECT_NE(tail_custom_text.find("missing lut binding"), std::string::npos);

    // Custom callers branch on error_code (category + value) independently of human-readable detail.
    const std::error_code plugin_code_1(1, plugin_error_category());
    const std::error_code plugin_code_2(2, plugin_error_category());

    tail_cfg.custom_error = std::pair{plugin_code_1, std::string("camera-A exposure out of range")};
    auto same_code_a      = fg::detail::run_root(graph, world);
    tail_cfg.custom_error = std::pair{plugin_code_1, std::string("camera-B exposure out of range")};
    auto same_code_b      = fg::detail::run_root(graph, world);
    tail_cfg.custom_error = std::pair{plugin_code_2, std::string("camera-A exposure out of range")};
    auto diff_code        = fg::detail::run_root(graph, world);

    ASSERT_FALSE(same_code_a.has_value());
    ASSERT_FALSE(same_code_b.has_value());
    ASSERT_FALSE(diff_code.has_value());
    const auto* fail_a = std::get_if<fg::detail::NodeFailed>(&same_code_a.error());
    const auto* fail_b = std::get_if<fg::detail::NodeFailed>(&same_code_b.error());
    const auto* fail_c = std::get_if<fg::detail::NodeFailed>(&diff_code.error());
    ASSERT_NE(fail_a, nullptr);
    ASSERT_NE(fail_b, nullptr);
    ASSERT_NE(fail_c, nullptr);
    const auto* custom_a = std::get_if<fg::NodeRunError::Custom>(&fail_a->cause.data);
    const auto* custom_b = std::get_if<fg::NodeRunError::Custom>(&fail_b->cause.data);
    const auto* custom_c = std::get_if<fg::NodeRunError::Custom>(&fail_c->cause.data);
    ASSERT_NE(custom_a, nullptr);
    ASSERT_NE(custom_b, nullptr);
    ASSERT_NE(custom_c, nullptr);

    EXPECT_EQ(custom_a->code, custom_b->code);
    EXPECT_EQ(custom_a->code.category(), plugin_error_category());
    EXPECT_NE(custom_a->detail, custom_b->detail);
    EXPECT_NE(custom_c->code, custom_a->code);
    EXPECT_EQ(custom_c->code.category(), custom_a->code.category());
    EXPECT_EQ(custom_c->detail, custom_a->detail);

    const std::string text_a = to_string(same_code_a.error());
    const std::string text_b = to_string(same_code_b.error());
    EXPECT_NE(text_a.find(fg::NodeLabel(PassNode::Tail).to_string()), std::string::npos);
    EXPECT_NE(text_a.find(plugin_error_category().name()), std::string::npos);
    EXPECT_NE(text_a.find(plugin_code_1.message()), std::string::npos);
    EXPECT_NE(text_a.find("camera-A exposure out of range"), std::string::npos);
    EXPECT_NE(text_b.find("camera-B exposure out of range"), std::string::npos);

    // Custom with empty detail also formats cleanly without trailing separator.
    tail_cfg.custom_error.reset();
    const std::error_code empty_detail_code = std::make_error_code(std::errc::operation_not_supported);
    lead_cfg.custom_error                   = std::pair{empty_detail_code, std::string{}};
    auto empty_detail_res                   = fg::detail::run_root(graph, world);
    ASSERT_FALSE(empty_detail_res.has_value());
    const auto* empty_detail_fail = std::get_if<fg::detail::NodeFailed>(&empty_detail_res.error());
    ASSERT_NE(empty_detail_fail, nullptr);
    const auto* empty_detail_cause = std::get_if<fg::NodeRunError::Custom>(&empty_detail_fail->cause.data);
    ASSERT_NE(empty_detail_cause, nullptr);
    EXPECT_EQ(empty_detail_cause->code, empty_detail_code);
    EXPECT_TRUE(empty_detail_cause->detail.empty());
    const std::string empty_detail_text = to_string(empty_detail_res.error());
    EXPECT_NE(empty_detail_text.find(fg::NodeLabel(PassNode::Lead).to_string()), std::string::npos);
    EXPECT_NE(empty_detail_text.find(empty_detail_code.message()), std::string::npos);
    EXPECT_FALSE(empty_detail_text.ends_with(": "));

    lead_cfg.custom_error.reset();
    ASSERT_TRUE(fg::detail::run_root(graph, world).has_value());
}
