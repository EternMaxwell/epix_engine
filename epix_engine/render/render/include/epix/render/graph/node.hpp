#pragma once

#ifndef EPIX_CXX_MODULE
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <epix/common.hpp>
#include <epix/ecs.hpp>
#include <expected>
#include <memory>
#include <ranges>
#include <type_traits>
#include <utility>
#include <vector>
#endif

#include <epix/render/graph/decl.hpp>
#include <epix/render/graph/slot.hpp>

namespace epix::render::graph {
/** @brief Error type returned by a node run (Bevy `NodeRunError`). */
EPIX_EXPORT enum class NodeRunError : std::uint8_t {
    InputSlotError,
    OutputSlotError,
    RunSubGraphError,
    DrawError,
};
/** @brief Base class for render graph nodes.
 *
 * Override `input()` / `output()` to declare slots, `update()` for
 * per-frame state updates, and `run()` to issue GPU commands.
 */
EPIX_EXPORT struct Node {
    /** @brief Drop concrete node state when its type-erased graph owner is removed. */
    virtual ~Node() = default;
    /** @brief Declare the input slots this node accepts. */
    virtual std::vector<SlotInfo> input() { return {}; }
    /** @brief Declare the output slots this node produces. */
    virtual std::vector<SlotInfo> output() { return {}; }
    /** @brief Called once per frame to update internal state before rendering
     * (Bevy Node::update(&mut self, world: &mut World)). */
    virtual void update(epix::ecs::World&) {}
    /** @brief Execute this node's GPU commands during the render pass (Bevy
     * `Node::run -> Result<(),
     * NodeRunError>`). */
    virtual std::expected<void, NodeRunError> run(GraphContext&, RenderContext&, const epix::ecs::World&) = 0;
};
/**
 * @brief An edge in the render graph.
 *
 * An edge can be either a node edge or a slot edge.
 *
 * The ordering is output_node before input_node.
 */
struct Edge {
    NodeLabel input_node;
    NodeLabel output_node;
    std::uint32_t input_index  = static_cast<std::uint32_t>(-1);  // set to -1 if not used
    std::uint32_t output_index = static_cast<std::uint32_t>(-1);  // set to -1 if not used

    static Edge node_edge(const NodeLabel& output_node, const NodeLabel& input_node) noexcept {
        return Edge{input_node, output_node};
    }
    static Edge slot_edge(const NodeLabel& output_node,
                          std::uint32_t output_index,
                          const NodeLabel& input_node,
                          std::uint32_t input_index) noexcept {
        return Edge{input_node, output_node, input_index, output_index};
    }

    bool operator==(const Edge& other) const = default;
    bool operator!=(const Edge& other) const = default;
    bool is_slot_edge() const noexcept { return input_index != -1 && output_index != -1; }
};

/** @brief Expected presence of an edge during graph validation (Bevy
 * `EdgeExistence`). */
enum class EdgeExistence {
    Exists,
    DoesNotExist,
};

struct EPIX_API Edges {
   private:
    NodeLabel m_label;
    std::vector<Edge> m_input_edges;
    std::vector<Edge> m_output_edges;

   public:
    Edges(NodeLabel label) noexcept : m_label(label) {}
    Edges(const Edges&)            = default;
    Edges(Edges&&)                 = default;
    Edges& operator=(const Edges&) = default;
    Edges& operator=(Edges&&)      = default;

    NodeLabel label() const noexcept { return m_label; }
    /** @brief Borrow the incoming edge list as a standard range view. */
    auto input_edges() const noexcept { return std::views::all(m_input_edges); }
    /** @brief Borrow the outgoing edge list as a standard range view. */
    auto output_edges() const noexcept { return std::views::all(m_output_edges); }
    bool has_input_edge(const Edge& edge) const;
    bool has_output_edge(const Edge& edge) const;
    void remove_input_edge(const Edge& edge);
    void remove_output_edge(const Edge& edge);
    void add_input_edge(const Edge& edge);
    void add_output_edge(const Edge& edge);
    const Edge* get_input_slot_edge(std::size_t index) const;
    const Edge* get_output_slot_edge(std::size_t index) const;
};
/** @brief Runtime state tracking a node in the graph, including its slot
 * metadata, edges, and the polymorphic Node instance. */
EPIX_EXPORT struct NodeState {
    /** @brief Label identifying this node in the graph. */
    NodeLabel label;
    /** @brief Type name of the concrete node (Bevy `type_name`, node.rs:240). */
    std::string type_name;
    /** @brief Slot metadata for the node's inputs. */
    SlotInfos inputs;
    /** @brief Slot metadata for the node's outputs. */
    SlotInfos outputs;
    /** @brief Owning pointer to the polymorphic Node implementation. */
    std::unique_ptr<Node> pnode;
    /** @brief Edges connecting this node to other nodes. */
    Edges edges;

    NodeState(NodeLabel id, Node* node)
        : label(id),
          type_name(typeid(*node).name()),
          pnode(node),
          edges(id),
          inputs(node->input()),
          outputs(node->output()) {}
    template <typename T>
        requires std::derived_from<std::decay_t<T>, Node>
    NodeState(NodeLabel id, T&& node)
        : label(id),
          type_name(typeid(std::decay_t<T>).name()),
          pnode(std::make_unique<std::decay_t<T>>(std::forward<T>(node))),
          edges(id),
          inputs(node.input()),
          outputs(node.output()) {}

    template <typename T>
    T* node() noexcept {
        return dynamic_cast<T*>(pnode.get());
    }
    template <typename T>
    const T* node() const noexcept {
        return dynamic_cast<const T*>(pnode.get());
    }

    bool validate_input_slots() {
        for (std::size_t i = 0; i < inputs.size(); i++) {
            auto edge = edges.get_input_slot_edge(i);
            if (!edge) {
                return false;
            }
        }
        return true;
    }
    bool validate_output_slots() {
        for (std::size_t i = 0; i < outputs.size(); i++) {
            auto edge = edges.get_output_slot_edge(i);
            if (!edge) {
                return false;
            }
        }
        return true;
    }
};

struct GraphInputT {};
/** @brief Singleton label used to identify the graph input node. */
EPIX_EXPORT inline GraphInputT GraphInput;
/** @brief Special node that forwards graph-level inputs to its outputs,
 * acting as the entry point for slot data. */
EPIX_EXPORT struct EPIX_API GraphInputNode : public Node {
    std::vector<SlotInfo> m_inputs;
    GraphInputNode() = default;
    GraphInputNode(std::vector<SlotInfo> inputs) : m_inputs(std::move(inputs)) {}
    std::vector<SlotInfo> input() override { return m_inputs; }
    std::vector<SlotInfo> output() override { return m_inputs; }
    std::expected<void, NodeRunError> run(GraphContext& graph, RenderContext&, const epix::ecs::World&) override;
};
/** @brief A no-op node that does nothing when run. */
EPIX_EXPORT struct EmptyNode : public Node {
    std::expected<void, NodeRunError> run(GraphContext&, RenderContext&, const epix::ecs::World&) override {
        return {};
    }
};

}  // namespace epix::render::graph
