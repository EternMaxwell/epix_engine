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
#include <optional>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>
#endif

namespace epix::extract {
EPIX_EXPORT inline struct ExtractScheduleTag {} ExtractSchedule;

// A normal decision by a component sync hook to withdraw its output.
EPIX_EXPORT struct Remove {};

// extract creates an owning output when a paired target lacks that component.
// sync updates the existing target in place. Mut<Out>/ResMut<Out> can be read
// without marking the target changed; accepting Out& instead marks it on entry.
// Matching existing outputs go through sync even when source ticks are unchanged.
// Default traits restore the source value when either side changes. A custom
// trait decides which target edits to keep.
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
// extract returns nullopt to skip this row. sync returns success to keep Out,
// or unexpected(Remove{}) to withdraw it at apply. Losing membership or a
// required Param withdraws previously synchronized outputs only. Neither hook
// controls the peer's lifetime; that belongs to SyncToWorld.
EPIX_EXPORT struct ExtractComponentBase {
    using Filter = ecs::Filter<>;
    using Param  = std::tuple<>;
};

EPIX_EXPORT template <typename Out>
struct ExtractComponent : ExtractComponentBase {
    using Source = ecs::Ref<Out>;
    static std::optional<Out> extract(const typename ecs::QueryData<Source>::Item& source)
        requires std::copy_constructible<Out> {
        return std::optional<Out>(std::in_place, source.get());
    }
    static std::expected<void, Remove> sync(ecs::Mut<Out> target, const typename ecs::QueryData<Source>::Item& source)
        requires std::assignable_from<Out&, const Out&> {
        if (source.is_added() || source.is_modified() || target.is_modified()) target.get_mut() = source.get();
        return {};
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
        if (source.is_added() || source.is_modified() || target.is_modified()) target.get_mut() = source.get();
    }
};

// Component on the source. Use entity.insert(SyncToWorld{new_world}) to
// replace a route: structural replacement notifies both affected worlds.
EPIX_EXPORT class EPIX_API SyncToWorld {
public:
    explicit SyncToWorld(ecs::WorldId world) noexcept : world_(world) {}
    ecs::WorldId world() const noexcept { return world_; }
    static void on_insert(ecs::World&, ecs::HookContext);
    static void on_replace(ecs::World&, ecs::HookContext);
private:
    ecs::WorldId world_;
};

// Read-only snapshots of the private pair components.
EPIX_EXPORT class TargetEntity {
public:
    ecs::WorldId world() const noexcept { return world_; }
    ecs::Entity id() const noexcept { return id_; }

private:
    friend struct ecs::QueryData<TargetEntity>;
    TargetEntity(ecs::WorldId world, ecs::Entity id) noexcept : world_(world), id_(id) {}
    ecs::WorldId world_;
    ecs::Entity id_;
};

EPIX_EXPORT class SourceEntity {
public:
    ecs::WorldId world() const noexcept { return world_; }
    ecs::Entity id() const noexcept { return id_; }
    bool operator==(const SourceEntity&) const noexcept = default;

private:
    friend struct ecs::QueryData<SourceEntity>;
    SourceEntity(ecs::WorldId world, ecs::Entity id) noexcept : world_(world), id_(id) {}
    ecs::WorldId world_;
    ecs::Entity id_;
};

namespace detail {
struct PairColumn {
    using State = ecs::TypeId;
    using Fetch = const ecs::Dense*;
    static Fetch init_fetch(ecs::World&, State, ecs::Tick, ecs::Tick) noexcept { return nullptr; }
    static void set_archetype(Fetch& column, State id, const ecs::Archetype&, const ecs::Table& table) {
        column = &table.get_dense(id).value().get();
    }
    static void set_access(State&, const ecs::FilteredAccess&) noexcept {}
    static void update_access(State id, ecs::FilteredAccess& access) { access.add_component_read(id); }
    static bool matches_component_set(State id, auto&& contains) { return contains(id); }
};
}  // namespace detail
}  // namespace epix::extract

namespace epix::ecs {
template <>
struct WorldQuery<extract::TargetEntity> : extract::detail::PairColumn {
    EPIX_API static State init_state(World&);
    EPIX_API static std::optional<State> get_state(const Components&);
};
template <>
struct WorldQuery<extract::SourceEntity> : extract::detail::PairColumn {
    EPIX_API static State init_state(World&);
    EPIX_API static std::optional<State> get_state(const Components&);
};

template <>
struct QueryData<extract::TargetEntity> {
    using Item = extract::TargetEntity;
    using ReadOnly = Item;
    static constexpr bool readonly = true;
    EPIX_API static Item fetch(const Dense* column, Entity, TableRow);
};
template <>
struct QueryData<extract::SourceEntity> {
    using Item = extract::SourceEntity;
    using ReadOnly = Item;
    static constexpr bool readonly = true;
    EPIX_API static Item fetch(const Dense* column, Entity, TableRow);
};

}  // namespace epix::ecs

namespace epix::extract {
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

struct EPIX_API PairAccess {
    static void require_installed(const app::App&);
    static bool matches(const ecs::World&, ecs::Entity target, ecs::WorldId source_world,
                        ecs::Entity source) noexcept;
};

template <typename Out, typename... Params>
concept component_hooks = requires(ecs::Mut<Out>& target,
    const std::remove_reference_t<ecs::QueryItem<typename ExtractComponent<Out>::Source>>& source,
    const std::remove_reference_t<Params>&... params) {
    { ExtractComponent<Out>::extract(source, params...) } -> std::same_as<std::optional<Out>>;
    { ExtractComponent<Out>::sync(target, source, params...) } -> std::same_as<std::expected<void, Remove>>;
};
}  // namespace detail

// Validate the trait using the same calls as the plugins. The source SystemParam
// also rejects deferred access during init, when ECS builds its SystemMeta.
EPIX_EXPORT template <typename Out>
concept extract_component = std::movable<Out> && requires {
    typename ExtractComponent<Out>::Source;
    typename ExtractComponent<Out>::Filter;
    typename ExtractComponent<Out>::Param;
    requires ecs::readonly_query_data<typename ExtractComponent<Out>::Source>;
    requires ecs::iterable_query<typename ExtractComponent<Out>::Source, typename ExtractComponent<Out>::Filter>;
    requires ecs::readonly_system_param<typename ExtractComponent<Out>::Param>;
    requires detail::component_hooks<Out, typename ExtractComponent<Out>::Param> ||
             (std::same_as<typename ExtractComponent<Out>::Param, std::tuple<>> && detail::component_hooks<Out>);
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
    ecs::Query<ecs::Item<ecs::Entity, TargetEntity, typename ExtractComponent<Out>::Source>,
               typename ExtractComponent<Out>::Filter>;

template <extract_component Out>
using ComponentParams = std::tuple<ComponentQuery<Out>, typename ExtractComponent<Out>::Param, ecs::WorldId>;

template <extract_component Out>
using ComponentInput = app::Extract<ComponentParams<Out>>;

template <typename Inner>
struct TrackedWriteBundle {
    Inner bundle;
    bool* written;
};
}  // namespace detail
}  // namespace epix::extract

namespace epix::ecs {
template <is_bundle Inner>
struct Bundle<extract::detail::TrackedWriteBundle<Inner>> : Bundle<Inner> {
    static void get_components(extract::detail::TrackedWriteBundle<Inner>& tracked, auto&& write) noexcept {
        Bundle<Inner>::get_components(tracked.bundle, std::forward<decltype(write)>(write));
        // Storage has been written; OnReplace ran before this and OnInsert runs after.
        *tracked.written = true;
    }
};
}  // namespace epix::ecs

namespace epix::extract {
namespace detail {
template <extract_component Out>
struct ComponentBuffer {
    struct Write {
        Binding binding;
        Out value;
    };

    struct Ops {
        std::vector<Binding> removals;
        std::vector<Write> writes;
        std::size_t next = 0;
        bool write_inserted = false;

        bool empty() const noexcept { return removals.empty() && writes.empty(); }
        // Completed stages are empty; the cursor belongs to the first unfinished stage.
        template <typename T>
        void apply_stage(std::vector<T>& stage, auto&& apply_one) {
            if (stage.empty()) return;
            for (; next < stage.size(); ++next) apply_one(stage[next]);
            stage.clear();
            next = 0;
        }

        void apply(ecs::World& world) {
            apply_stage(writes, [&](Write& write) {
                const auto& binding = write.binding;
                if (!write_inserted && PairAccess::matches(world, binding.target, binding.source_world, binding.source)) {
                    world.entity_mut(binding.target).insert_bundle(TrackedWriteBundle{
                        ecs::make_bundle<Out>(std::forward_as_tuple(std::move(write.value))), &write_inserted});
                }
                write_inserted = false;
            });
            apply_stage(removals, [&](const Binding& binding) {
                if (PairAccess::matches(world, binding.target, binding.source_world, binding.source)) {
                    world.entity_mut(binding.target).template remove<Out>();
                }
            });
        }
    };

    std::vector<std::uint64_t> published_words;
    std::vector<std::uint64_t> seen_words;
    std::size_t active_words = 0;  // One past the last word with a published target.
    std::vector<std::uint32_t> generations;
    Ops pending;

    bool is_published(ecs::Entity target) const noexcept {
        const std::size_t word = static_cast<std::size_t>(target.index) >> 6;
        if (word >= active_words) return false;
        const std::uint64_t mask = std::uint64_t{1} << (target.index & 63u);
        return (published_words[word] & mask) != 0 && generations[target.index] == target.generation;
    }

    void ensure_capacity(std::uint32_t index) {
        const std::size_t words = (static_cast<std::size_t>(index) >> 6) + 1;
        if (published_words.size() < words) published_words.resize(words, 0ULL);
        if (seen_words.size() < words) seen_words.resize(words, 0ULL);
        if (generations.size() <= index) generations.resize(static_cast<std::size_t>(index) + 1, 0);
    }

    void mark_seen(ecs::Entity target, bool was_published) noexcept {
        const std::size_t word   = static_cast<std::size_t>(target.index) >> 6;
        const std::uint64_t mask = std::uint64_t{1} << (target.index & 63u);
        if (!was_published) {
            published_words[word] |= mask;
            generations[target.index] = target.generation;
            active_words = std::max(active_words, word + 1);
        }
        seen_words[word] |= mask;
    }
};

}  // namespace detail
}  // namespace epix::extract

namespace epix::ecs {
template <extract::extract_component Out>
struct SystemBuffer<extract::detail::ComponentBuffer<Out>> {
    using Buffer = extract::detail::ComponentBuffer<Out>;
    static void apply(Buffer& buffer, const SystemMeta&, World& world) {
        buffer.pending.apply(world);
    }
    static void queue(Buffer& buffer, const SystemMeta&, DeferredWorld deferred_world) {
        if (buffer.pending.empty()) return;
        deferred_world.command_queue().push(
            [ops = std::exchange(buffer.pending, {})](World& world) mutable { ops.apply(world); });
    }
};

}  // namespace epix::ecs

namespace epix::extract {
namespace detail {
template <extract_component Out>
void component_system(ecs::Deferred<ComponentBuffer<Out>> buffer, std::optional<ComponentInput<Out>> paired, ecs::WorldId target_world,
                      ecs::Query<ecs::Item<SourceEntity, ecs::Opt<ecs::Mut<Out>>>> targets) {
    using Trait = ExtractComponent<Out>;
    auto& buf   = buffer.get();
    std::fill_n(buf.seen_words.begin(), buf.active_words, 0ULL);

    if (paired) {
        constexpr bool takes_param = component_hooks<Out, typename Trait::Param>;
        const auto& [query, param, source_world] = static_cast<const ComponentParams<Out>&>(*paired);
        for (auto&& [source, link, data] : query.iter()) {
            if (link.world() != target_world) continue;
            const auto target = link.id();
            auto row = targets.get(target);
            if (!row) continue;
            auto& [marker, existing] = *row;
            if (marker.world() != source_world || marker.id() != source) continue;
            const Binding binding{target, source_world, source};
            const bool was_published = buf.is_published(target);
            auto update = [&](const auto&... args) -> bool {
                if (existing) {
                    if (!Trait::sync(*existing, std::as_const(data), args...)) {
                        buf.pending.removals.push_back(binding);
                        return false;
                    }
                    if (!was_published) buf.ensure_capacity(target.index);
                } else {
                    auto value = Trait::extract(std::as_const(data), args...);
                    if (!value) return false;
                    if (!was_published) buf.ensure_capacity(target.index);
                    buf.pending.writes.push_back({binding, std::move(*value)});
                }
                return true;
            };
            const bool keep = [&] {
                if constexpr (takes_param) return update(param);
                else return update();
            }();
            if (keep) {
                buf.mark_seen(target, was_published);
            } else if (was_published) {
                buf.published_words[target.index >> 6] &= ~(std::uint64_t{1} << (target.index & 63u));
            }
        }
    }

    for (std::size_t w = 0; w < buf.active_words; ++w) {
        std::uint64_t withdrawn = buf.published_words[w] & ~buf.seen_words[w];
        while (withdrawn != 0) {
            const unsigned bit      = static_cast<unsigned>(std::countr_zero(withdrawn));
            withdrawn &= (withdrawn - 1);
            const std::uint32_t idx = static_cast<std::uint32_t>((w << 6) + bit);
            const auto old_target   = ecs::Entity::from_parts(idx, buf.generations[idx]);
            const auto row          = targets.get(old_target);
            if (row) {
                const auto& marker = std::get<0>(*row);
                if (paired && std::get<0>(std::as_const(*paired)).contains(marker.id())) continue;
                buf.pending.removals.push_back({old_target, marker.world(), marker.id()});
            }
            buf.published_words[w] &= ~(std::uint64_t{1} << bit);
        }
    }
    // Cleared publication bits were also unseen, so the trimmed seen words
    // are already zero if a later frame grows back into this prefix.
    while (buf.active_words && !buf.published_words[buf.active_words - 1]) --buf.active_words;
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
    const auto& param = std::get<0>(*input);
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
        detail::PairAccess::require_installed(target);
        target.add_systems(ExtractSchedule, ecs::into(detail::component_system<Out>));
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
