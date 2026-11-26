#include <algorithm>
#include <format>
#include <utility>

#include "graph_impl.hpp"

namespace epix::render::graph {

const wgpu::CommandEncoder& RenderContext::command_encoder() {
    if (!encoder_) encoder_ = world_.resource<wgpu::Device>().createCommandEncoder();
    return encoder_;
}

std::string to_string(const TopologyError& error) {
    return std::visit(
        [](const auto& err) -> std::string {
            using E = std::decay_t<decltype(err)>;
            if constexpr (std::same_as<E, TopologyError::DuplicateSubGraph>) {
                return std::format("subgraph '{}' is already registered", err.graph.to_string());
            } else if constexpr (std::same_as<E, TopologyError::MissingSubGraph>) {
                return std::format("subgraph '{}' is not registered", err.graph.to_string());
            } else if constexpr (std::same_as<E, TopologyError::DuplicateNode>) {
                return std::format("node '{}' already exists", err.node.to_string());
            } else if constexpr (std::same_as<E, TopologyError::MissingNode>) {
                return std::format("node '{}' does not exist", err.node.to_string());
            } else if constexpr (std::same_as<E, TopologyError::NullNode>) {
                return std::format("node '{}' cannot be registered with a null pointer", err.node.to_string());
            } else if constexpr (std::same_as<E, TopologyError::DuplicateEdge>) {
                return std::format("edge '{}' -> '{}' already exists", err.from.to_string(), err.to.to_string());
            } else if constexpr (std::same_as<E, TopologyError::DuplicateOutput>) {
                return std::format("node '{}' declares output '{}' twice", err.node.to_string(), err.name);
            } else {
                static_assert(std::same_as<E, TopologyError::MissingEdge>);
                return std::format("edge '{}' -> '{}' does not exist", err.from.to_string(), err.to.to_string());
            }
        },
        error.data);
}

std::string to_string(const NodeRunError& error) {
    return std::visit(
        [](const auto& err) -> std::string {
            using E = std::decay_t<decltype(err)>;
            if constexpr (std::same_as<E, NodeRunError::MissingView>) {
                return "missing view context";
            } else if constexpr (std::same_as<E, NodeRunError::MissingResource>) {
                return std::format("missing required resource '{}'", err.resource.short_name());
            } else {
                std::string text =
                    std::format("{}({}): {}", err.code.category().name(), err.code.value(), err.code.message());
                if (!err.detail.empty()) {
                    text += ": ";
                    text += err.detail;
                }
                return text;
            }
        },
        error.data);
}

FrameGraph::FrameGraph() noexcept = default;

FrameGraph::~FrameGraph() = default;

FrameGraph::FrameGraph(FrameGraph&&) noexcept = default;

FrameGraph& FrameGraph::operator=(FrameGraph&& other) noexcept {
    // Detach before releasing our tree: other can be a child of this graph.
    auto next = std::move(other.impl_);
    impl_     = std::move(next);
    return *this;
}

FrameGraph::Impl& FrameGraph::ensure_impl() {
    if (!impl_) impl_ = std::make_unique<Impl>();
    return *impl_;
}

std::expected<void, TopologyError> FrameGraph::add_node(NodeLabel label,
                                                      std::unique_ptr<Node> node,
                                                      NodeLifetime lifetime) {
    if (!node) return std::unexpected(TopologyError::NullNode{label});
    if (contains_node(label)) return std::unexpected(TopologyError::DuplicateNode{label});
    auto outputs = node->output();
    for (auto it = outputs.begin(); it != outputs.end(); ++it)
        if (std::find_if(outputs.begin(), it, [&](const auto& other) { return other.name == it->name; }) != it)
            return std::unexpected(TopologyError::DuplicateOutput{label, it->name});
    auto& impl          = ensure_impl();
    auto [it, inserted] = impl.nodes.try_emplace(label, label, std::move(node), std::move(outputs), lifetime);
    if (!inserted) return std::unexpected(TopologyError::DuplicateNode{label});
    try {
        impl.prepare_order.push_back(&it->second);
    } catch (...) {
        impl.nodes.erase(it);
        throw;
    }
    if (it->second.is_transient()) ++impl.transient_count;
    return {};
}

void FrameGraph::clear_transient_nodes() {
    if (!impl_) return;
    if (impl_->transient_count != 0) {
        // Remove incoming references before destroying their producers.
        std::erase_if(impl_->prepare_order, [](auto* state) {
            if (state->is_transient()) return true;
            std::erase_if(state->predecessors, [](const auto* source) { return source->is_transient(); });
            return false;
        });
        std::erase_if(impl_->nodes, [](const auto& entry) { return entry.second.is_transient(); });
        impl_->transient_count = 0;
    }
    for (auto& [label, child] : impl_->sub_graphs) child.clear_transient_nodes();
}

std::expected<void, TopologyError> FrameGraph::remove_node(NodeLabel label) {
    if (!impl_) return std::unexpected(TopologyError::MissingNode{label});
    const auto it = impl_->nodes.find(label);
    if (it == impl_->nodes.end()) return std::unexpected(TopologyError::MissingNode{label});

    auto* removed = &it->second;
    std::erase(impl_->prepare_order, removed);
    for (auto* state : impl_->prepare_order) std::erase(state->predecessors, removed);
    if (removed->is_transient()) --impl_->transient_count;
    impl_->nodes.erase(it);
    return {};
}

std::expected<void, TopologyError> FrameGraph::add_edge(NodeLabel from, NodeLabel to) {
    const auto* source = impl_ ? impl_->find_node(from) : nullptr;
    if (!source) return std::unexpected(TopologyError::MissingNode{from});
    auto* destination = impl_->find_node(to);
    if (!destination) return std::unexpected(TopologyError::MissingNode{to});

    auto& predecessors = destination->predecessors;
    if (std::ranges::contains(predecessors, source)) {
        return std::unexpected(TopologyError::DuplicateEdge{from, to});
    }
    predecessors.push_back(source);
    return {};
}

std::expected<void, TopologyError> FrameGraph::remove_edge(NodeLabel from, NodeLabel to) {
    const auto* source = impl_ ? impl_->find_node(from) : nullptr;
    if (!source) return std::unexpected(TopologyError::MissingNode{from});
    auto* destination = impl_->find_node(to);
    if (!destination) return std::unexpected(TopologyError::MissingNode{to});

    if (std::erase(destination->predecessors, source) == 0) {
        return std::unexpected(TopologyError::MissingEdge{from, to});
    }
    return {};
}

bool FrameGraph::contains_node(NodeLabel label) const noexcept { return impl_ && impl_->nodes.contains(label); }

std::size_t FrameGraph::node_count() const noexcept { return impl_ ? impl_->nodes.size() : 0; }

bool FrameGraph::contains_edge(NodeLabel from, NodeLabel to) const noexcept {
    if (!impl_) return false;
    const auto* source      = impl_->find_node(from);
    const auto* destination = impl_->find_node(to);
    return source && destination && std::ranges::contains(destination->predecessors, source);
}

std::size_t FrameGraph::edge_count() const noexcept {
    std::size_t count = 0;
    if (impl_) {
        for (const auto* state : impl_->prepare_order) count += state->predecessors.size();
    }
    return count;
}

std::expected<std::reference_wrapper<FrameGraph>, TopologyError> FrameGraph::add_sub_graph(GraphLabel label) {
    auto [it, inserted] = ensure_impl().sub_graphs.try_emplace(label);
    if (!inserted) return std::unexpected(TopologyError::DuplicateSubGraph{label});
    return std::ref(it->second);
}

std::optional<std::reference_wrapper<FrameGraph>> FrameGraph::get_sub_graph(GraphLabel label) noexcept {
    if (!impl_) return std::nullopt;
    auto it = impl_->sub_graphs.find(label);
    if (it == impl_->sub_graphs.end()) return std::nullopt;
    return std::ref(it->second);
}

std::optional<std::reference_wrapper<const FrameGraph>> FrameGraph::get_sub_graph(GraphLabel label) const noexcept {
    if (!impl_) return std::nullopt;
    auto it = impl_->sub_graphs.find(label);
    if (it == impl_->sub_graphs.end()) return std::nullopt;
    return std::cref(it->second);
}

bool FrameGraph::contains_sub_graph(GraphLabel label) const noexcept {
    return impl_ && impl_->sub_graphs.contains(label);
}

std::size_t FrameGraph::sub_graph_count() const noexcept { return impl_ ? impl_->sub_graphs.size() : 0; }

std::expected<void, TopologyError> FrameGraph::remove_sub_graph(GraphLabel label) {
    if (!impl_ || impl_->sub_graphs.erase(label) == 0) {
        return std::unexpected(TopologyError::MissingSubGraph{label});
    }
    return {};
}

void FrameGraph::prepare(ecs::World& world) {
    if (!impl_) return;
    for (auto* state : impl_->prepare_order) {
        state->node->prepare(world);
    }
    for (auto& [label, graph] : impl_->sub_graphs) {
        graph.prepare(world);
    }
}
}  // namespace epix::render::graph
