#pragma once

#ifndef EPIX_CXX_MODULE
#include <concepts>
#include <cstddef>
#include <epix/app.hpp>
#include <epix/common.hpp>
#include <epix/ecs.hpp>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <unordered_set>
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
// Specialize for a target component. Source is readonly QueryData; optional
// Filter is stable membership, not a per-run Added/Modified selection.
// Optional Param is a readonly source SystemParam. The hooks share the same
// Source and Param. Losing membership or a required Param withdraws the output;
// an empty optional input is still valid.
EPIX_EXPORT template <typename Out>
struct ExtractComponent {
    using Source = ecs::Ref<Out>;
    static constexpr bool copy_if_changed = true;
    static Out extract(const Source& source) requires std::copy_constructible<Out> { return source.get(); }
    static void sync(ecs::Mut<Out> target, const Source& source)
        requires std::assignable_from<Out&, const Out&> {
        target.get_mut() = source.get();
    }
};

// Specialize for a target resource. Param can read components via a Query as
// well as resources, using the same ECS SystemParam access/validation rules.
EPIX_EXPORT template <typename Out>
struct ExtractResource {
    using Param = ecs::Res<Out>;
    static constexpr bool copy_if_changed = true;
    static Out extract(const Param& source) requires std::copy_constructible<Out> { return source.get(); }
    static void sync(ecs::ResMut<Out> target, const Param& source)
        requires std::assignable_from<Out&, const Out&> {
        target.get_mut() = source.get();
    }
};

namespace detail { struct PairAccess; }

// A source can feed more than one target world. These links are maintained by
// ExtractPlugin at the synchronization boundary; there is no second index.
EPIX_EXPORT class EPIX_API TargetEntities {
public:
    std::optional<ecs::Entity> get(ecs::WorldId target) const noexcept;
    std::span<const std::pair<ecs::WorldId, ecs::Entity>> entries() const noexcept { return entries_; }

private:
    std::vector<std::pair<ecs::WorldId, ecs::Entity>> entries_;
    static void on_replace(ecs::World&, ecs::HookContext);
    friend struct ecs::ComponentHooks;
    friend struct detail::PairAccess;
};

EPIX_EXPORT class EPIX_API SourceEntity {
public:
    ecs::WorldId world() const noexcept { return world_; }
    ecs::Entity id() const noexcept { return id_; }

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
struct Discovery {
    meta::type_index key;
    std::shared_ptr<void> slot;
    void (*collect)(void*, ecs::World&, ecs::World&, std::vector<ecs::Entity>&);
};

struct EPIX_API PairAccess {
    static void require_installed(const app::App&);
    static void add_discovery(app::App&, Discovery);
    static std::shared_ptr<void> discovery(const ecs::World&, meta::type_index);
    static bool matches(const ecs::World&, ecs::Entity target, ecs::WorldId source_world,
                        ecs::Entity source) noexcept;
    static bool synchronize(ecs::World& target, ecs::World& source);
};

template <typename Trait, typename = void>
struct FilterOf { using type = ecs::Filter<>; };
template <typename Trait>
struct FilterOf<Trait, std::void_t<typename Trait::Filter>> { using type = typename Trait::Filter; };
template <typename Trait, typename = void>
struct ParamOf { using type = std::tuple<>; };
template <typename Trait>
struct ParamOf<Trait, std::void_t<typename Trait::Param>> { using type = typename Trait::Param; };
template <typename Out>
using ComponentSource = typename ExtractComponent<Out>::Source;
template <typename Out>
using ComponentFilter = typename FilterOf<ExtractComponent<Out>>::type;
template <typename Out>
using ComponentParam = typename ParamOf<ExtractComponent<Out>>::type;
template <typename Out>
using ComponentData = ecs::Item<ecs::Entity, ecs::Opt<const TargetEntities&>, ComponentSource<Out>>;
template <typename Out>
using ComponentQuery = ecs::Query<ComponentData<Out>, ComponentFilter<Out>>;
template <typename Out>
using ComponentInput = app::Extract<std::tuple<ComponentQuery<Out>, ComponentParam<Out>, ecs::WorldId>>;
template <typename Out>
using ResourceParam = typename ExtractResource<Out>::Param;
template <typename Out>
using ResourceInput = app::Extract<std::tuple<ResourceParam<Out>>>;

template <typename Trait>
concept CopyPolicy = !requires { Trait::copy_if_changed; } || requires {
    typename std::bool_constant<static_cast<bool>(Trait::copy_if_changed)>;
};

// An opt-in fast path for an existing output. Custom traits default to false;
// the component fast path only checks Source, not extra Param dependencies.
template <typename Trait>
constexpr bool copy_if_changed = [] {
    if constexpr (requires { Trait::copy_if_changed; }) return static_cast<bool>(Trait::copy_if_changed);
    return false;
}();

template <typename Item>
concept ChangeTracked = requires(const std::remove_reference_t<Item>& input) {
    { input.is_added() } -> std::convertible_to<bool>;
    { input.is_modified() } -> std::convertible_to<bool>;
};

template <typename Trait, typename Out, typename Target, typename... Inputs>
concept ExtractHooks = requires(Target& target, const std::remove_reference_t<Inputs>&... input) {
    { Trait::extract(input...) } -> std::same_as<Out>;
    { Trait::sync(target, input...) } -> std::same_as<void>;
};

template <typename Out>
inline constexpr bool component_has_param = requires { typename ExtractComponent<Out>::Param; };

template <typename Out>
concept ComponentHooks =
    (!component_has_param<Out> && ExtractHooks<ExtractComponent<Out>, Out, ecs::Mut<Out>,
                                               ecs::QueryItem<ComponentSource<Out>>>) ||
    (component_has_param<Out> && ExtractHooks<ExtractComponent<Out>, Out, ecs::Mut<Out>,
                                              ecs::QueryItem<ComponentSource<Out>>, ComponentParam<Out>>);
}  // namespace detail

// Validate the trait using the same calls as the plugins. The source SystemParam
// also rejects deferred access during init, when ECS builds its SystemMeta.
EPIX_EXPORT template <typename Out>
concept extract_component = std::movable<Out> &&
    ecs::readonly_query_data<detail::ComponentSource<Out>> &&
    ecs::query_filter<detail::ComponentFilter<Out>> &&
    ecs::internal::query_invocation<detail::ComponentData<Out>, detail::ComponentFilter<Out>> &&
    ecs::readonly_system_param<detail::ComponentParam<Out>> &&
    detail::CopyPolicy<ExtractComponent<Out>> &&
    (!detail::copy_if_changed<ExtractComponent<Out>> || detail::ChangeTracked<ecs::QueryItem<detail::ComponentSource<Out>>>) &&
    detail::ComponentHooks<Out>;

EPIX_EXPORT template <typename Out>
concept extract_resource = std::movable<Out> &&
    ecs::readonly_system_param<detail::ResourceParam<Out>> &&
    detail::CopyPolicy<ExtractResource<Out>> &&
    (!detail::copy_if_changed<ExtractResource<Out>> || detail::ChangeTracked<detail::ResourceParam<Out>>) &&
    detail::ExtractHooks<ExtractResource<Out>, Out, ecs::ResMut<Out>, detail::ResourceParam<Out>>;

namespace detail {
// Share the existing Extract state (including its source change-tick window)
// between sequential discovery and the one scheduled system for this trait.
template <typename Out>
using ComponentParamAdapter = ecs::SystemParam<std::optional<ComponentInput<Out>>>;
template <typename Out>
using DiscoverySlot = std::optional<typename ComponentParamAdapter<Out>::State>;

template <typename Out>
auto& prepare_discovery(DiscoverySlot<Out>& slot, ecs::World& target) {
    if (!slot) slot.emplace(ComponentParamAdapter<Out>::init_state(target));
    return *slot;
}

template <typename Out>
void collect_pairs(void* storage, ecs::World& target, ecs::World& source, std::vector<ecs::Entity>& candidates) {
    auto& state = prepare_discovery<Out>(*static_cast<DiscoverySlot<Out>*>(storage), target);
    const auto begin = candidates.size();
    {
        auto query = std::get<0>(state.source).query_with_ticks(source, state.source_meta.last_run,
                                                               source.change_tick());
        for (auto&& [entity, links, data] : query.iter()) {
            const auto peer = links ? links->get().get(target.id()) : std::nullopt;
            if (!peer || !PairAccess::matches(target, *peer, source.id(), entity)) candidates.push_back(entity);
        }
    }
    using Input = ecs::SystemParam<ComponentInput<Out>>;
    if (candidates.size() != begin && !Input::validate_param(state, {}, target)) candidates.resize(begin);
}

template <typename Out>
struct PairedInput {
    std::optional<ComponentInput<Out>> input;
};
}  // namespace detail
}  // namespace epix::extract

namespace epix::ecs {
template <typename Out>
struct SystemParam<extract::detail::PairedInput<Out>> : ParamBase {
    using Base  = extract::detail::ComponentParamAdapter<Out>;
    using State = std::shared_ptr<extract::detail::DiscoverySlot<Out>>;
    using Item  = extract::detail::PairedInput<Out>;
    static constexpr bool readonly = Base::readonly;

    static State init_state(World& target) {
        auto slot = std::static_pointer_cast<extract::detail::DiscoverySlot<Out>>(
            extract::detail::PairAccess::discovery(target, meta::type_id<Out>()));
        extract::detail::prepare_discovery<Out>(*slot, target);
        return slot;
    }
    static void init_access(const State& slot, SystemMeta& meta, FilteredAccessSet& access, const World& target) {
        Base::init_access(slot->value(), meta, access, target);
    }
    static std::expected<void, ValidateParamError> validate_param(State& slot, const SystemMeta& meta, World& target) {
        return Base::validate_param(slot->value(), meta, target);
    }
    static Item get_param(State& slot, const SystemMeta& meta, World& target, Tick tick) {
        return {Base::get_param(slot->value(), meta, target, tick)};
    }
};
}  // namespace epix::ecs

namespace epix::extract {
namespace detail {
using Published = std::unordered_set<ecs::Entity>;

struct Binding {
    ecs::Entity target;
    ecs::WorldId source_world;
    ecs::Entity source;
};

template <typename Out>
void apply_components(ecs::World& world, const std::vector<Binding>& removals,
                      std::vector<std::pair<Binding, Out>>& writes) {
    for (const auto& [target, source_world, source] : removals) {
        if (PairAccess::matches(world, target, source_world, source)) world.entity_mut(target).template remove<Out>();
    }
    for (auto& [binding, value] : writes) {
        if (PairAccess::matches(world, binding.target, binding.source_world, binding.source)) {
            world.entity_mut(binding.target).insert(std::move(value));
        }
    }
}

template <typename Out>
void component_system(ecs::Commands commands, ecs::Local<Published> published, PairedInput<Out> paired,
                      ecs::WorldId target_world, ecs::Query<const SourceEntity&> bindings,
                      ecs::Query<ecs::Mut<Out>> outputs) {
    using Trait = ExtractComponent<Out>;
    std::vector<Binding> removals;
    std::vector<std::pair<Binding, Out>> writes;
    using Inputs = std::tuple<ComponentQuery<Out>, ComponentParam<Out>, ecs::WorldId>;
    const Inputs* complete = paired.input ? &*paired.input : nullptr;

    for (auto it = published->begin(); it != published->end();) {
        const auto marker = bindings.get(*it);
        if (!marker) {
            it = published->erase(it);
        } else if (!complete || !std::get<0>(*complete).contains(marker->get().id())) {
            removals.push_back({*it, marker->get().world(), marker->get().id()});
            it = published->erase(it);
        } else {
            ++it;
        }
    }
    if (complete) {
        const auto& [query, param, source_world] = *complete;
        for (auto&& [source, links, data] : query.iter()) {
            const auto target = links ? links->get().get(target_world) : std::nullopt;
            if (!target) continue;  // First-time pairs are only established at the synchronization boundary.
            const auto marker = bindings.get(*target);
            if (!marker || marker->get().world() != source_world || marker->get().id() != source) continue;
            if (auto existing = outputs.get(*target)) {
                if constexpr (copy_if_changed<Trait>) {
                    if (!data.is_modified() && !data.is_added() && published->contains(*target)) continue;
                }
                if constexpr (component_has_param<Out>) {
                    Trait::sync(*existing, std::as_const(data), std::as_const(param));
                } else {
                    Trait::sync(*existing, std::as_const(data));
                }
            } else {
                const Binding binding{*target, source_world, source};
                if constexpr (component_has_param<Out>) {
                    writes.emplace_back(binding, Trait::extract(std::as_const(data), std::as_const(param)));
                } else {
                    writes.emplace_back(binding, Trait::extract(std::as_const(data)));
                }
            }
            published->insert(*target);
        }
    }
    if (!removals.empty() || !writes.empty()) {
        commands.queue([removals = std::move(removals), writes = std::move(writes)](ecs::World& world) mutable {
            apply_components(world, removals, writes);
        });
    }
}

template <typename Out>
void resource_system(ecs::Commands commands, std::optional<ResourceInput<Out>> input,
                     std::optional<ecs::ResMut<Out>> existing) {
    using Trait = ExtractResource<Out>;
    if (!input) {
        if (existing) commands.remove_resource<Out>();
        return;
    }
    const auto& param = std::get<0>(static_cast<const std::tuple<ResourceParam<Out>>&>(*input));
    if (existing) {
        if constexpr (copy_if_changed<Trait>) {
            if (!param.is_modified() && !param.is_added()) return;
        }
        Trait::sync(*existing, param);
    } else {
        commands.insert_resource(Trait::extract(param));
    }
}
}  // namespace detail

EPIX_EXPORT template <typename Out>
    requires extract_component<Out>
struct ExtractComponentPlugin {
    // Attach to the target app after ExtractPlugin is installed.
    void attach(app::App& target) const {
        detail::PairAccess::require_installed(target);
        detail::PairAccess::add_discovery(target, {meta::type_id<Out>(), std::make_shared<detail::DiscoverySlot<Out>>(),
                                                    detail::collect_pairs<Out>});
        target.add_systems(ExtractSchedule, ecs::into(detail::component_system<Out>));
    }
};

EPIX_EXPORT template <typename Out>
    requires extract_resource<Out>
struct ExtractResourcePlugin {
    // Attach to the target app after ExtractPlugin is installed.
    void attach(app::App& target) const {
        detail::PairAccess::require_installed(target);
        target.add_systems(ExtractSchedule, ecs::into(detail::resource_system<Out>));
    }
};
}  // namespace epix::extract
