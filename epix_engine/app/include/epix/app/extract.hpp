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
 *  source world for the current App::extract call. Its state is bound to that source WorldId.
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

/** @brief Borrows the source system parameter by reference for the duration of the system call. */
template <typename T>
struct Extract<T&> : std::reference_wrapper<T> {
    using std::reference_wrapper<T>::reference_wrapper;
};

EPIX_EXPORT struct EPIX_API App;
namespace detail {
class ExtractContext {
    friend struct epix::app::App;
    template <typename>
    friend struct epix::ecs::SystemParam;

    struct ExtractedWorld {
        std::reference_wrapper<ecs::World> world;
    };
};
}  // namespace detail
}  // namespace epix::app

template <typename T>
struct epix::ecs::SystemParam<epix::app::Extract<T>> : epix::ecs::ParamBase {
   private:
    using ExtractedWorld = epix::app::detail::ExtractContext::ExtractedWorld;

   public:
    using Base = SystemParam<T>;
    using Item = epix::app::Extract<typename Base::Item>;

    struct State {
        typename Base::State source;
        TypeId extracted_world;
        WorldId source_world_id;
        SystemMeta source_meta;
        FilteredAccessSet source_access;
    };

    static constexpr bool readonly  = Base::readonly;
    static constexpr bool exclusive = internal::system_param_is_exclusive<T>;

    static State init_state(World& world) {
        auto& source_world = world.resource<ExtractedWorld>().world.get();
        State state{
            .source          = Base::init_state(source_world),
            .extracted_world = world.template register_resource<ExtractedWorld>(),
            .source_world_id = source_world.id(),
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
        if (exclusive || state.source_meta.is_exclusive()) {
            meta.flags = static_cast<SystemFlagBits>(meta.flags | SystemFlagBits::EXCLUSIVE);
        }
        FilteredAccessSet param_access;
        param_access.add_unfiltered_component_read(state.extracted_world);
        param_access.external_mut(state.source_world_id.get()).extend(state.source_access);
        if (!access.is_compatible(param_access)) {
            throw std::runtime_error(
                std::format("Extract<{}> in system [{}] conflicts with previous params.",
                            meta::type_id<T>().name(), meta.name));
        }
        access.extend(std::move(param_access));
    }
    static std::expected<void, ValidateParamError> validate_param(State& state, const SystemMeta&, World& world) {
        if (auto ew = world.get_resource<ExtractedWorld>()) {
            auto& source = ew->get().world.get();
            if (source.id() != state.source_world_id) {
                return std::unexpected(ValidateParamError{
                    .param_type = meta::type_id<Item>(),
                    .message    = "Extract parameter was initialized for a different source world.",
                });
            }
            return Base::validate_param(state.source, state.source_meta, source);
        }
        return std::unexpected(ValidateParamError{
            .param_type = meta::type_id<epix::app::Extract<T>>(),
            .message    = "No active App::extract source world.",
        });
    }
    static Item get_param(State& state, const SystemMeta&, World& world, Tick) {
        auto& extracted_world      = world.resource<ExtractedWorld>().world.get();
        const Tick source_tick     = extracted_world.increment_change_tick();
        Item item(Base::get_param(state.source, state.source_meta, extracted_world, source_tick));
        state.source_meta.last_run = source_tick;
        return item;
    }
};

static_assert(epix::ecs::system_param<epix::app::Extract<epix::ecs::ResMut<int>>>);
