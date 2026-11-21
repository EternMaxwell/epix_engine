#pragma once

#ifndef EPIX_CXX_MODULE
#include <concepts>
#include <cstddef>
#include <epix/common.hpp>
#include <epix/ecs.hpp>
#include <epix/meta.hpp>
#include <expected>
#include <format>
#include <functional>
#include <optional>
#include <stdexcept>
#include <utility>
#endif

namespace epix::app {
/** @brief Wrapper that redirects a system parameter's data source to the extracted (main) world.
 *  Used in render systems to read data from the main world while running in a sub-world.
 *  @tparam T A type satisfying system_param. Extract<T> accesses T from the
 *  ExtractedWorld resource instead of the current world.
 *  @note Deferred parameters (commands, etc.) are not allowed inside Extract. */
EPIX_EXPORT template <ecs::system_param T>
struct Extract : public T {
   public:
    template <typename... Args>
        requires std::constructible_from<T, Args...>
    explicit Extract(Args&&... args) noexcept(std::is_nothrow_constructible_v<T, Args...>)
        : T(std::forward<Args>(args)...) {}

    Extract(const Extract&)            = default;
    Extract(Extract&&)                 = default;
    Extract& operator=(const Extract&) = default;
    Extract& operator=(Extract&&)      = default;
};

EPIX_EXPORT struct ExtractedWorld {
    std::reference_wrapper<ecs::World> world;
};
}  // namespace epix::app

template <typename T>
struct epix::ecs::SystemParam<epix::app::Extract<T>> : epix::ecs::ParamBase {
    using Base           = SystemParam<T>;
    using Item           = epix::app::Extract<typename Base::Item>;
    using ExtractedWorld = epix::app::ExtractedWorld;

    struct State {
        typename Base::State source;
        TypeId extracted_world;
        std::size_t source_world_id;
        SystemMeta source_meta;
        FilteredAccessSet source_access;
    };

    static constexpr bool readonly = Base::readonly;

    static State init_state(World& world) {
        auto& source_world = world.resource<ExtractedWorld>().world.get();
        State state{
            .source          = Base::init_state(source_world),
            .extracted_world = world.template register_resource<ExtractedWorld>(),
            .source_world_id = static_cast<std::size_t>(source_world.id().get()),
            .source_meta =
                SystemMeta{
                    .name     = std::string(meta::type_id<T>().short_name()),
                    .last_run = source_world.change_tick().relative_to(Tick::max()),
                },
        };
        // Build and validate source-world access in source-world ID space once.
        Base::init_access(state.source, state.source_meta, state.source_access, source_world);
        if (state.source_meta.is_deferred()) {
            throw std::logic_error("deferred system parameters are not supported inside app::Extract");
        }
        return state;
    }
    static void init_access(const State& state, SystemMeta& meta, FilteredAccessSet& access, const World&) {
        if (access.combined_access().has_component_write(state.extracted_world)) {
            throw std::runtime_error(
                std::format("Extract<{}> in system [{}] conflicts with a previous mutable ExtractedWorld parameter.",
                            meta::type_id<T>().name(), meta.name));
        }
        access.add_unfiltered_component_read(state.extracted_world);
        if (const auto* ext = access.external(state.source_world_id); ext && !ext->is_compatible(state.source_access)) {
            throw std::runtime_error(
                std::format("Extract<{}> in system [{}] conflicts with previous source-world parameters.",
                            meta::type_id<T>().name(), meta.name));
        }
        access.external_mut(state.source_world_id).extend(state.source_access);
    }
    static std::expected<void, ValidateParamError> validate_param(State& state, const SystemMeta&, World& world) {
        if (auto ew = world.get_resource<ExtractedWorld>()) {
            return Base::validate_param(state.source, state.source_meta, ew->get().world);
        }
        return std::unexpected(ValidateParamError{
            .param_type = meta::type_id<epix::app::Extract<T>>(),
            .message    = "ExtractedWorld resource does not exist.",
        });
    }
    static Item get_param(State& state, const SystemMeta&, World& world, Tick) {
        auto& extracted_world      = world.resource<ExtractedWorld>().world.get();
        const Tick source_tick     = extracted_world.increment_change_tick();
        auto item                  = Base::get_param(state.source, state.source_meta, extracted_world, source_tick);
        state.source_meta.last_run = source_tick;
        return Item(std::move(item));
    }
};

template <>
struct epix::ecs::SystemParam<epix::ecs::Res<epix::app::ExtractedWorld>> : epix::ecs::ParamBase {
    using ExtractedWorld = epix::app::ExtractedWorld;
    using Item           = Res<ExtractedWorld>;
    struct State {
        TypeId id;
        std::optional<std::size_t> source_world_id;
    };
    static constexpr bool readonly = true;

    static State init_state(World& world) {
        std::optional<std::size_t> source_world_id;
        if (auto ew = world.get_resource<ExtractedWorld>()) {
            source_world_id = static_cast<std::size_t>(ew->get().world.get().id().get());
        }
        return {world.template register_resource<ExtractedWorld>(), source_world_id};
    }
    static void init_access(const State& state, SystemMeta& meta, FilteredAccessSet& access, const World&) {
        if (access.combined_access().has_component_write(state.id)) {
            throw std::runtime_error(
                std::format("Res<ExtractedWorld> in system [{}] conflicts with a previous ResMut<ExtractedWorld>.",
                            meta.name));
        }
        access.add_unfiltered_component_read(state.id);
        if (state.source_world_id) {
            if (const auto* ext = access.external(*state.source_world_id);
                ext && ext->combined_access().has_any_write()) {
                throw std::runtime_error(std::format(
                    "Res<ExtractedWorld> in system [{}] conflicts with previous mutable Extract params.", meta.name));
            }
            access.external_mut(*state.source_world_id).read_all();
        }
    }
    static std::expected<void, ValidateParamError> validate_param(State& state, const SystemMeta&, World& world) {
        if (internal::get_entity_resource_ref<ExtractedWorld>(world, state.id, Tick{}, Tick{})) {
            return {};
        }
        return std::unexpected(ValidateParamError{
            .param_type = meta::type_id<Item>(),
            .message    = "Resource does not exist.",
        });
    }
    static Item get_param(State& state, const SystemMeta& meta, World& world, Tick tick) {
        if (const auto value =
                internal::get_entity_resource_ref<ExtractedWorld>(world, state.id, meta.last_run, tick)) {
            return Item(*value);
        }
        internal::missing_resource<ExtractedWorld>();
    }
};

template <>
struct epix::ecs::SystemParam<epix::ecs::ResMut<epix::app::ExtractedWorld>>
    : epix::ecs::SystemParam<epix::ecs::Res<epix::app::ExtractedWorld>> {
    using Item                     = ResMut<ExtractedWorld>;
    static constexpr bool readonly = false;

    static void init_access(const State& state, SystemMeta& meta, FilteredAccessSet& access, const World&) {
        if (access.combined_access().has_component_read(state.id)) {
            throw std::runtime_error(std::format(
                "ResMut<ExtractedWorld> in system [{}] conflicts with a previous ExtractedWorld access.", meta.name));
        }
        access.add_unfiltered_component_write(state.id);
        if (state.source_world_id) access.external_mut(*state.source_world_id).write_all();
    }
    static std::expected<void, ValidateParamError> validate_param(State& state, const SystemMeta& meta, World& world) {
        return SystemParam<Res<ExtractedWorld>>::validate_param(state, meta, world).transform_error([](auto err) {
            err.param_type = meta::type_id<Item>();
            return err;
        });
    }
    static Item get_param(State& state, const SystemMeta& meta, World& world, Tick tick) {
        if (const auto value =
                internal::get_entity_resource_mut<ExtractedWorld>(world, state.id, meta.last_run, tick)) {
            return Item(*value);
        }
        internal::missing_resource<ExtractedWorld>();
    }
};

static_assert(epix::ecs::system_param<epix::app::Extract<epix::ecs::ResMut<int>>>);
static_assert(epix::ecs::system_param<epix::ecs::Res<epix::app::ExtractedWorld>>);
static_assert(epix::ecs::system_param<epix::ecs::ResMut<epix::app::ExtractedWorld>>);
