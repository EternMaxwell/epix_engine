#include <epix/render/render_phase.hpp>

#include <format>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <unordered_map>

namespace epix::render::phase {

struct DrawFunctions::Impl {
    std::shared_mutex mutex;
    std::vector<std::unique_ptr<DrawFunction>> drawers;
    std::unordered_map<ecs::Label, DrawId> labels;
};

DrawFunctions::DrawFunctions() : impl_(std::make_unique<Impl>()) {}
DrawFunctions::~DrawFunctions() = default;
DrawFunctions::DrawFunctions(DrawFunctions&&) noexcept = default;
DrawFunctions& DrawFunctions::operator=(DrawFunctions&&) noexcept = default;

DrawId DrawFunctions::insert(ecs::Label label, std::unique_ptr<DrawFunction> drawer) const {
    std::unique_lock lock(impl_->mutex);
    auto& drawers = impl_->drawers;
    if (drawers.size() == std::numeric_limits<std::uint32_t>::max()) {
        throw std::length_error("draw function ID space exhausted");
    }
    const DrawId id{static_cast<std::uint32_t>(drawers.size())};
    drawers.push_back(std::move(drawer));
    try {
        impl_->labels.insert_or_assign(label, id);
    } catch (...) {
        drawer = std::move(drawers.back());
        drawers.pop_back();
        throw;
    }
    return id;
}

std::optional<DrawId> DrawFunctions::get_id(ecs::Label label) const {
    std::shared_lock lock(impl_->mutex);
    if (auto it = impl_->labels.find(label); it != impl_->labels.end()) return it->second;
    return std::nullopt;
}

std::optional<DrawRef> DrawFunctions::get(DrawId id) const {
    std::shared_lock lock(impl_->mutex);
    if (id.index >= impl_->drawers.size()) return std::nullopt;
    return DrawRef(*impl_->drawers[id.index]);
}

std::optional<DrawRef> DrawFunctions::get(ecs::Label label) const {
    std::shared_lock lock(impl_->mutex);
    if (auto it = impl_->labels.find(label); it != impl_->labels.end()) {
        return DrawRef(*impl_->drawers[it->second.index]);
    }
    return std::nullopt;
}

void DrawFunctions::prepare(ecs::World& world) {
    // The scheduler grants exclusive access. Do not register drawers from prepare callbacks.
    for (auto& drawer : impl_->drawers) drawer->prepare(world);
}

std::string to_string(const DrawError& error) {
    return std::visit(
        [](const auto& cause) -> std::string {
            using T = std::remove_cvref_t<decltype(cause)>;
            if constexpr (std::same_as<T, DrawError::Skip>) {
                return "draw skipped";
            } else if constexpr (std::same_as<T, DrawError::MissingRegistry>) {
                return std::format("missing draw function registry for phase {}", cause.phase.short_name());
            } else if constexpr (std::same_as<T, DrawError::InvalidDrawId>) {
                return std::format("unregistered draw function {} for entity {}v{}", cause.index, cause.entity.index,
                                   cause.entity.generation);
            } else if constexpr (std::same_as<T, DrawError::InvalidRange>) {
                return std::format("invalid draw range [{}, {}) for phase with {} items", cause.first, cause.last,
                                   cause.size);
            } else {
                return cause.detail.empty() ? cause.code.message() : cause.detail;
            }
        },
        error.data);
}

}  // namespace epix::render::phase
