#pragma once

#ifndef EPIX_CXX_MODULE
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <epix/common.hpp>
#include <epix/ecs.hpp>
#include <epix/meta.hpp>
#include <exception>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>
#endif

namespace epix::render::graph {

/** @brief Typed label identifying a child subgraph within its direct parent `FrameGraph`. */
EPIX_EXPORT struct GraphLabel : public ::epix::ecs::Label {
    GraphLabel() noexcept = default;
    template <typename T>
    GraphLabel(T t) noexcept
        requires(!std::derived_from<std::decay_t<T>, ::epix::ecs::Label> && std::is_object_v<T> &&
                 std::constructible_from<::epix::ecs::Label, T>)
        : ::epix::ecs::Label(t) {}
};

/** @brief Typed label identifying a node locally within one `FrameGraph`. */
EPIX_EXPORT struct NodeLabel : public ::epix::ecs::Label {
    NodeLabel() noexcept = default;
    template <typename T>
    NodeLabel(T t) noexcept
        requires(!std::derived_from<std::decay_t<T>, ::epix::ecs::Label> && std::is_object_v<T> &&
                 std::constructible_from<::epix::ecs::Label, T>)
        : ::epix::ecs::Label(t) {}
};

/** @brief Typed synchronous CPU failure returned by `Node::run`. */
EPIX_EXPORT struct NodeRunError {
    struct MissingView {
        friend bool operator==(const MissingView&, const MissingView&) noexcept = default;
    };
    struct MissingResource {
        meta::type_index resource;
        friend bool operator==(const MissingResource&, const MissingResource&) noexcept = default;
    };
    struct Custom {
        std::error_code code;
        std::string detail;
        friend bool operator==(const Custom&, const Custom&) noexcept = default;
    };

    using Variant = std::variant<MissingView, MissingResource, Custom>;
    Variant data;

    NodeRunError(MissingView value) noexcept : data(value) {}
    NodeRunError(MissingResource value) noexcept : data(value) {}
    NodeRunError(Custom value) noexcept : data(std::move(value)) {}

    friend bool operator==(const NodeRunError&, const NodeRunError&) noexcept = default;
};

/** @brief Format a typed `NodeRunError` for diagnostics. */
EPIX_EXPORT [[nodiscard]] EPIX_API std::string to_string(const NodeRunError& error);

class FrameGraph;

/** @brief Framework-owned per-invocation context passed to `Node::run`. */
EPIX_EXPORT class EPIX_API GraphContext {
   public:
    GraphContext(const GraphContext&)            = delete;
    GraphContext& operator=(const GraphContext&) = delete;
    GraphContext(GraphContext&&)                 = delete;
    GraphContext& operator=(GraphContext&&)      = delete;

    [[nodiscard]] std::optional<ecs::Entity> view() const noexcept { return view_; }

   private:
    friend class FrameGraph;
    explicit GraphContext(std::optional<ecs::Entity> view) noexcept : view_(view) {}
    std::optional<ecs::Entity> view_;
};

/** @brief Framework-owned per-frame render context passed to `Node::run`. */
EPIX_EXPORT class EPIX_API RenderContext {
   public:
    RenderContext(const RenderContext&)            = delete;
    RenderContext& operator=(const RenderContext&) = delete;
    RenderContext(RenderContext&&)                 = delete;
    RenderContext& operator=(RenderContext&&)      = delete;

   private:
    friend class FrameGraph;
    RenderContext() noexcept = default;
};

/** @brief Retained or per-frame graph node invoked once per occurrence. */
EPIX_EXPORT struct Node {
    virtual ~Node() = default;

    virtual void prepare(ecs::World&) {}
    [[nodiscard]] virtual std::expected<void, NodeRunError> run(GraphContext&,
                                                                RenderContext&,
                                                                const ecs::World&) const = 0;

   protected:
    Node()                       = default;
    Node(const Node&)            = default;
    Node& operator=(const Node&) = default;
    Node(Node&&)                 = default;
    Node& operator=(Node&&)      = default;
};

/** @brief Structured error returned by graph topology editing and validation. */
EPIX_EXPORT struct TopologyError {
    struct DuplicateSubGraph {
        GraphLabel graph;
        friend bool operator==(const DuplicateSubGraph&, const DuplicateSubGraph&) noexcept = default;
    };
    struct MissingSubGraph {
        GraphLabel graph;
        friend bool operator==(const MissingSubGraph&, const MissingSubGraph&) noexcept = default;
    };
    struct DuplicateNode {
        NodeLabel node;
        friend bool operator==(const DuplicateNode&, const DuplicateNode&) noexcept = default;
    };
    struct MissingNode {
        NodeLabel node;
        friend bool operator==(const MissingNode&, const MissingNode&) noexcept = default;
    };
    struct NullNode {
        NodeLabel node;
        friend bool operator==(const NullNode&, const NullNode&) noexcept = default;
    };
    struct DuplicateEdge {
        NodeLabel from;
        NodeLabel to;
        friend bool operator==(const DuplicateEdge&, const DuplicateEdge&) noexcept = default;
    };
    struct MissingEdge {
        NodeLabel from;
        NodeLabel to;
        friend bool operator==(const MissingEdge&, const MissingEdge&) noexcept = default;
    };
    struct Cycle {
        std::vector<GraphLabel> graph_path;
        std::vector<NodeLabel> path;
        friend bool operator==(const Cycle&, const Cycle&) noexcept = default;
    };
    struct Frozen {
        friend bool operator==(const Frozen&, const Frozen&) noexcept = default;
    };

    using Variant = std::variant<DuplicateSubGraph,
                                 MissingSubGraph,
                                 DuplicateNode,
                                 MissingNode,
                                 NullNode,
                                 DuplicateEdge,
                                 MissingEdge,
                                 Cycle,
                                 Frozen>;

    Variant data;

    template <typename T>
        requires(!std::same_as<std::remove_cvref_t<T>, TopologyError> && std::constructible_from<Variant, T>)
    TopologyError(T&& value) : data(std::forward<T>(value)) {}

    friend bool operator==(const TopologyError&, const TopologyError&) noexcept = default;
};

/** @brief Format a typed `TopologyError` for diagnostics. */
EPIX_EXPORT [[nodiscard]] EPIX_API std::string to_string(const TopologyError& error);

/** @brief Exception thrown when move-assigning an ancestor `FrameGraph` into its own descendant or moving a frozen
 * graph. */
EPIX_EXPORT class EPIX_API InvalidFrameGraphMove final : public std::exception {
   public:
    InvalidFrameGraphMove() noexcept = default;
    [[nodiscard]] const char* what() const noexcept override;

   private:
    enum class Reason : std::uint8_t {
        AncestorIntoDescendant,
        FrozenGraph,
    };

    friend class FrameGraph;
    explicit InvalidFrameGraphMove(Reason reason) noexcept : reason_(reason) {}

    Reason reason_ = Reason::AncestorIntoDescendant;
};

namespace detail {
/** @brief Root runner failure attributed to the local `NodeLabel` that failed. */
struct NodeFailed {
    NodeLabel node;
    NodeRunError cause;
    friend bool operator==(const NodeFailed&, const NodeFailed&) noexcept = default;
};

using RunError = std::variant<TopologyError, NodeFailed>;

/** @brief Format a root execution failure with failing node attribution and cause details. */
[[nodiscard]] EPIX_API std::string to_string(const RunError& error);

/** @brief Validate, freeze, prepare retained nodes, and traverse the root graph once on CPU
 *  with no implicit view and no GPU queue submission. Implementation-detail schedule hook for RenderPlugin. */
[[nodiscard]] EPIX_API std::expected<void, RunError> run_root(FrameGraph& root, ecs::World& world);
}  // namespace detail

/** @brief Retained graph resource supporting locally labelled nodes, explicit ordering edges,
 *  and arbitrarily nested child subgraphs using the same interface. */
EPIX_EXPORT class EPIX_API FrameGraph {
   public:
    FrameGraph() noexcept;
    ~FrameGraph();
    FrameGraph(const FrameGraph&)            = delete;
    FrameGraph& operator=(const FrameGraph&) = delete;
    FrameGraph(FrameGraph&&) noexcept;
    /** @brief Move-assign from another graph. Promoting a descendant into an ancestor is safe;
     *  moving an ancestor into its own descendant or moving while frozen throws `InvalidFrameGraphMove`
     *  without modifying either graph. */
    FrameGraph& operator=(FrameGraph&&);

    /** @brief Transfer ownership of a retained node under a locally unique `NodeLabel`. */
    [[nodiscard]] std::expected<void, TopologyError> add_node(NodeLabel label, std::unique_ptr<Node> node);

    /** @brief Construct a retained `Node` subclass in place under a locally unique `NodeLabel`. */
    template <typename T, typename... Args>
        requires(std::derived_from<T, Node> && !std::is_abstract_v<T> && std::constructible_from<T, Args...>)
    [[nodiscard]] std::expected<void, TopologyError> add_node(NodeLabel label, Args&&... args) {
        if (frozen_) return std::unexpected(TopologyError::Frozen{});
        if (contains_node(label)) return std::unexpected(TopologyError::DuplicateNode{label});
        return add_node(label, std::make_unique<T>(std::forward<Args>(args)...));
    }

    /** @brief Destroy a retained node and disconnect all incident ordering edges. */
    [[nodiscard]] std::expected<void, TopologyError> remove_node(NodeLabel label);
    /** @brief Add an explicit ordering edge `from -> to` between two local nodes. */
    [[nodiscard]] std::expected<void, TopologyError> add_edge(NodeLabel from, NodeLabel to);
    /** @brief Remove an explicit ordering edge `from -> to`. */
    [[nodiscard]] std::expected<void, TopologyError> remove_edge(NodeLabel from, NodeLabel to);

    [[nodiscard]] bool contains_node(NodeLabel label) const noexcept;
    [[nodiscard]] std::size_t node_count() const noexcept;

    [[nodiscard]] bool contains_edge(NodeLabel from, NodeLabel to) const noexcept;
    [[nodiscard]] std::size_t edge_count() const noexcept;

    /** @brief Create a named direct child subgraph. Rejects duplicate `GraphLabel` within this graph. */
    [[nodiscard]] std::expected<std::reference_wrapper<FrameGraph>, TopologyError> add_sub_graph(GraphLabel label);
    [[nodiscard]] std::optional<std::reference_wrapper<FrameGraph>> get_sub_graph(GraphLabel label) noexcept;
    [[nodiscard]] std::optional<std::reference_wrapper<const FrameGraph>> get_sub_graph(
        GraphLabel label) const noexcept;
    [[nodiscard]] bool contains_sub_graph(GraphLabel label) const noexcept;
    [[nodiscard]] std::size_t sub_graph_count() const noexcept;
    /** @brief Remove a direct child subgraph and destroy its entire nested subtree. */
    [[nodiscard]] std::expected<void, TopologyError> remove_sub_graph(GraphLabel label);

    /** @brief Validate dirty topology in this graph and its descendants, preserving errors until repaired. */
    [[nodiscard]] std::expected<void, TopologyError> validate_topology();
    /** @brief Return a borrowed deterministic topological order for this graph (validates dirty definitions).
     *  The returned span remains valid until the next topology edit on this graph, re-validation after an edit,
     *  or destruction/move-overwriting of this graph. */
    [[nodiscard]] std::expected<std::span<const NodeLabel>, TopologyError> topological_order();

   private:
    friend std::expected<void, detail::RunError> detail::run_root(FrameGraph& root, ecs::World& world);

    struct Impl;
    Impl& ensure_impl();
    [[nodiscard]] bool contains_descendant(const FrameGraph* target) const noexcept;
    std::expected<void, TopologyError> validate_local();
    void set_tree_frozen(bool state) noexcept;
    void prepare_tree(ecs::World& world);
    std::expected<void, detail::RunError> run_root_impl(ecs::World& world);

    std::unique_ptr<Impl> impl_;
    bool frozen_ = false;
};

}  // namespace epix::render::graph
