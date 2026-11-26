#include <algorithm>
#include <exception>
#include <format>
#include <memory_resource>
#include <unordered_map>
#include <unordered_set>

#include "graph_impl.hpp"

namespace epix::render::graph {
namespace detail {
struct Lookup {
    const Lookup* parent;
    GraphLabel label;
    std::optional<ecs::Entity> view;
    // Resolved once when the scope is inserted. Only parent, label and view identify it.
    mutable const FrameGraph* graph = nullptr;

    bool operator==(const Lookup& other) const noexcept {
        return parent == other.parent && label == other.label && view == other.view;
    }

    struct Hash {
        std::size_t operator()(const Lookup& lookup) const noexcept {
            auto hash = std::hash<const Lookup*>{}(lookup.parent);
            hash ^= std::hash<GraphLabel>{}(lookup.label) + 0x9e3779b9 + (hash << 6) + (hash >> 2);
            hash ^= std::hash<std::optional<ecs::Entity>>{}(lookup.view) + 0x9e3779b9 + (hash << 6) + (hash >> 2);
            return hash;
        }
    };

    std::vector<GraphLabel> path() const {
        std::vector<GraphLabel> labels;
        for (auto* p = this; p->parent; p = p->parent) labels.push_back(p->label);
        std::ranges::reverse(labels);
        return labels;
    }

    NodeLocation location(NodeLabel node) const { return {path(), view, node}; }
};
struct Execution {
    enum class State { Pending, Running, Complete };

    const Lookup& scope;
    const NodeState& definition;
    std::pmr::vector<std::optional<SlotValue>> slots;
    std::expected<void, RunError> result;
    std::exception_ptr exception;
    State state = State::Pending;

    Execution(const Lookup& scope, const NodeState& definition, std::pmr::memory_resource* memory)
        : scope(scope), definition(definition), slots(memory) {}

    bool pending() const noexcept { return state == State::Pending; }

    NodeLocation location() const { return scope.location(definition.label); }
    RunError slot_error(RunError::InvalidSlot::Reason reason, std::string_view name) const {
        return {RunError::InvalidSlot{reason, std::string(name)}, location()};
    }

    const std::expected<void, RunError>& status() const {
        if (exception) std::rethrow_exception(exception);
        return result;
    }

    std::expected<void, RunError> validate_slots() const {
        const auto& outputs = definition.outputs;
        for (std::size_t i = 0; i < outputs.size(); ++i) {
            if (!outputs[i].optional && !slots[i])
                return std::unexpected(slot_error(RunError::InvalidSlot::Reason::Unpublished, outputs[i].name));
        }
        return {};
    }
};

// Serial demand: each live consumer can have one outstanding dependency. The stack is
// exactly that chain, including explicit predecessors. No locks or graph-wide prepass.
struct Evaluation {
    struct Key {
        const NodeState* definition;
        std::optional<ecs::Entity> view;
        bool operator==(const Key&) const = default;
    };
    struct Hash {
        std::size_t operator()(const Key& key) const noexcept {
            return std::hash<const NodeState*>{}(key.definition) ^
                   (std::hash<std::optional<ecs::Entity>>{}(key.view) << 1);
        }
    };
    Evaluation(const FrameGraph& graph, const ecs::World& world)
        : render(world), world(world), root{nullptr, {}, std::nullopt, &graph} {}

    RenderContext render;
    const ecs::World& world;
    Lookup root;
    // Scopes, records, and their slot arrays all live until the evaluation ends.
    std::pmr::monotonic_buffer_resource memory;
    std::pmr::unordered_set<Lookup, Lookup::Hash> children{&memory};
    std::pmr::unordered_map<Key, Execution, Hash> records{&memory};
    // Each link lives in the coroutine executing that node.
    struct Call {
        Execution& record;
        const Call* parent;
    };
    const Call* active = nullptr;

    const Lookup& child(const Lookup& parent, GraphLabel label, std::optional<ecs::Entity> view) {
        // References remain valid across rehash while scopes and tasks borrow them.
        const auto [it, inserted] = children.insert(Lookup{&parent, label, view});
        if (inserted && parent.graph) {
            if (auto graph = parent.graph->get_sub_graph(label)) it->graph = &graph->get();
        }
        return *it;
    }

    std::expected<Execution*, RunError> request(const Lookup& scope, const NodeState& def) {
        // Records keep their addresses while dependencies insert more records.
        auto& r = records.try_emplace({&def, scope.view}, scope, def, &memory).first->second;
        if (r.state != Execution::State::Running) return &r;

        RunError::Cycle cycle;
        for (auto* p = active; p; p = p->parent) {
            cycle.path.push_back(p->record.location());
            if (&p->record == &r) break;
        }
        std::ranges::reverse(cycle.path);
        auto location = r.location();
        cycle.path.push_back(location);
        return std::unexpected(RunError{std::move(cycle), std::move(location)});
    }

    STDEXEC::task<void> execute(Execution& r) {
        // Creating the task can fail before execution starts; such a record is still pending.
        r.state = Execution::State::Running;
        const Call call{r, active};
        active = &call;
        try {
            for (const auto* predecessor : r.definition.predecessors) {
                Execution* dependency;
                if (auto requested = request(r.scope, *predecessor); requested) {
                    dependency = *requested;
                } else {
                    r.result = std::unexpected(std::move(requested).error());
                    break;
                }
                if (dependency->pending()) co_await execute(*dependency);
                if (const auto& done = dependency->status(); !done) {
                    r.result = done;
                    break;
                }
            }
            if (r.result) {
                r.slots.resize(r.definition.outputs.size());
                GraphContext context{*this, r.scope, r};
                auto done = co_await STDEXEC::stopped_as_optional(
                    std::as_const(*r.definition.node).run(context, render, world, r.scope.view));
                if (!done) {
                    r.result = std::unexpected(RunError{RunError::Stopped{}, r.location()});
                } else if (!*done) {
                    auto error = std::move(*done).error();
                    if (!error.location) error.location = r.location();
                    r.result = std::unexpected(std::move(error));
                } else {
                    r.result = r.validate_slots();
                }
            }
        } catch (...) {
            // Subsequent requests must see the original exception, just as with a returned error.
            r.exception = std::current_exception();
        }
        active  = call.parent;
        r.state = Execution::State::Complete;
    }

    struct NodeRef {
        const Lookup& scope;
        const NodeState& definition;
    };

    std::expected<NodeRef, RunError> resolve(const Lookup& start, NodeLabel node) const {
        if (!start.graph) {
            auto location = start.location(node);
            RunError::MissingSubGraph error{location.graph_path};
            return std::unexpected(RunError{std::move(error), std::move(location)});
        }
        for (auto* p = &start; p; p = p->parent) {
            const auto* impl = p->graph->impl_.get();
            if (!impl) continue;
            if (const auto* definition = impl->find_node(node)) return NodeRef{*p, *definition};
        }
        return std::unexpected(RunError{RunError::MissingNode{}, start.location(node)});
    }

    std::expected<Execution*, RunError> request_node(const Lookup& start, NodeLabel node) {
        auto target = resolve(start, node);
        if (!target) return std::unexpected(std::move(target).error());
        return request(target->scope, target->definition);
    }

    struct SlotRequest {
        Execution* producer;
        std::size_t index;

        SlotValue value() const { return producer->slots[index].value_or(SlotValue::absent()); }
    };

    std::expected<SlotRequest, RunError> request_slot(const Lookup& start, NodeLabel node, std::string_view slot) {
        auto target = resolve(start, node);
        if (!target) return std::unexpected(std::move(target).error());
        const auto& [scope, def] = *target;
        const auto output = std::ranges::find(def.outputs, slot, &SlotInfo::name);
        if (output == def.outputs.end())
            return std::unexpected(
                RunError{RunError::InvalidSlot{RunError::InvalidSlot::Reason::Unknown, std::string(slot)},
                         scope.location(node)});
        auto record = request(scope, def);
        if (!record) return std::unexpected(std::move(record).error());
        return SlotRequest{*record, static_cast<std::size_t>(output - def.outputs.begin())};
    }

    std::expected<void, RunError> run_sync(Execution& execution) {
        // A completed request needs neither a coroutine frame nor a sync_wait loop.
        if (execution.pending() && !STDEXEC::sync_wait(execute(execution)))
            return std::unexpected(RunError{RunError::Stopped{}});
        return execution.status();
    }

    STDEXEC::task<std::expected<void, RunError>> run_node(const Lookup& start, NodeLabel node) {
        // Keep the record pointer across suspension; the lookup error is no longer needed.
        Execution* execution;
        if (auto record = request_node(start, node); record)
            execution = *record;
        else
            co_return std::unexpected(std::move(record).error());
        if (execution->pending()) co_await execute(*execution);
        co_return execution->status();
    }

    STDEXEC::task<std::expected<SlotValue, RunError>> get_slot(const Lookup& start, NodeLabel node, std::string slot) {
        SlotRequest request;
        if (auto found = request_slot(start, node, slot); found)
            request = *found;
        else
            co_return std::unexpected(std::move(found).error());
        if (request.producer->pending()) co_await execute(*request.producer);
        co_return request.producer->status().transform([&] { return request.value(); });
    }
};
}  // namespace detail

RunnerContext::RunnerContext(const FrameGraph& graph, const ecs::World& world)
    : eval_(std::make_unique<detail::Evaluation>(graph, world)) {}
RunnerContext::~RunnerContext() = default;
wgpu::CommandBuffer RunnerContext::finish_commands() {
    auto encoder = std::exchange(eval_->render.encoder_, {});
    if (!encoder) return {};
    return encoder.finish();
}

RunnerContext::Scope RunnerContext::subgraph(GraphLabel g, std::optional<ecs::Entity> v) & {
    return {*eval_, eval_->child(eval_->root, g, v)};
}
std::expected<void, RunError> RunnerContext::run_node(NodeLabel n) { return Scope{*eval_, eval_->root}.run_node(n); }
std::expected<SlotValue, RunError> RunnerContext::get_slot(NodeLabel n, std::string s) {
    return Scope{*eval_, eval_->root}.get_slot(n, std::move(s));
}
RunnerContext::Scope RunnerContext::Scope::subgraph(GraphLabel g, std::optional<ecs::Entity> v) const {
    return {eval_, eval_.child(lookup_, g, v)};
}
std::expected<void, RunError> RunnerContext::Scope::run_node(NodeLabel n) const {
    auto record = eval_.request_node(lookup_, n);
    if (!record) return std::unexpected(std::move(record).error());
    return eval_.run_sync(**record);
}
std::expected<SlotValue, RunError> RunnerContext::Scope::get_slot(NodeLabel n, std::string s) const {
    auto request = eval_.request_slot(lookup_, n, s);
    if (!request) return std::unexpected(std::move(request).error());
    return eval_.run_sync(*request->producer).transform([&] { return request->value(); });
}
GraphContext GraphContext::subgraph(GraphLabel g, std::optional<ecs::Entity> v) const {
    return {eval_, eval_.child(lookup_, g, v), execution_};
}
// Ordinary forwarding functions: the task does not borrow the temporary GraphContext's this.
STDEXEC::task<std::expected<void, RunError>> GraphContext::run_node(NodeLabel n) const {
    return eval_.run_node(lookup_, n);
}
STDEXEC::task<std::expected<SlotValue, RunError>> GraphContext::get_slot(NodeLabel n, std::string s) const {
    return eval_.get_slot(lookup_, n, std::move(s));
}
std::expected<void, RunError> GraphContext::set_slot(std::string_view name, SlotValue value) {
    using Reason        = RunError::InvalidSlot::Reason;
    auto& r             = execution_;
    const auto& outputs = r.definition.outputs;
    const auto it       = std::ranges::find(outputs, name, &SlotInfo::name);
    if (it == outputs.end()) return std::unexpected(r.slot_error(Reason::Unknown, name));
    auto& target = r.slots[it - outputs.begin()];
    if (target) return std::unexpected(r.slot_error(Reason::AlreadySet, name));
    if (value.is_absent()) {
        if (!it->optional) return std::unexpected(r.slot_error(Reason::RequiredAbsent, name));
    } else if (!((it->type == SlotType::Buffer && std::holds_alternative<BufferVersion>(value.data)) ||
                 (it->type == SlotType::TextureView && std::holds_alternative<TextureVersion>(value.data)) ||
                 (it->type == SlotType::Entity && std::holds_alternative<ecs::Entity>(value.data)))) {
        return std::unexpected(r.slot_error(Reason::WrongType, name));
    }
    target = value;
    return {};
}

namespace {
std::string describe(const NodeLocation& loc) {
    std::string out = "root";
    for (auto g : loc.graph_path) out += std::format("/{}", g.to_string());
    if (loc.view) out += std::format("[view {}:{}]", loc.view->index, loc.view->generation);
    return std::format("{}:{}", out, loc.node.to_string());
}
}  // namespace
std::string to_string(const RunError& error) {
    auto message = std::visit(
        [](const auto& e) -> std::string {
            using E = std::decay_t<decltype(e)>;
            if constexpr (std::same_as<E, NodeRunError>)
                return to_string(e);
            else if constexpr (std::same_as<E, RunError::MissingSubGraph>)
                return "subgraph not found";
            else if constexpr (std::same_as<E, RunError::MissingNode>)
                return "node not found";
            else if constexpr (std::same_as<E, RunError::InvalidSlot>) {
                using R = RunError::InvalidSlot::Reason;
                switch (e.reason) {
                    case R::Unknown:
                        return "unknown output: " + e.name;
                    case R::AlreadySet:
                        return "output assigned twice: " + e.name;
                    case R::WrongType:
                        return "output type mismatch: " + e.name;
                    case R::RequiredAbsent:
                        return "required output was set absent: " + e.name;
                    case R::Unpublished:
                        return "required output not published: " + e.name;
                }
                std::unreachable();
            } else if constexpr (std::same_as<E, RunError::Cycle>) {
                std::string out = "dependency cycle";
                for (const auto& loc : e.path) out += std::format(" -> {}", describe(loc));
                return out;
            } else {
                static_assert(std::same_as<E, RunError::Stopped>);
                return "node stopped";
            }
        },
        error.data);
    return error.location ? describe(*error.location) + ": " + message : message;
}
}  // namespace epix::render::graph
