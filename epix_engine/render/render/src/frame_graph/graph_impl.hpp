#pragma once
#include <epix/render/frame_graph.hpp>
#include <unordered_map>

namespace epix::render::graph {
namespace detail {
struct NodeState {
    NodeLabel label;
    std::unique_ptr<Node> node;
    std::vector<SlotInfo> outputs;
    NodeLifetime lifetime;
    std::vector<const NodeState*> predecessors{};

    bool is_transient() const noexcept { return lifetime == NodeLifetime::Transient; }
};
}  // namespace detail

struct FrameGraph::Impl {
    // Rehash preserves node addresses. Edges and prepare order borrow these entries.
    std::unordered_map<NodeLabel, detail::NodeState> nodes;
    std::vector<detail::NodeState*> prepare_order;
    std::size_t transient_count = 0;
    std::unordered_map<GraphLabel, FrameGraph> sub_graphs;

    [[nodiscard]] auto* find_node(this auto& self, NodeLabel label) noexcept {
        const auto it = self.nodes.find(label);
        return it == self.nodes.end() ? nullptr : &it->second;
    }
};
}  // namespace epix::render::graph
