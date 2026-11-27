#pragma once

#ifndef EPIX_CXX_MODULE
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <epix/common.hpp>
#include <epix/ecs.hpp>
#include <epix/meta.hpp>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <stdexec/execution.hpp>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>
#include <webgpu/webgpu.hpp>
#endif

namespace epix::render {
EPIX_EXPORT struct EPIX_API RenderPlugin;
}  // namespace epix::render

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

/** @brief Typed CPU failure returned by `Node::run`. */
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

EPIX_EXPORT class GraphContext;
namespace detail {
struct Evaluation;
struct Lookup;
struct Execution;
}  // namespace detail

EPIX_EXPORT enum class SlotType { Buffer, TextureView, Entity };
EPIX_EXPORT enum class NodeLifetime { Retained, Transient };
EPIX_EXPORT struct SlotInfo {
    std::string name;
    SlotType type;
    bool optional = false;
};
/** A published value owns its handle. Fetching it orders producer recording before
 * consumer recording; it does not wait for the GPU or freeze the resource contents. */
EPIX_EXPORT struct SlotValue {
    using Variant = std::variant<std::monostate, wgpu::Buffer, wgpu::TextureView, ecs::Entity>;
    Variant data;
    static SlotValue absent() noexcept { return {}; }
    bool is_absent() const noexcept { return std::holds_alternative<std::monostate>(data); }
    friend bool operator==(const SlotValue&, const SlotValue&) = default;
};

EPIX_EXPORT struct NodeLocation {
    std::vector<GraphLabel> graph_path;
    std::optional<ecs::Entity> view;
    NodeLabel node;
    friend bool operator==(const NodeLocation&, const NodeLocation&) = default;
};

/** A node's local failure is attributed once, at the node that returned it.
 * Lookup and cycle errors already carry the site at which they were detected. */
EPIX_EXPORT struct RunError {
    struct MissingSubGraph {
        std::vector<GraphLabel> path;
    };
    struct MissingNode {};
    struct InvalidSlot {
        enum class Reason { Unknown, AlreadySet, WrongType, RequiredAbsent, Unpublished, NullResource };
        Reason reason;
        std::string name;
    };
    struct Cycle {
        std::vector<NodeLocation> path;
    };
    struct Stopped {};
    using Variant = std::variant<NodeRunError, MissingSubGraph, MissingNode, InvalidSlot, Cycle, Stopped>;
    Variant data;
    std::optional<NodeLocation> location;
    RunError(Variant cause, std::optional<NodeLocation> where = std::nullopt)
        : data(std::move(cause)), location(std::move(where)) {}
};
EPIX_EXPORT [[nodiscard]] EPIX_API std::string to_string(const RunError& error);

/** Recording services local to one Node::run. Independent nodes may record in parallel. */
EPIX_EXPORT class EPIX_API RenderContext {
   public:
    RenderContext(const RenderContext&)            = delete;
    RenderContext& operator=(const RenderContext&) = delete;

    /** Lazily acquires this node's encoder for the current recording section.
     * End all passes before awaiting graph requests and acquire the encoder again afterward.
     * Parallel recording must use separate nodes. */
    const wgpu::CommandEncoder& command_encoder();

   private:
    friend struct detail::Evaluation;
    RenderContext(detail::Evaluation& eval, detail::Execution& execution) noexcept
        : eval_(eval), execution_(execution) {}
    detail::Evaluation& eval_;
    detail::Execution& execution_;
};

/** prepare may update ECS queries. run receives a read-only World and can demand other nodes.
 * Runs of this node for different views can overlap. */
EPIX_EXPORT struct Node {
    virtual ~Node() = default;
    virtual std::vector<SlotInfo> output() const { return {}; }
    // Initialize/refresh query state after structural ECS edits. Do not introduce new
    // archetypes here: an earlier node may already have refreshed its manual queries.
    virtual void prepare(ecs::World&) {}
    [[nodiscard]] virtual STDEXEC::task<std::expected<void, RunError>> run(GraphContext&,
                                                                           RenderContext&,
                                                                           const ecs::World&,
                                                                           std::optional<ecs::Entity> view) const = 0;
};

/** @brief Structured error returned by graph topology edits. */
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

    struct DuplicateOutput {
        NodeLabel node;
        std::string name;
        friend bool operator==(const DuplicateOutput&, const DuplicateOutput&) = default;
    };
    using Variant = std::variant<DuplicateSubGraph,
                                 MissingSubGraph,
                                 DuplicateNode,
                                 MissingNode,
                                 NullNode,
                                 DuplicateEdge,
                                 MissingEdge,
                                 DuplicateOutput>;

    Variant data;

    template <typename T>
        requires(!std::same_as<std::remove_cvref_t<T>, TopologyError> && std::constructible_from<Variant, T>)
    TopologyError(T&& value) : data(std::forward<T>(value)) {}

    friend bool operator==(const TopologyError&, const TopologyError&) noexcept = default;
};

/** @brief Format a typed `TopologyError` for diagnostics. */
EPIX_EXPORT [[nodiscard]] EPIX_API std::string to_string(const TopologyError& error);

/** @brief Retained graph resource supporting locally labelled nodes, explicit ordering edges,
 *  and arbitrarily nested child subgraphs using the same interface. */
EPIX_EXPORT class EPIX_API FrameGraph {
   public:
    FrameGraph() noexcept;
    ~FrameGraph();
    FrameGraph(const FrameGraph&)            = delete;
    FrameGraph& operator=(const FrameGraph&) = delete;
    FrameGraph(FrameGraph&&) noexcept;
    /** @brief Transfer ownership. Both graphs must be outside execution; the receiver cannot be inside the source tree.
     */
    FrameGraph& operator=(FrameGraph&&) noexcept;

    /** @brief Transfer ownership of a retained node under a locally unique `NodeLabel`. */
    [[nodiscard]] std::expected<void, TopologyError> add_node(NodeLabel label,
                                                              std::unique_ptr<Node> node,
                                                              NodeLifetime lifetime = NodeLifetime::Retained);

    /** @brief Construct a retained `Node` subclass in place under a locally unique `NodeLabel`. */
    template <typename T, typename... Args>
        requires(std::derived_from<T, Node> && !std::is_abstract_v<T> && std::constructible_from<T, Args...>)
    [[nodiscard]] std::expected<void, TopologyError> add_node(NodeLabel label, Args&&... args) {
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

   private:
    friend struct ::epix::render::RenderPlugin;
    friend struct detail::Evaluation;
    void clear_transient_nodes();
    void prepare(ecs::World& world);
    struct Impl;
    Impl& ensure_impl();
    std::unique_ptr<Impl> impl_;
};

/** Owns one evaluation. Host requests block and must be made one at a time; nodes may run on workers.
 * In Render, create this in Encode after prepare. Scopes must not outlive the runner.
 * The graph and World must outlive the runner. Keep topology and World stable
 * for the runner's lifetime. */
EPIX_EXPORT class EPIX_API RunnerContext {
   public:
    RunnerContext(const FrameGraph&, const ecs::World&);
    RunnerContext(const FrameGraph&&, const ecs::World&) = delete;
    RunnerContext(const FrameGraph&, const ecs::World&&) = delete;
    ~RunnerContext();
    RunnerContext(const RunnerContext&)            = delete;
    RunnerContext& operator=(const RunnerContext&) = delete;
    RunnerContext(RunnerContext&&)                 = delete;
    RunnerContext& operator=(RunnerContext&&)      = delete;

    /** A borrowed lookup scope. Copies share the same runner, cache and lookup. */
    class EPIX_API Scope {
       public:
        Scope(const Scope&) noexcept    = default;
        Scope(Scope&&) noexcept         = default;
        Scope& operator=(const Scope&)  = delete;
        Scope& operator=(Scope&&)       = delete;

        [[nodiscard]] Scope subgraph(GraphLabel, std::optional<ecs::Entity> view) const;
        [[nodiscard]] std::expected<void, RunError> run_node(NodeLabel) const;
        [[nodiscard]] std::expected<SlotValue, RunError> get_slot(NodeLabel, std::string slot) const;

       private:
        friend class RunnerContext;
        Scope(detail::Evaluation& eval, const detail::Lookup& lookup) : eval_(eval), lookup_(lookup) {}
        detail::Evaluation& eval_;
        const detail::Lookup& lookup_;
    };
    [[nodiscard]] Scope subgraph(GraphLabel, std::optional<ecs::Entity> view) &;
    [[nodiscard]] std::expected<void, RunError> run_node(NodeLabel);
    /** Request all top-level nodes, pulling dependencies as needed.
     * Independent nodes may run in parallel. Started work is joined before returning a failure.
     * Child graphs only run through explicit requests. */
    [[nodiscard]] std::expected<void, RunError> run_all();
    [[nodiscard]] std::expected<SlotValue, RunError> get_slot(NodeLabel, std::string slot);
    /** Drain recorded work in submission order. Returns an empty vector if there is no new work.
     * Submit the buffers in this order. The runner still caches the evaluated nodes. */
    [[nodiscard]] std::vector<wgpu::CommandBuffer> finish_commands();

   private:
    std::unique_ptr<detail::Evaluation> eval_;
};

/** A copy borrows the same lookup scope and executing node, only during that Node::run.
 * Subgraph selection changes lookup, not publication ownership.
 * Await sequentially to order effects or use when_all for independent requests.
 * Publish outputs from the node after joining parallel requests. A temporary lookup handle is safe. */
EPIX_EXPORT class EPIX_API GraphContext {
   public:
    GraphContext(const GraphContext&) noexcept    = default;
    GraphContext(GraphContext&&) noexcept         = default;
    GraphContext& operator=(const GraphContext&)  = delete;
    GraphContext& operator=(GraphContext&&)       = delete;

    [[nodiscard]] GraphContext subgraph(GraphLabel, std::optional<ecs::Entity> view) const;
    [[nodiscard]] STDEXEC::task<std::expected<void, RunError>> run_node(NodeLabel) const;
    [[nodiscard]] STDEXEC::task<std::expected<SlotValue, RunError>> get_slot(NodeLabel, std::string slot) const;
    // Rejection leaves the draft unchanged. Propagate the error to fail the node, or
    // recover in run(); only successful completion publishes the draft.
    [[nodiscard]] std::expected<void, RunError> set_slot(std::string_view name, SlotValue value);

   private:
    friend struct detail::Evaluation;
    GraphContext(detail::Evaluation& eval, const detail::Lookup& lookup, detail::Execution& execution)
        : eval_(eval), lookup_(lookup), execution_(execution) {}
    detail::Evaluation& eval_;
    const detail::Lookup& lookup_;
    detail::Execution& execution_;
};
}  // namespace epix::render::graph
