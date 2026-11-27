#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <deque>
#include <exception>
#include <exec/async_scope.hpp>
#include <exec/split.hpp>
#include <exec/static_thread_pool.hpp>
#include <exec/variant_sender.hpp>
#include <format>
#include <memory_resource>
#include <mutex>
#include <span>
#include <thread>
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
auto graph_scheduler(std::size_t worker) {
    static exec::static_thread_pool workers{std::clamp(std::thread::hardware_concurrency(), 2u, 8u)};
    return workers.get_scheduler_on_thread(worker);
}

auto share_execution(STDEXEC::task<void> task, std::size_t worker, bool inline_start) {
    using Scheduled = decltype(STDEXEC::starts_on(graph_scheduler(worker), std::move(task)));
    using Work      = exec::variant_sender<STDEXEC::task<void>, Scheduled>;
    return exec::split(inline_start ? Work{std::move(task)}
                                    : Work{STDEXEC::starts_on(graph_scheduler(worker), std::move(task))},
                       STDEXEC::prop{STDEXEC::get_start_scheduler, STDEXEC::inline_scheduler{}});
}
using SharedExecution = decltype(share_execution(std::declval<STDEXEC::task<void>>(), 0, false));

struct Wait;

struct Execution {
    const Lookup& scope;
    const NodeState& definition;
    const std::size_t worker;
    std::vector<std::optional<SlotValue>> slots;
    std::expected<void, RunError> result;
    std::exception_ptr exception;
    // Only the node acquires an encoder. Parallel graph requests can all end the same section.
    std::atomic<wgpu::CommandEncoder*> encoder{nullptr};
    // These fields are protected by Evaluation::mutex.
    std::optional<SharedExecution> work;
    Wait* waits = nullptr;
    // Publish result, slots and exception together. The completed fast path needs no write lock.
    std::atomic<bool> complete{false};

    bool is_complete() const noexcept { return complete.load(std::memory_order_acquire); }
    void mark_complete() noexcept { complete.store(true, std::memory_order_release); }

    Execution(const Lookup& scope, const NodeState& definition, std::size_t worker)
        : scope(scope), definition(definition), worker(worker) {}

    NodeLocation location() const { return scope.location(definition.label); }
    SlotValue slot_value(std::size_t index) const { return slots[index].value_or(SlotValue::absent()); }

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

template <typename T = void>
STDEXEC::task<std::expected<T, RunError>> failed_request(Execution& caller, RunError error) {
    caller.encoder.store(nullptr, std::memory_order_relaxed);
    co_return std::unexpected(std::move(error));
}

// A wait lives in its calling coroutine. Keeping it linked there avoids an
// allocation and lets duplicate requests to the same producer unlink independently.
struct Wait {
    explicit Wait(std::mutex& mutex) : mutex(mutex) {}
    Wait(const Wait&) = delete;
    Wait& operator=(const Wait&) = delete;

    void link(Execution& caller, Execution& producer) noexcept {
        dependency = &producer;
        previous = &caller.waits;
        next = caller.waits;
        if (next) next->previous = &this->next;
        caller.waits = this;
    }

    ~Wait() {
        if (!dependency) return;
        std::lock_guard lock(mutex);
        *previous = next;
        if (next) next->previous = previous;
    }

    std::mutex& mutex;
    Execution* dependency = nullptr;
    Wait* next = nullptr;
    Wait** previous = nullptr;
};

struct Evaluation {
    struct NodeRef {
        const Lookup& scope;
        const NodeState& definition;
    };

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
        : world(world), root{nullptr, {}, std::nullopt, &graph} {}

    const ecs::World& world;
    Lookup root;
    // Protects the arena, the live wait graph, and insertion into the recording list.
    // Start senders and make GPU calls outside the lock.
    std::mutex mutex;
    // Inline storage for the maps and the first few execution records.
    alignas(std::max_align_t) std::array<std::byte, 1024> initial_memory;
    std::pmr::monotonic_buffer_resource memory{initial_memory.data(), initial_memory.size()};
    std::pmr::unordered_set<Lookup, Lookup::Hash> children{&memory};
    std::pmr::unordered_map<Key, Execution, Hash> records{&memory};
    // Insertion orders the sections. The deque keeps borrowed encoder references stable
    // while other nodes append, and the host drains it after joining all work.
    std::pmr::deque<wgpu::CommandEncoder> encoders{&memory};

    const wgpu::CommandEncoder& acquire_encoder(Execution& execution) {
        if (const auto* encoder = execution.encoder.load(std::memory_order_relaxed)) return *encoder;
        auto encoder = world.resource<wgpu::Device>().createCommandEncoder();
        std::lock_guard lock(mutex);
        auto& section = encoders.emplace_back(std::move(encoder));
        execution.encoder.store(&section, std::memory_order_relaxed);
        return section;
    }

    const Lookup& child(const Lookup& parent, GraphLabel label, std::optional<ecs::Entity> view) {
        // References remain valid across rehash while scopes and tasks borrow them.
        std::lock_guard lock(mutex);
        const auto [it, inserted] = children.insert(Lookup{&parent, label, view});
        if (inserted && parent.graph) {
            if (auto graph = parent.graph->get_sub_graph(label)) it->graph = &graph->get();
        }
        return *it;
    }

    // The caller holds mutex, or is making a host request with no work in flight.
    Execution& record(NodeRef target) {
        const auto& [scope, def] = target;
        return records.try_emplace({&def, scope.view}, scope, def, records.size()).first->second;
    }

    // Existing waits form a DAG. A new caller -> dependency edge is a cycle only
    // if the dependency already reaches the caller; a shared producer is normal.
    static std::optional<RunError> find_cycle(Execution& caller, Execution& dependency) {
        if (&caller != &dependency && !dependency.waits) return std::nullopt;
        std::vector<Execution*> pending{&dependency};
        std::unordered_map<Execution*, Execution*> previous{{&dependency, nullptr}};
        for (std::size_t i = 0; i < pending.size(); ++i) {
            auto* current = pending[i];
            if (current == &caller) {
                RunError::Cycle cycle;
                for (auto* node = current; node; node = previous.at(node))
                    cycle.path.push_back(node->location());
                std::ranges::reverse(cycle.path);
                auto location = dependency.location();
                cycle.path.push_back(location);
                return RunError{std::move(cycle), std::move(location)};
            }
            for (auto* wait = current->waits; wait; wait = wait->next) {
                auto* next = wait->dependency;
                if (!next->is_complete() && previous.try_emplace(next, current).second) pending.push_back(next);
            }
        }
        return std::nullopt;
    }

    template <typename T = void>
    STDEXEC::task<std::expected<T, RunError>>
    await_node(NodeRef target, Execution& caller, std::size_t slot = 0) {
        caller.encoder.store(nullptr, std::memory_order_relaxed);

        Wait wait{mutex};
        std::optional<SharedExecution> work;
        Execution* dependency;
        {
            std::lock_guard lock(mutex);
            dependency = &record(target);
            if (!dependency->is_complete()) {
                if (auto cycle = find_cycle(caller, *dependency)) co_return std::unexpected(std::move(*cycle));
                work = share(*dependency);
                wait.link(caller, *dependency);
            }
        }
        if (work) {
            // A task already resumes on its start scheduler. Do not queue a second hop here.
            co_await STDEXEC::unstoppable(std::move(*work));
        }
        if (const auto& status = dependency->status(); !status) co_return std::unexpected(status.error());
        if constexpr (std::same_as<T, void>)
            co_return std::expected<void, RunError>{};
        else
            co_return dependency->slot_value(slot);
    }

    // Called under mutex. Roots and coroutine dependencies share the same operation.
    const SharedExecution& share(Execution& execution, bool inline_start = false) {
        if (!execution.work)
            execution.work.emplace(share_execution(execute(execution), execution.worker, inline_start));
        return *execution.work;
    }

    STDEXEC::task<void> execute(Execution& r, const NodeState* satisfied = nullptr) {
        try {
            for (const auto* predecessor : r.definition.predecessors) {
                if (predecessor == satisfied) continue;
                auto done = co_await await_node(NodeRef{r.scope, *predecessor}, r);
                if (!done) {
                    r.result = std::unexpected(std::move(done).error());
                    break;
                }
            }
            if (r.result) {
                r.slots.resize(r.definition.outputs.size());
                GraphContext context{*this, r.scope, r};
                RenderContext render{*this, r};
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
        r.encoder.store(nullptr, std::memory_order_relaxed);
        r.mark_complete();
    }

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

    struct SlotRequest {
        NodeRef producer;
        std::size_t index;
    };

    std::expected<SlotRequest, RunError> resolve_slot(const Lookup& start, NodeLabel node, std::string_view slot) const {
        auto target = resolve(start, node);
        if (!target) return std::unexpected(std::move(target).error());
        const auto& [scope, def] = *target;
        const auto output = std::ranges::find(def.outputs, slot, &SlotInfo::name);
        if (output == def.outputs.end())
            return std::unexpected(
                RunError{RunError::InvalidSlot{RunError::InvalidSlot::Reason::Unknown, std::string(slot)},
                         scope.location(node)});
        return SlotRequest{*target, static_cast<std::size_t>(output - def.outputs.begin())};
    }

    STDEXEC::task<std::expected<void, RunError>> run_chain(std::span<Execution* const> pending) {
        const NodeState* previous = nullptr;
        for (auto* execution : pending) {
            // This root has a direct edge from the preceding successful root.
            if (!execution->is_complete()) co_await execute(*execution, previous);
            if (const auto& status = execution->status(); !status) co_return status;
            previous = &execution->definition;
        }
        co_return std::expected<void, RunError>{};
    }

    std::expected<void, RunError> run_parallel(std::span<Execution* const> pending) {
        exec::async_scope scope;
        std::atomic_size_t next{0};
        std::exception_ptr launch_error;
        auto launch = [&]() noexcept {
            try {
                for (;;) {
                    const auto index = next.fetch_add(1, std::memory_order_relaxed);
                    if (index >= pending.size()) return;
                    auto& execution = *pending[index];
                    if (execution.is_complete()) continue;
                    std::optional<SharedExecution> work;
                    {
                        std::lock_guard lock(mutex);
                        if (!execution.is_complete()) work = share(execution, true);
                    }
                    if (work)
                        scope.spawn(STDEXEC::unstoppable(std::move(*work)) |
                                    STDEXEC::upon_error([this, &execution](std::exception_ptr error) noexcept {
                                        std::lock_guard lock(mutex);
                                        execution.exception = std::move(error);
                                        execution.mark_complete();
                                    }));
                }
            } catch (...) {
                std::lock_guard lock(mutex);
                if (!launch_error) launch_error = std::current_exception();
            }
        };
        // Dispatch a launcher once. Roots start inline on either launcher and
        // can suspend on the existing dependency scheduler without blocking it.
        scope.spawn(STDEXEC::schedule(graph_scheduler(1)) | STDEXEC::then(launch));
        launch();
        (void)STDEXEC::sync_wait(scope.on_empty());
        if (launch_error) std::rethrow_exception(launch_error);
        for (const auto* execution : pending) {
            if (!execution->is_complete()) return std::unexpected(RunError{RunError::Stopped{}, execution->location()});
            if (const auto& status = execution->status(); !status) return status;
        }
        return {};
    }

    std::expected<void, RunError> run_pending(std::span<Execution* const> pending, bool is_chain) {
        if (pending.empty()) return {};
        if (pending.size() == 1) return run_sync(*pending.front());
        if (!is_chain) return run_parallel(pending);
        auto result = STDEXEC::sync_wait(run_chain(pending));
        if (!result) return std::unexpected(RunError{RunError::Stopped{}});
        return std::move(std::get<0>(*result));
    }

    std::expected<void, RunError> run_all() {
        const auto* impl = root.graph->impl_.get();
        if (!impl || impl->prepare_order.empty()) return {};
        if (impl->prepare_order.size() == 1) return run_sync(record({root, *impl->prepare_order.front()}));

        if (records.empty()) records.reserve(impl->prepare_order.size());
        std::vector<Execution*> pending;
        const Execution* failure = nullptr;
        bool is_chain = true;
        for (const auto* node : impl->prepare_order) {
            auto& execution = record({root, *node});
            if (execution.is_complete()) {
                if (!execution.result || execution.exception) {
                    // Still run the earlier requests; a known failure terminates this traversal.
                    failure = &execution;
                    break;
                }
                continue;
            }
            // This shortcut only recognizes roots already ordered by direct edges.
            // It does not compute an order or need to know about dynamic dependencies.
            if (is_chain && !pending.empty())
                is_chain = std::ranges::contains(node->predecessors, &pending.back()->definition);
            if (pending.empty()) pending.reserve(impl->prepare_order.size());
            pending.push_back(&execution);
        }
        if (auto result = run_pending(pending, is_chain); !result || !failure) return result;
        return failure->status();
    }

    std::expected<void, RunError> run_sync(Execution& execution) {
        // Host requests are sequential. Keep the entry point on the caller; only
        // demanded producers need a worker and a sender shared by their waiters.
        if (!execution.is_complete() && !STDEXEC::sync_wait(execute(execution)))
            return std::unexpected(RunError{RunError::Stopped{}});
        return execution.status();
    }
};
}  // namespace detail

const wgpu::CommandEncoder& RenderContext::command_encoder() { return eval_.acquire_encoder(execution_); }

RunnerContext::RunnerContext(const FrameGraph& graph, const ecs::World& world)
    : eval_(std::make_unique<detail::Evaluation>(graph, world)) {}
RunnerContext::~RunnerContext() = default;
std::vector<wgpu::CommandBuffer> RunnerContext::finish_commands() {
    std::vector<wgpu::CommandBuffer> commands;
    commands.reserve(eval_->encoders.size());
    for (auto& encoder : eval_->encoders) commands.push_back(encoder.finish());
    eval_->encoders.clear();
    return commands;
}

RunnerContext::Scope RunnerContext::subgraph(GraphLabel g, std::optional<ecs::Entity> v) & {
    return {*eval_, eval_->child(eval_->root, g, v)};
}
std::expected<void, RunError> RunnerContext::run_node(NodeLabel n) { return Scope{*eval_, eval_->root}.run_node(n); }
std::expected<void, RunError> RunnerContext::run_all() { return eval_->run_all(); }
std::expected<SlotValue, RunError> RunnerContext::get_slot(NodeLabel n, std::string s) {
    return Scope{*eval_, eval_->root}.get_slot(n, std::move(s));
}
RunnerContext::Scope RunnerContext::Scope::subgraph(GraphLabel g, std::optional<ecs::Entity> v) const {
    return {eval_, eval_.child(lookup_, g, v)};
}
std::expected<void, RunError> RunnerContext::Scope::run_node(NodeLabel n) const {
    auto node = eval_.resolve(lookup_, n);
    if (!node) return std::unexpected(std::move(node).error());
    return eval_.run_sync(eval_.record(*node));
}
std::expected<SlotValue, RunError> RunnerContext::Scope::get_slot(NodeLabel n, std::string s) const {
    auto request = eval_.resolve_slot(lookup_, n, s);
    if (!request) return std::unexpected(std::move(request).error());
    auto& producer = eval_.record(request->producer);
    return eval_.run_sync(producer).transform([&] { return producer.slot_value(request->index); });
}
GraphContext GraphContext::subgraph(GraphLabel g, std::optional<ecs::Entity> v) const {
    return {eval_, eval_.child(lookup_, g, v), execution_};
}
// Ordinary forwarding functions: the task does not borrow the temporary GraphContext's this.
STDEXEC::task<std::expected<void, RunError>> GraphContext::run_node(NodeLabel n) const {
    auto target = eval_.resolve(lookup_, n);
    if (!target) return detail::failed_request(execution_, std::move(target).error());
    return eval_.await_node(*target, execution_);
}
STDEXEC::task<std::expected<SlotValue, RunError>> GraphContext::get_slot(NodeLabel n, std::string s) const {
    // Resolve the slot name now; the task only needs the index and stable node definition.
    auto request = eval_.resolve_slot(lookup_, n, s);
    if (!request) return detail::failed_request<SlotValue>(execution_, std::move(request).error());
    return eval_.await_node<SlotValue>(request->producer, execution_, request->index);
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
    } else if (!((it->type == SlotType::Buffer && std::holds_alternative<wgpu::Buffer>(value.data)) ||
                 (it->type == SlotType::TextureView && std::holds_alternative<wgpu::TextureView>(value.data)) ||
                 (it->type == SlotType::Entity && std::holds_alternative<ecs::Entity>(value.data)))) {
        return std::unexpected(r.slot_error(Reason::WrongType, name));
    }
    const auto* buffer = std::get_if<wgpu::Buffer>(&value.data);
    const auto* texture = std::get_if<wgpu::TextureView>(&value.data);
    if ((buffer && !*buffer) || (texture && !*texture))
        return std::unexpected(r.slot_error(Reason::NullResource, name));
    target = std::move(value);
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
                    case R::NullResource:
                        return "output resource handle is null: " + e.name;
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
