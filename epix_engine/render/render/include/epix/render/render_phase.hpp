#pragma once

#ifndef EPIX_CXX_MODULE
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <epix/app.hpp>
#include <epix/common.hpp>
#include <epix/ecs.hpp>
#include <expected>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>
#include <webgpu/webgpu.hpp>
#endif

#include <epix/render/schedule.hpp>

namespace epix::render {
EPIX_EXPORT struct RenderPlugin;
}

namespace epix::render::phase {

/** A slot in one Render world's registry. IDs last as long as that registry. */
EPIX_EXPORT struct DrawId {
    std::uint32_t index                             = std::numeric_limits<std::uint32_t>::max();
    friend bool operator==(DrawId, DrawId) noexcept = default;
};

/** Published invocation. The provider owns any other data needed by the draw. */
EPIX_EXPORT struct PhaseItem {
    DrawId id;
    ecs::Entity entity;
};

EPIX_EXPORT struct DrawError {
    /** Normal control flow, for example when a pipeline is pending. Return before recording any commands. */
    struct Skip {};
    struct MissingRegistry {
        meta::type_index phase;
    };
    struct InvalidDrawId {
        std::uint32_t index;
        ecs::Entity entity;
    };
    struct InvalidRange {
        std::size_t first;
        std::size_t last;
        std::size_t size;
    };
    struct Custom {
        std::error_code code;
        std::string detail;
    };

    std::variant<Skip, MissingRegistry, InvalidDrawId, InvalidRange, Custom> data;
};

EPIX_EXPORT [[nodiscard]] EPIX_API std::string to_string(const DrawError& error);

/** Borrowed for a single invocation; the caller owns the pass. */
EPIX_EXPORT struct DrawCall {
    const ecs::World& world;
    ecs::Entity view;
    ecs::Entity entity;
    const wgpu::RenderPassEncoder& pass;
};

EPIX_EXPORT struct DrawFunction {
    virtual ~DrawFunction() = default;
    /** Initialize or refresh query state after structural ECS edits. Do not move entities
     * or resources here; earlier callbacks may already have refreshed their query state. */
    virtual void prepare(ecs::World&) {}
    /** Use read-only manual queries and call-local scratch. Set the required pipeline and bindings,
     * restore any overridden pass baseline (such as scissor), and do not end or retain the pass. */
    [[nodiscard]] virtual std::expected<void, DrawError> draw(const DrawCall&) const = 0;
};

EPIX_EXPORT class EPIX_API DrawFunctions;

/** A borrowed, draw-only handle. Use while the registry is alive and in its read phase. */
EPIX_EXPORT class DrawRef {
   public:
    [[nodiscard]] std::expected<void, DrawError> draw(const DrawCall& call) const { return function_->draw(call); }

   private:
    friend class DrawFunctions;

    explicit DrawRef(const DrawFunction& function) noexcept : function_(&function) {}

    const DrawFunction* function_;
};

/** One registry per Render world. Registration and lookup can run concurrently through Res.
 * Register before the renderer's exclusive prepare system to use a drawer in that
 * frame. A DrawRef can invoke a prepared drawer without holding a registry lock. */
EPIX_EXPORT class EPIX_API DrawFunctions {
   public:
    DrawFunctions();
    ~DrawFunctions();
    DrawFunctions(DrawFunctions&&) noexcept;
    DrawFunctions& operator=(DrawFunctions&&) noexcept;

    template <typename D>
        requires std::derived_from<std::remove_cvref_t<D>, DrawFunction> &&
                 std::constructible_from<std::remove_cvref_t<D>, D>
    DrawId add(D&& drawer) const {
        return add_with(ecs::Label::from_type<std::remove_cvref_t<D>>(), std::forward<D>(drawer));
    }

    /** Constructs D in the registry under its type label. */
    template <typename D, typename... Args>
        requires std::same_as<D, std::remove_cvref_t<D>> && std::derived_from<D, DrawFunction> &&
                 std::constructible_from<D, Args...>
    DrawId add(Args&&... args) const {
        return add_with<D>(ecs::Label::from_type<D>(), std::forward<Args>(args)...);
    }

    /** A repeated label selects the new slot; outstanding IDs still select their original drawers. */
    template <typename D>
        requires std::derived_from<std::remove_cvref_t<D>, DrawFunction> &&
                 std::constructible_from<std::remove_cvref_t<D>, D>
    DrawId add_with(ecs::Label label, D&& drawer) const {
        return insert(label, std::make_unique<std::remove_cvref_t<D>>(std::forward<D>(drawer)));
    }

    /** Constructs D in the registry under an explicit label, with the same remapping rules. */
    template <typename D, typename... Args>
        requires std::same_as<D, std::remove_cvref_t<D>> && std::derived_from<D, DrawFunction> &&
                 std::constructible_from<D, Args...>
    DrawId add_with(ecs::Label label, Args&&... args) const {
        return insert(label, std::make_unique<D>(std::forward<Args>(args)...));
    }

    [[nodiscard]] std::optional<DrawId> get_id(ecs::Label label) const;

    /** Returns an invocation handle for this registry's slot, or nullopt if it is absent. */
    [[nodiscard]] std::optional<DrawRef> get(DrawId id) const;
    [[nodiscard]] std::optional<DrawRef> get(ecs::Label label) const;

    /** Looks up the default type label used by add<D>(). */
    template <std::derived_from<DrawFunction> D>
    [[nodiscard]] std::optional<DrawRef> get() const {
        return get(ecs::Label::from_type<std::remove_cv_t<D>>());
    }

   private:
    friend struct epix::render::RenderPlugin;

    void prepare(ecs::World& world);
    DrawId insert(ecs::Label label, std::unique_ptr<DrawFunction> drawer) const;

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/** Per-view execution list. The phase owner and its producers decide publication and order. */
EPIX_EXPORT template <typename P>
struct RenderPhase {
    std::vector<PhaseItem> items;

    [[nodiscard]] std::expected<void, DrawError> render(const wgpu::RenderPassEncoder& pass,
                                                        const ecs::World& world,
                                                        ecs::Entity view) const {
        return render_range(pass, world, view, 0, items.size());
    }

    /** Visits the half-open range in publication order. A hard error stops this range, without undoing commands. */
    [[nodiscard]] std::expected<void, DrawError> render_range(const wgpu::RenderPassEncoder& pass,
                                                              const ecs::World& world,
                                                              ecs::Entity view,
                                                              std::size_t first,
                                                              std::size_t last) const {
        if (first > last || last > items.size()) {
            return std::unexpected(DrawError{DrawError::InvalidRange{first, last, items.size()}});
        }
        if (first == last) return {};
        const auto registry = world.get_resource<DrawFunctions>();
        if (!registry) return std::unexpected(DrawError{DrawError::MissingRegistry{meta::type_id<P>()}});
        const auto& drawers = registry->get();
        for (; first < last; ++first) {
            const auto [id, entity] = items[first];
            const auto drawer = drawers.get(id);
            if (!drawer) return std::unexpected(DrawError{DrawError::InvalidDrawId{id.index, entity}});
            if (auto result = drawer->draw({world, view, entity, pass});
                !result && !std::holds_alternative<DrawError::Skip>(result.error().data)) {
                return result;
            }
        }
        return {};
    }
};

/** Install on the Render app once for P. Its owner attaches RenderPhase<P> to participating views in Gather. */
EPIX_EXPORT template <typename P>
struct RenderPhasePlugin {
    void attach(app::App& target) const {
        target.add_systems(Render, ecs::into([](ecs::Query<ecs::Mut<RenderPhase<P>>> phases) {
                                       for (auto phase : phases.iter()) {
                                           if (!phase.get().items.empty()) phase->items.clear();
                                       }
                                   }).in_set(RenderSystems::Begin));
    }
};

}  // namespace epix::render::phase
