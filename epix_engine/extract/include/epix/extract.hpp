#pragma once

#ifndef EPIX_CXX_MODULE
#include <algorithm>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <epix/app.hpp>
#include <epix/common.hpp>
#include <epix/ecs.hpp>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>
#endif

namespace epix::extract {
EPIX_EXPORT inline struct ExtractScheduleTag {} ExtractSchedule;

// extract creates an owning output for a matching source with no target yet.
// sync updates the existing target in place. Mut<Out>/ResMut<Out> can be read
// without marking the target changed; accepting Out& instead marks it on entry.
// Structural creation and withdrawal use target Commands, so publication still
// follows the ExtractSchedule's deferred configuration. When disabling final
// apply, apply each run's deferred buffers before extracting again on the
// same target. If a deferred producer still needs an apply boundary, Extract
// logs an error and skips the new run; it never applies old buffers itself.
//
// Specialize for a target component. A complete trait defines Source (readonly
// QueryData), Filter (stable membership Filter, not a per-run Added/Modified
// selection), and Param (readonly source SystemParam); inherit
// ExtractComponentBase for the default Filter = ecs::Filter<> and
// Param = std::tuple<>. Both hooks receive const QueryData<Source>::Item&, plus
// const SystemParam<Param>::Item& (or omit param when Param is std::tuple<>).
// Losing membership or a required Param withdraws the output; an empty optional
// input is still valid.
EPIX_EXPORT struct ExtractComponentBase {
    using Filter = ecs::Filter<>;
    using Param  = std::tuple<>;
};

EPIX_EXPORT template <typename Out>
struct ExtractComponent : ExtractComponentBase {
    using Source = ecs::Ref<Out>;
    static Out extract(const typename ecs::QueryData<Source>::Item& source)
        requires std::copy_constructible<Out> {
        return source.get();
    }
    static void sync(ecs::Mut<Out> target, const typename ecs::QueryData<Source>::Item& source)
        requires std::assignable_from<Out&, const Out&> {
        if (source.is_added() || source.is_modified()) target.get_mut() = source.get();
    }
};

// Specialize for a target resource. Param can read components via a Query as
// well as resources, using the same ECS SystemParam access/validation rules.
EPIX_EXPORT template <typename Out>
struct ExtractResource {
    using Param = ecs::Res<Out>;
    static Out extract(const typename ecs::SystemParam<Param>::Item& source)
        requires std::copy_constructible<Out> {
        return source.get();
    }
    static void sync(ecs::ResMut<Out> target, const typename ecs::SystemParam<Param>::Item& source)
        requires std::assignable_from<Out&, const Out&> {
        if (source.is_added() || source.is_modified()) target.get_mut() = source.get();
    }
};

namespace detail { struct PairAccess; }

// A source can feed more than one target world. These links are maintained by
// ExtractPlugin at the synchronization boundary; there is no second index.
EPIX_EXPORT class EPIX_API TargetEntities {
public:
    using value_type = std::pair<ecs::WorldId, ecs::Entity>;

    TargetEntities() noexcept                        = default;
    TargetEntities(const TargetEntities&)            = default;
    TargetEntities& operator=(const TargetEntities&) = default;
    ~TargetEntities()                                = default;

    TargetEntities(TargetEntities&& other) noexcept
        : inline_(other.inline_),
          overflow_(std::move(other.overflow_)),
          has_inline_(std::exchange(other.has_inline_, false)) {}
    TargetEntities& operator=(TargetEntities&& other) noexcept {
        if (this != &other) {
            inline_     = other.inline_;
            overflow_   = std::move(other.overflow_);
            has_inline_ = std::exchange(other.has_inline_, false);
        }
        return *this;
    }

    std::optional<ecs::Entity> get(ecs::WorldId target) const noexcept;
    std::span<const value_type> entries() const noexcept {
        if (!overflow_.empty()) return overflow_;
        return has_inline_ ? std::span<const value_type>{&inline_, 1} : std::span<const value_type>{};
    }

private:
    void upsert(ecs::WorldId target, ecs::Entity entity);
    void erase(ecs::WorldId target, ecs::Entity entity) noexcept;
    bool empty() const noexcept { return !has_inline_ && overflow_.empty(); }

    value_type inline_{ecs::WorldId{0}, ecs::Entity{}};
    std::vector<value_type> overflow_;
    bool has_inline_ = false;

    static void on_replace(ecs::World&, ecs::HookContext);
    friend struct ecs::ComponentHooks;
    friend struct detail::PairAccess;
};

EPIX_EXPORT class EPIX_API SourceEntity {
public:
    ecs::WorldId world() const noexcept { return world_; }
    ecs::Entity id() const noexcept { return id_; }
    bool operator==(const SourceEntity&) const noexcept = default;

private:
    SourceEntity(ecs::WorldId world, ecs::Entity id) : world_(world), id_(id) {}
    ecs::WorldId world_;
    ecs::Entity id_;
    static void on_replace(ecs::World&, ecs::HookContext);
    friend struct ecs::ComponentHooks;
    friend struct detail::PairAccess;
};

// Attach to the target App before its component/resource extraction plugins.
EPIX_EXPORT struct EPIX_API ExtractPlugin {
    void attach(app::App& target) const;
};

namespace detail {
struct Binding {
    ecs::Entity target;
    ecs::WorldId source_world;
    ecs::Entity source;
};

struct Discovery {
    meta::type_index key;
    std::shared_ptr<void> slot;
    void (*collect)(void*, ecs::World&, ecs::World&, std::vector<ecs::Entity>&);
};

struct EPIX_API PairAccess {
    static void require_installed(const app::App&);
    static void register_component(app::App&, Discovery);
    static std::shared_ptr<void> discovery(const ecs::World&, meta::type_index);
    static bool is_single_target_source(const ecs::World& source, ecs::WorldId target) noexcept;
    static void note_publication(ecs::World& target_world, const Binding& binding, bool newly_published);
    static void note_withdrawal(ecs::World& target_world, const Binding& binding);
    static void retire_empty_targets(ecs::World& target_world);
    static void reconcile_detached(ecs::World& target, ecs::World& source);
    static bool matches(const ecs::World&, ecs::Entity target, ecs::WorldId source_world,
                        ecs::Entity source) noexcept;
    static bool synchronize(ecs::World& target, ecs::World& source);
};
}  // namespace detail

// Validate the trait using the same calls as the plugins. The source SystemParam
// also rejects deferred access during init, when ECS builds its SystemMeta.
EPIX_EXPORT template <typename Out>
concept extract_component = std::movable<Out> && requires(ecs::Mut<Out>& target) {
    typename ExtractComponent<Out>::Source;
    typename ExtractComponent<Out>::Filter;
    typename ExtractComponent<Out>::Param;
    requires ecs::readonly_query_data<typename ExtractComponent<Out>::Source>;
    requires ecs::iterable_query<typename ExtractComponent<Out>::Source, typename ExtractComponent<Out>::Filter>;
    requires ecs::readonly_system_param<typename ExtractComponent<Out>::Param>;
    requires requires(
        const std::remove_reference_t<typename ecs::QueryData<typename ExtractComponent<Out>::Source>::Item>& source,
        const std::remove_reference_t<typename ecs::SystemParam<typename ExtractComponent<Out>::Param>::Item>& param) {
        requires (requires {
                      { ExtractComponent<Out>::extract(source, param) } -> std::same_as<Out>;
                      { ExtractComponent<Out>::sync(target, source, param) } -> std::same_as<void>;
                  }) ||
                 (std::same_as<typename ExtractComponent<Out>::Param, std::tuple<>> && requires {
                      { ExtractComponent<Out>::extract(source) } -> std::same_as<Out>;
                      { ExtractComponent<Out>::sync(target, source) } -> std::same_as<void>;
                  });
    };
};

EPIX_EXPORT template <typename Out>
concept extract_resource = std::movable<Out> && requires(ecs::ResMut<Out>& target) {
    typename ExtractResource<Out>::Param;
    requires ecs::readonly_system_param<typename ExtractResource<Out>::Param>;
    requires requires(
        const std::remove_reference_t<typename ecs::SystemParam<typename ExtractResource<Out>::Param>::Item>& param) {
        { ExtractResource<Out>::extract(param) } -> std::same_as<Out>;
        { ExtractResource<Out>::sync(target, param) } -> std::same_as<void>;
    };
};

namespace detail {
template <extract_component Out>
using ComponentQuery =
    ecs::Query<ecs::Item<ecs::Entity, ecs::Opt<const TargetEntities&>, typename ExtractComponent<Out>::Source>,
               typename ExtractComponent<Out>::Filter>;

template <extract_component Out>
using ComponentInput =
    app::Extract<std::tuple<ComponentQuery<Out>, typename ExtractComponent<Out>::Param, ecs::WorldId>>;

// Share the existing Extract state (including its source change-tick window)
// between sequential discovery and the one scheduled system for this trait.
template <extract_component Out>
struct DiscoverySlot {
    using Trait = ExtractComponent<Out>;
    using UnlinkedQuery =
        ecs::QueryState<ecs::Item<ecs::Entity, typename Trait::Source>,
                        ecs::Filter<typename Trait::Filter, ecs::Without<TargetEntities>>>;
    using Adapter = ecs::SystemParam<std::optional<ComponentInput<Out>>>;

    std::optional<typename Adapter::State> param_state;
    std::optional<UnlinkedQuery> unlinked_query;

    auto& ensure(ecs::World& target) {
        if (!param_state) param_state.emplace(Adapter::init_state(target));
        return *param_state;
    }
};

template <extract_component Out>
void collect_pairs(void* storage, ecs::World& target, ecs::World& source, std::vector<ecs::Entity>& candidates) {
    auto& slot              = *static_cast<DiscoverySlot<Out>*>(storage);
    auto& state             = slot.ensure(target);
    const auto begin        = candidates.size();
    const ecs::Tick current = source.change_tick();
    if (PairAccess::is_single_target_source(source, target.id())) {
        if (!slot.unlinked_query) {
            slot.unlinked_query.emplace(
                source.template query_filtered<ecs::Item<ecs::Entity, typename ExtractComponent<Out>::Source>,
                                               ecs::Filter<typename ExtractComponent<Out>::Filter,
                                                           ecs::Without<TargetEntities>>>());
        }
        auto query = slot.unlinked_query->query_with_ticks(source, state.source_meta.last_run, current);
        for (auto&& [entity, data] : query.iter()) {
            candidates.push_back(entity);
        }
    } else {
        auto query = std::get<0>(state.source).query_with_ticks(source, state.source_meta.last_run, current);
        for (auto&& [entity, links, data] : query.iter()) {
            const auto peer = links ? links->get().get(target.id()) : std::nullopt;
            if (!peer || !PairAccess::matches(target, *peer, source.id(), entity)) candidates.push_back(entity);
        }
    }
    using Input = ecs::SystemParam<ComponentInput<Out>>;
    if (candidates.size() != begin && !Input::validate_param(state, {}, target)) candidates.resize(begin);
}

template <extract_component Out>
struct PairedInput : std::optional<ComponentInput<Out>> {
    using Base = std::optional<ComponentInput<Out>>;
    using Base::Base;
    explicit PairedInput(Base&& v) noexcept(std::is_nothrow_move_constructible_v<Base>) : Base(std::move(v)) {}
};

template <extract_component Out>
struct ComponentBuffer {
    struct Write {
        Binding binding;
        Out value;
        bool newly_published = false;
    };

    struct Ops {
        std::vector<Binding> removals;
        std::vector<Write> writes;
        std::vector<Binding> synced;

        bool empty() const noexcept { return removals.empty() && writes.empty() && synced.empty(); }
        void clear() noexcept {
            removals.clear();
            writes.clear();
            synced.clear();
        }
        void apply(ecs::World& world) {
            for (const auto& binding : synced) {
                PairAccess::note_publication(world, binding, true);
            }
            for (auto& write : writes) {
                if (PairAccess::matches(world, write.binding.target, write.binding.source_world,
                                        write.binding.source)) {
                    world.entity_mut(write.binding.target).insert(std::move(write.value));
                }
                PairAccess::note_publication(world, write.binding, write.newly_published);
            }
            for (const auto& binding : removals) {
                if (PairAccess::matches(world, binding.target, binding.source_world, binding.source)) {
                    world.entity_mut(binding.target).template remove<Out>();
                    PairAccess::note_withdrawal(world, binding);
                }
            }
        }
    };

    std::vector<std::uint64_t> published_words;
    std::vector<std::uint64_t> seen_words;
    std::vector<std::uint32_t> generations;
    Ops pending;

    bool is_published(ecs::Entity target) const noexcept {
        const std::size_t word = static_cast<std::size_t>(target.index) >> 6;
        if (word >= published_words.size()) return false;
        const std::uint64_t mask = std::uint64_t{1} << (target.index & 63u);
        return (published_words[word] & mask) != 0 && generations[target.index] == target.generation;
    }

    void mark_seen(ecs::Entity target) {
        const std::size_t words = (static_cast<std::size_t>(target.index) >> 6) + 1;
        if (published_words.size() < words) published_words.resize(words, 0ULL);
        if (seen_words.size() < words) seen_words.resize(words, 0ULL);
        if (generations.size() <= target.index) generations.resize(static_cast<std::size_t>(target.index) + 1, 0);
        const std::size_t word   = static_cast<std::size_t>(target.index) >> 6;
        const std::uint64_t mask = std::uint64_t{1} << (target.index & 63u);
        published_words[word] |= mask;
        seen_words[word] |= mask;
        generations[target.index] = target.generation;
    }

    void clear_published(std::uint32_t index) noexcept {
        const std::size_t word = static_cast<std::size_t>(index) >> 6;
        if (word < published_words.size()) {
            published_words[word] &= ~(std::uint64_t{1} << (index & 63u));
        }
    }
};

struct RetireEmptyTargetsBuffer {};
}  // namespace detail
}  // namespace epix::extract

namespace epix::ecs {
template <extract::extract_component Out>
struct SystemParam<extract::detail::PairedInput<Out>> : ParamBase {
    using Base = typename extract::detail::DiscoverySlot<Out>::Adapter;
    struct State {
        std::shared_ptr<extract::detail::DiscoverySlot<Out>> slot;
    };
    using Item                     = extract::detail::PairedInput<Out>;
    static constexpr bool readonly = Base::readonly;

    static State init_state(World& target) {
        auto slot = std::static_pointer_cast<extract::detail::DiscoverySlot<Out>>(
            extract::detail::PairAccess::discovery(target, meta::type_id<Out>()));
        slot->ensure(target);
        return {std::move(slot)};
    }
    static void init_access(const State& state, SystemMeta& meta, FilteredAccessSet& access, const World& target) {
        Base::init_access(state.slot->param_state.value(), meta, access, target);
    }
    static std::expected<void, ValidateParamError> validate_param(State& state, const SystemMeta& meta, World& target) {
        return Base::validate_param(state.slot->param_state.value(), meta, target);
    }
    static Item get_param(State& state, const SystemMeta& meta, World& target, Tick tick) {
        return Item(Base::get_param(state.slot->param_state.value(), meta, target, tick));
    }
};

template <extract::extract_component Out>
struct SystemBuffer<extract::detail::ComponentBuffer<Out>> {
    using Buffer = extract::detail::ComponentBuffer<Out>;
    static void apply(Buffer& buffer, const SystemMeta&, World& world) {
        if (buffer.pending.empty()) return;
        buffer.pending.apply(world);
        buffer.pending.clear();
    }
    static void queue(Buffer& buffer, const SystemMeta&, DeferredWorld deferred_world) {
        if (buffer.pending.empty()) return;
        deferred_world.command_queue().push(
            [ops = std::exchange(buffer.pending, {})](World& world) mutable { ops.apply(world); });
    }
};

template <>
struct SystemBuffer<extract::detail::RetireEmptyTargetsBuffer> {
    static void apply(extract::detail::RetireEmptyTargetsBuffer&, const SystemMeta&, World& world) {
        extract::detail::PairAccess::retire_empty_targets(world);
    }
    static void queue(extract::detail::RetireEmptyTargetsBuffer&, const SystemMeta&, DeferredWorld deferred_world) {
        deferred_world.command_queue().push(
            [](World& world) { extract::detail::PairAccess::retire_empty_targets(world); });
    }
};
}  // namespace epix::ecs

namespace epix::extract {
namespace detail {
struct RetireEmptyTargetsSystem {
    void operator()(ecs::Deferred<RetireEmptyTargetsBuffer>) const {}
};

template <extract_component Out>
void component_system(ecs::Deferred<ComponentBuffer<Out>> buffer, PairedInput<Out> paired, ecs::WorldId target_world,
                      ecs::Query<const SourceEntity&> bindings, ecs::Query<ecs::Mut<Out>> outputs) {
    using Trait = ExtractComponent<Out>;
    auto& buf   = buffer.get();
    std::ranges::fill(buf.seen_words, 0ULL);

    if (paired) {
        constexpr bool takes_param = requires(
            ecs::Mut<Out>& target,
            const std::remove_reference_t<typename ecs::QueryData<typename Trait::Source>::Item>& src,
            const std::remove_reference_t<typename ecs::SystemParam<typename Trait::Param>::Item>& p) {
            Trait::extract(src, p);
            Trait::sync(target, src, p);
        };
        const auto& query        = std::get<0>(std::as_const(*paired));
        const auto& param        = std::get<1>(std::as_const(*paired));
        const auto& source_world = std::get<2>(std::as_const(*paired));
        for (auto&& [source, links, data] : query.iter()) {
            const auto target = links ? links->get().get(target_world) : std::nullopt;
            if (!target) continue;  // First-time pairs are only established at the synchronization boundary.
            const auto marker = bindings.get(*target);
            if (!marker || marker->get().world() != source_world || marker->get().id() != source) continue;
            const bool was_published = buf.is_published(*target);
            buf.mark_seen(*target);
            if (auto existing = outputs.get(*target)) {
                if (!was_published) {
                    buf.pending.synced.push_back({*target, source_world, source});
                }
                if constexpr (takes_param) {
                    Trait::sync(*existing, std::as_const(data), std::as_const(param));
                } else {
                    Trait::sync(*existing, std::as_const(data));
                }
            } else {
                const Binding binding{*target, source_world, source};
                if constexpr (takes_param) {
                    buf.pending.writes.push_back(
                        {binding, Trait::extract(std::as_const(data), std::as_const(param)), !was_published});
                } else {
                    buf.pending.writes.push_back({binding, Trait::extract(std::as_const(data)), !was_published});
                }
            }
        }
    }

    const std::size_t word_count = buf.published_words.size();
    for (std::size_t w = 0; w < word_count; ++w) {
        std::uint64_t withdrawn = buf.published_words[w] & ~buf.seen_words[w];
        while (withdrawn != 0) {
            const unsigned bit      = static_cast<unsigned>(std::countr_zero(withdrawn));
            withdrawn &= (withdrawn - 1);
            const std::uint32_t idx = static_cast<std::uint32_t>((w << 6) + bit);
            const auto old_target   = ecs::Entity::from_parts(idx, buf.generations[idx]);
            const auto marker       = bindings.get(old_target);
            if (!marker) {
                buf.clear_published(idx);
            } else if (!paired || !std::get<0>(std::as_const(*paired)).contains(marker->get().id())) {
                buf.pending.removals.push_back({old_target, marker->get().world(), marker->get().id()});
                buf.clear_published(idx);
            }
        }
    }
}

template <extract_resource Out>
void resource_system(ecs::Commands commands,
                     std::optional<app::Extract<std::tuple<typename ExtractResource<Out>::Param>>> input,
                     std::optional<ecs::ResMut<Out>> existing) {
    using Trait = ExtractResource<Out>;
    if (!input) {
        if (existing) commands.remove_resource<Out>();
        return;
    }
    const auto& param = std::as_const(std::get<0>(std::as_const(*input)));
    if (existing) {
        Trait::sync(*existing, param);
    } else {
        commands.insert_resource(Trait::extract(param));
    }
}
}  // namespace detail

EPIX_EXPORT template <extract_component Out>
struct ExtractComponentPlugin {
    // Attach to the target app after ExtractPlugin is installed.
    void attach(app::App& target) const {
        detail::PairAccess::register_component(
            target, {meta::type_id<Out>(), std::make_shared<detail::DiscoverySlot<Out>>(),
                     detail::collect_pairs<Out>});
        target.add_systems(
            ExtractSchedule,
            ecs::into(detail::component_system<Out>).before_ignore_deferred(detail::RetireEmptyTargetsSystem{}));
    }
};

EPIX_EXPORT template <extract_resource Out>
struct ExtractResourcePlugin {
    // Attach to the target app after ExtractPlugin is installed.
    void attach(app::App& target) const {
        detail::PairAccess::require_installed(target);
        target.add_systems(ExtractSchedule, ecs::into(detail::resource_system<Out>));
    }
};
}  // namespace epix::extract

template <>
struct std::hash<::epix::extract::SourceEntity> {
    std::size_t operator()(const ::epix::extract::SourceEntity& source) const noexcept {
        std::size_t h = std::hash<::epix::ecs::WorldId>{}(source.world());
        h ^= std::hash<::epix::ecs::Entity>{}(source.id()) + 0x9e3779b9 + (h << 6) + (h >> 2);
        return h;
    }
};
