#include <epix/render/frame_graph.hpp>

#include <algorithm>
#include <format>
#include <functional>
#include <limits>
#include <queue>
#include <unordered_map>
#include <utility>

namespace epix::render::graph {
namespace {
std::string format_graph_path(std::span<const GraphLabel> path) {
    std::string out;
    for (std::size_t i = 0; i < path.size(); ++i) {
        if (i > 0) out += '/';
        out += path[i].to_string();
    }
    return out;
}

struct IndexedTopology {
    std::vector<NodeLabel> labels;
    std::vector<std::vector<std::uint32_t>> outgoing;
    std::vector<std::uint32_t> indegree;
};

std::optional<std::vector<NodeLabel>> find_cycle_witness(const IndexedTopology& topo) {
    const auto n           = static_cast<std::uint32_t>(topo.labels.size());
    constexpr auto invalid = std::numeric_limits<std::uint32_t>::max();
    std::vector<std::uint8_t> color(n, 0);
    std::vector<std::uint32_t> parent(n, invalid);
    struct StackFrame {
        std::uint32_t node = 0;
        std::size_t cursor = 0;
    };
    std::vector<StackFrame> stack;

    for (std::uint32_t start = 0; start < n; ++start) {
        if (topo.indegree[start] == 0 || color[start] != 0) continue;
        color[start] = 1;
        stack.push_back({start, 0});
        while (!stack.empty()) {
            auto& top       = stack.back();
            const auto v    = top.node;
            const auto& adj = topo.outgoing[v];
            if (top.cursor >= adj.size()) {
                color[v] = 2;
                stack.pop_back();
                continue;
            }
            const auto u = adj[top.cursor++];
            if (topo.indegree[u] == 0) continue;
            if (color[u] == 1) {
                std::vector<NodeLabel> path;
                path.push_back(topo.labels[u]);
                std::vector<std::uint32_t> tail;
                for (std::uint32_t cur = v; cur != u; cur = parent[cur]) {
                    tail.push_back(cur);
                }
                for (auto it = tail.rbegin(); it != tail.rend(); ++it) {
                    path.push_back(topo.labels[*it]);
                }
                path.push_back(topo.labels[u]);
                return path;
            }
            if (color[u] == 0) {
                color[u]  = 1;
                parent[u] = v;
                stack.push_back({u, 0});
            }
        }
    }
    return std::nullopt;
}
}  // namespace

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
            } else if constexpr (std::same_as<E, TopologyError::MissingEdge>) {
                return std::format("edge '{}' -> '{}' does not exist", err.from.to_string(), err.to.to_string());
            } else if constexpr (std::same_as<E, TopologyError::Frozen>) {
                return "cannot mutate a frozen FrameGraph";
            } else {
                std::string joined;
                for (std::size_t i = 0; i < err.path.size(); ++i) {
                    if (i > 0) joined += " -> ";
                    joined += err.path[i].to_string();
                }
                if (err.graph_path.empty()) {
                    return std::format("cycle detected: {}", joined);
                }
                return std::format("cycle detected in {}: {}", format_graph_path(err.graph_path), joined);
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

struct FrameGraph::Impl {
    struct NodeEntry {
        NodeLabel label;
        std::unique_ptr<Node> node;
        std::uint64_t order         = 0;
        std::uint32_t scratch_index = 0;
    };

    struct Edge {
        NodeLabel from;
        NodeLabel to;
        friend bool operator==(const Edge&, const Edge&) noexcept = default;
    };

    struct SubGraphEntry {
        GraphLabel label;
        std::unique_ptr<FrameGraph> graph;
    };

    std::unordered_map<NodeLabel, NodeEntry> nodes;
    std::uint64_t next_order = 0;
    std::vector<Edge> edges;
    std::vector<SubGraphEntry> sub_graphs;
    bool dirty = false;
    std::optional<TopologyError> last_error;
    std::vector<NodeLabel> cached_order;

    std::expected<void, TopologyError> add_node(NodeLabel label, std::unique_ptr<Node> node) {
        if (!node) return std::unexpected(TopologyError::NullNode{label});
        if (nodes.contains(label)) return std::unexpected(TopologyError::DuplicateNode{label});
        nodes.try_emplace(label, NodeEntry{
                                     .label = label,
                                     .node  = std::move(node),
                                     .order = next_order++,
                                 });
        dirty = true;
        return {};
    }

    auto find_sub_graph(GraphLabel label) noexcept {
        return std::ranges::find(sub_graphs, label, &SubGraphEntry::label);
    }
    auto find_sub_graph(GraphLabel label) const noexcept {
        return std::ranges::find(sub_graphs, label, &SubGraphEntry::label);
    }
};

const char* InvalidFrameGraphMove::what() const noexcept {
    switch (reason_) {
        case Reason::AncestorIntoDescendant:
            return "cannot move-assign an ancestor FrameGraph into its own descendant";
        case Reason::FrozenGraph:
            return "cannot move-assign a frozen FrameGraph";
    }
    return "invalid FrameGraph move";
}

FrameGraph::FrameGraph() noexcept = default;

FrameGraph::~FrameGraph() = default;

FrameGraph::FrameGraph(FrameGraph&&) noexcept = default;

bool FrameGraph::contains_descendant(const FrameGraph* target) const noexcept {
    if (!impl_) return false;
    for (const auto& sub : impl_->sub_graphs) {
        if (sub.graph.get() == target || sub.graph->contains_descendant(target)) {
            return true;
        }
    }
    return false;
}

FrameGraph& FrameGraph::operator=(FrameGraph&& other) {
    if (this == &other) return *this;
    if (frozen_ || other.frozen_) {
        throw InvalidFrameGraphMove{InvalidFrameGraphMove::Reason::FrozenGraph};
    }
    if (other.contains_descendant(this)) {
        throw InvalidFrameGraphMove{InvalidFrameGraphMove::Reason::AncestorIntoDescendant};
    }
    auto next = std::move(other.impl_);
    auto old  = std::exchange(impl_, std::move(next));
    (void)old;
    return *this;
}

FrameGraph::Impl& FrameGraph::ensure_impl() {
    if (!impl_) impl_ = std::make_unique<Impl>();
    return *impl_;
}

std::expected<void, TopologyError> FrameGraph::add_node(NodeLabel label, std::unique_ptr<Node> node) {
    if (frozen_) return std::unexpected(TopologyError::Frozen{});
    if (!node) return std::unexpected(TopologyError::NullNode{label});
    return ensure_impl().add_node(label, std::move(node));
}

std::expected<void, TopologyError> FrameGraph::remove_node(NodeLabel label) {
    if (frozen_) return std::unexpected(TopologyError::Frozen{});
    if (!impl_) return std::unexpected(TopologyError::MissingNode{label});
    auto it = impl_->nodes.find(label);
    if (it == impl_->nodes.end()) return std::unexpected(TopologyError::MissingNode{label});
    std::erase_if(impl_->edges, [&](const Impl::Edge& e) { return e.from == label || e.to == label; });
    impl_->nodes.erase(it);
    impl_->dirty = true;
    return {};
}

std::expected<void, TopologyError> FrameGraph::add_edge(NodeLabel from, NodeLabel to) {
    if (frozen_) return std::unexpected(TopologyError::Frozen{});
    if (!impl_ || !impl_->nodes.contains(from)) return std::unexpected(TopologyError::MissingNode{from});
    if (!impl_->nodes.contains(to)) return std::unexpected(TopologyError::MissingNode{to});
    if (std::ranges::contains(impl_->edges, Impl::Edge{from, to})) {
        return std::unexpected(TopologyError::DuplicateEdge{from, to});
    }
    impl_->edges.push_back(Impl::Edge{from, to});
    impl_->dirty = true;
    return {};
}

std::expected<void, TopologyError> FrameGraph::remove_edge(NodeLabel from, NodeLabel to) {
    if (frozen_) return std::unexpected(TopologyError::Frozen{});
    if (!impl_ || !impl_->nodes.contains(from)) return std::unexpected(TopologyError::MissingNode{from});
    if (!impl_->nodes.contains(to)) return std::unexpected(TopologyError::MissingNode{to});
    auto it = std::ranges::find(impl_->edges, Impl::Edge{from, to});
    if (it == impl_->edges.end()) return std::unexpected(TopologyError::MissingEdge{from, to});
    impl_->edges.erase(it);
    impl_->dirty = true;
    return {};
}

bool FrameGraph::contains_node(NodeLabel label) const noexcept { return impl_ && impl_->nodes.contains(label); }

std::size_t FrameGraph::node_count() const noexcept { return impl_ ? impl_->nodes.size() : 0; }

bool FrameGraph::contains_edge(NodeLabel from, NodeLabel to) const noexcept {
    return impl_ && std::ranges::contains(impl_->edges, Impl::Edge{from, to});
}

std::size_t FrameGraph::edge_count() const noexcept { return impl_ ? impl_->edges.size() : 0; }

std::expected<std::reference_wrapper<FrameGraph>, TopologyError> FrameGraph::add_sub_graph(GraphLabel label) {
    if (frozen_) return std::unexpected(TopologyError::Frozen{});
    auto& impl = ensure_impl();
    if (impl.find_sub_graph(label) != impl.sub_graphs.end()) {
        return std::unexpected(TopologyError::DuplicateSubGraph{label});
    }
    auto child    = std::make_unique<FrameGraph>();
    auto* raw_ptr = child.get();
    impl.sub_graphs.push_back(Impl::SubGraphEntry{label, std::move(child)});
    return std::ref(*raw_ptr);
}

std::optional<std::reference_wrapper<FrameGraph>> FrameGraph::get_sub_graph(GraphLabel label) noexcept {
    if (!impl_) return std::nullopt;
    auto it = impl_->find_sub_graph(label);
    if (it == impl_->sub_graphs.end()) return std::nullopt;
    return std::ref(*it->graph);
}

std::optional<std::reference_wrapper<const FrameGraph>> FrameGraph::get_sub_graph(GraphLabel label) const noexcept {
    if (!impl_) return std::nullopt;
    auto it = impl_->find_sub_graph(label);
    if (it == impl_->sub_graphs.end()) return std::nullopt;
    return std::cref(*it->graph);
}

bool FrameGraph::contains_sub_graph(GraphLabel label) const noexcept {
    return impl_ && impl_->find_sub_graph(label) != impl_->sub_graphs.end();
}

std::size_t FrameGraph::sub_graph_count() const noexcept { return impl_ ? impl_->sub_graphs.size() : 0; }

std::expected<void, TopologyError> FrameGraph::remove_sub_graph(GraphLabel label) {
    if (frozen_) return std::unexpected(TopologyError::Frozen{});
    if (!impl_) return std::unexpected(TopologyError::MissingSubGraph{label});
    auto it = impl_->find_sub_graph(label);
    if (it == impl_->sub_graphs.end()) return std::unexpected(TopologyError::MissingSubGraph{label});
    impl_->sub_graphs.erase(it);
    return {};
}

std::expected<void, TopologyError> FrameGraph::validate_local() {
    if (!impl_) return {};
    if (!impl_->dirty) {
        if (impl_->last_error) return std::unexpected(*impl_->last_error);
        return {};
    }

    std::vector<Impl::NodeEntry*> ordered;
    ordered.reserve(impl_->nodes.size());
    for (auto& [_, entry] : impl_->nodes) {
        ordered.push_back(&entry);
    }
    std::ranges::sort(ordered, {}, &Impl::NodeEntry::order);

    const auto n = ordered.size();
    IndexedTopology topo;
    topo.labels.reserve(n);
    topo.outgoing.resize(n);
    topo.indegree.assign(n, 0);

    for (std::size_t i = 0; i < n; ++i) {
        ordered[i]->scratch_index = static_cast<std::uint32_t>(i);
        topo.labels.push_back(ordered[i]->label);
    }
    for (const auto& edge : impl_->edges) {
        const auto from_idx = impl_->nodes.at(edge.from).scratch_index;
        const auto to_idx   = impl_->nodes.at(edge.to).scratch_index;
        topo.outgoing[from_idx].push_back(to_idx);
        ++topo.indegree[to_idx];
    }
    for (auto& adj : topo.outgoing) {
        std::ranges::sort(adj);
    }

    std::priority_queue<std::uint32_t, std::vector<std::uint32_t>, std::greater<>> ready;
    for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(n); ++i) {
        if (topo.indegree[i] == 0) ready.push(i);
    }

    std::vector<NodeLabel> sorted;
    sorted.reserve(n);
    while (!ready.empty()) {
        const auto v = ready.top();
        ready.pop();
        sorted.push_back(topo.labels[v]);
        for (const auto u : topo.outgoing[v]) {
            if (--topo.indegree[u] == 0) ready.push(u);
        }
    }

    if (sorted.size() == n) {
        impl_->cached_order = std::move(sorted);
        impl_->last_error.reset();
        impl_->dirty = false;
        return {};
    }

    auto cycle_path = find_cycle_witness(topo).value_or(std::vector<NodeLabel>{});
    impl_->cached_order.clear();
    impl_->last_error = TopologyError::Cycle{{}, std::move(cycle_path)};
    impl_->dirty      = false;
    return std::unexpected(*impl_->last_error);
}

std::expected<void, TopologyError> FrameGraph::validate_topology() {
    if (auto local = validate_local(); !local) return local;
    if (!impl_) return {};
    for (const auto& sub : impl_->sub_graphs) {
        if (auto res = sub.graph->validate_topology(); !res) {
            auto err = std::move(res).error();
            if (auto* cycle = std::get_if<TopologyError::Cycle>(&err.data)) {
                cycle->graph_path.insert(cycle->graph_path.begin(), sub.label);
            }
            return std::unexpected(std::move(err));
        }
    }
    return {};
}

std::expected<std::span<const NodeLabel>, TopologyError> FrameGraph::topological_order() {
    auto valid = validate_topology();
    if (!valid) return std::unexpected(std::move(valid).error());
    if (!impl_) return std::span<const NodeLabel>{};
    return std::span<const NodeLabel>(impl_->cached_order);
}

void FrameGraph::set_tree_frozen(bool state) noexcept {
    frozen_ = state;
    if (!impl_) return;
    for (const auto& sub : impl_->sub_graphs) {
        sub.graph->set_tree_frozen(state);
    }
}

void FrameGraph::prepare_tree(ecs::World& world) {
    if (!impl_) return;
    for (const NodeLabel label : impl_->cached_order) {
        impl_->nodes.at(label).node->prepare(world);
    }
    for (const auto& sub : impl_->sub_graphs) {
        sub.graph->prepare_tree(world);
    }
}

std::expected<void, detail::RunError> FrameGraph::run_root_impl(ecs::World& world) {
    if (frozen_) return std::unexpected(TopologyError{TopologyError::Frozen{}});

    if (auto valid = validate_topology(); !valid) {
        return std::unexpected(std::move(valid).error());
    }

    struct FreezeGuard {
        FrameGraph& root;
        explicit FreezeGuard(FrameGraph& graph) noexcept : root(graph) { root.set_tree_frozen(true); }
        ~FreezeGuard() { root.set_tree_frozen(false); }
        FreezeGuard(const FreezeGuard&)            = delete;
        FreezeGuard& operator=(const FreezeGuard&) = delete;
    };
    FreezeGuard freeze(*this);

    prepare_tree(world);

    if (!impl_) return {};

    GraphContext graph_ctx(std::nullopt);
    RenderContext render_ctx;
    const ecs::World& readonly_world = world;
    for (const NodeLabel label : impl_->cached_order) {
        if (auto res = impl_->nodes.at(label).node->run(graph_ctx, render_ctx, readonly_world); !res) {
            return std::unexpected(detail::RunError{detail::NodeFailed{label, std::move(res).error()}});
        }
    }
    return {};
}

namespace detail {
std::string to_string(const RunError& error) {
    return std::visit(
        [](const auto& err) -> std::string {
            using E = std::decay_t<decltype(err)>;
            if constexpr (std::same_as<E, TopologyError>) {
                return graph::to_string(err);
            } else {
                return std::format("node '{}' failed: {}", err.node.to_string(), graph::to_string(err.cause));
            }
        },
        error);
}

std::expected<void, RunError> run_root(FrameGraph& root, ecs::World& world) { return root.run_root_impl(world); }
}  // namespace detail

}  // namespace epix::render::graph
