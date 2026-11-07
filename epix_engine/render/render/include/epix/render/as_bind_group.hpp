#pragma once

#ifndef EPIX_CXX_MODULE
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <epix/common.hpp>
#include <epix/ecs.hpp>
#include <expected>
#include <format>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>
#include <webgpu/webgpu.hpp>
#endif

#include <epix/render/bindless.hpp>

namespace epix::render::render_resource {

/**
 * @brief Trait to specialize for a bind-group-compatible type (Bevy
 * `AsBindGroup` derive; C++ has no derive macro, so the specialization
 * declares the layout entries and unprepared-resource factory explicitly).
 * Specialize with:
 * - `Data`      - associated data carried by the prepared bind group.
 * - `Param`     - system-param tuple of resources needed to build the group.
 * - `label()`   - stable label for the layout and bind group.
 * - `layout_entries(device, force_no_bindless)` - device-selected entries.
 * - `unprepared_bind_group(device, layout, component, param, force_no_bindless)` - owns the
 *   resources.
 * - `as_bind_group(device, layout, component, param)` - prepared factory. Inherit
 *   `AsBindGroupBase` for the native default or supply a direct implementation.
 * @tparam C The component type.
 */
EPIX_EXPORT template <typename C>
struct AsBindGroup;

/** @brief The bind group cannot be generated yet. Retry on the next update
 * (Bevy `AsBindGroupError::RetryNextUpdate`). */
EPIX_EXPORT struct RetryBindGroupNextUpdate {};

/** @brief The specialization must create its bind group itself because its
 * resources cannot be materialized by the default helper (Bevy
 * `AsBindGroupError::CreateBindGroupDirectly`). */
EPIX_EXPORT struct CreateBindGroupDirectly {};

/** @brief An image sampler is incompatible with its declared binding type
 * (Bevy `AsBindGroupError::InvalidSamplerType`). */
EPIX_EXPORT struct InvalidSamplerType {
    std::uint32_t binding = 0;
    std::string provided_sampler_type;
    std::string required_sampler_types;
};

/** @brief Bind-group preparation failures. This tagged union replaces the
 * former enum discriminator and preserves Bevy's payload-bearing errors. */
EPIX_EXPORT using AsBindGroupError =
    std::variant<RetryBindGroupNextUpdate, CreateBindGroupDirectly, InvalidSamplerType>;

[[nodiscard]] inline std::string as_bind_group_error_message(const AsBindGroupError& error) {
    return std::visit(
        [](const auto& value) -> std::string {
            using T = std::remove_cvref_t<decltype(value)>;
            if constexpr (std::same_as<T, RetryBindGroupNextUpdate>) {
                return "the bind group could not be generated; retry next update";
            } else if constexpr (std::same_as<T, CreateBindGroupDirectly>) {
                return "the bind group must be created directly by its specialization";
            } else {
                return std::format("binding {} has sampler type '{}' but requires '{}'", value.binding,
                                   value.provided_sampler_type, value.required_sampler_types);
            }
        },
        error);
}

/** @brief Bytes owned by an AsBindGroup binding. This is not directly a
 * WebGPU binding; a higher-level allocator must first materialize it in a
 * buffer, as with Bevy's `OwnedData`. */
EPIX_EXPORT class OwnedData {
   public:
    OwnedData() = default;
    explicit OwnedData(std::vector<std::byte> bytes) : m_bytes(std::move(bytes)) {}

    [[nodiscard]] std::span<const std::byte> bytes() const noexcept { return m_bytes; }
    [[nodiscard]] std::span<std::byte> bytes_mut() noexcept { return m_bytes; }

   private:
    std::vector<std::byte> m_bytes;
};

/** @brief An owned resource for one bind-group binding (Bevy's
 * `OwnedBindingResource`). Direct wgpu handles are used where C++ WebGPU has
 * no borrowed `BindingResource` counterpart. */
EPIX_EXPORT using OwnedBindingResource = std::variant<wgpu::Buffer,
                                                      std::pair<wgpu::TextureViewDimension, wgpu::TextureView>,
                                                      std::pair<wgpu::SamplerBindingType, wgpu::Sampler>,
                                                      OwnedData>;

/** @brief Ordered binding-index/resource ownership shared by prepared and
 * unprepared bind groups (Bevy's `BindingResources`). */
EPIX_EXPORT class EPIX_API BindingResources {
   public:
    using value_type = std::pair<std::uint32_t, OwnedBindingResource>;

    BindingResources() = default;
    explicit BindingResources(std::vector<value_type> resources) : m_resources(std::move(resources)) {}

    [[nodiscard]] static OwnedBindingResource buffer(wgpu::Buffer buffer) { return buffer; }
    [[nodiscard]] static OwnedBindingResource texture_view(wgpu::TextureViewDimension dimension,
                                                           wgpu::TextureView texture_view) {
        return std::pair{dimension, std::move(texture_view)};
    }
    [[nodiscard]] static OwnedBindingResource sampler(wgpu::SamplerBindingType type, wgpu::Sampler sampler) {
        return std::pair{type, std::move(sampler)};
    }
    [[nodiscard]] static OwnedBindingResource data(OwnedData data) { return data; }

    void push_back(std::uint32_t binding, OwnedBindingResource resource) {
        m_resources.emplace_back(binding, std::move(resource));
    }

    [[nodiscard]] std::span<const value_type> resources() const noexcept { return m_resources; }
    [[nodiscard]] std::span<value_type> resources_mut() noexcept { return m_resources; }

    /** @brief Materialize WebGPU entries in preserved input order. `OwnedData`
     * intentionally has no direct entry, so its specialization must use the
     * direct creation path. */
    [[nodiscard]] std::expected<std::vector<wgpu::BindGroupEntry>, AsBindGroupError> entries() const;

   private:
    std::vector<value_type> m_resources;
};

/** @brief Binding ownership before a bind group is constructed (Bevy's
 * `UnpreparedBindGroup`). */
EPIX_EXPORT struct UnpreparedBindGroup {
    BindingResources bindings;
};

/**
 * @brief A prepared bind group plus per-binding resources (Bevy
 * `PreparedBindGroup`).
 */
EPIX_EXPORT struct PreparedBindGroup {
    /** @brief The created bind group. */
    wgpu::BindGroup bind_group;
    /** @brief Ordered resource ownership for all bindings. */
    BindingResources bindings;
};

namespace detail {
EPIX_EXPORT template <typename C>
concept AsBindGroupSource = requires {
    typename AsBindGroup<C>::Data;
    typename AsBindGroup<C>::Param;
    requires ecs::system_param<typename AsBindGroup<C>::Param>;
    { AsBindGroup<C>::label() } -> std::convertible_to<std::string_view>;
    {
        AsBindGroup<C>::layout_entries(std::declval<const wgpu::Device&>(), false)
    } -> std::same_as<std::vector<wgpu::BindGroupLayoutEntry>>;
    { AsBindGroup<C>::bind_group_data(std::declval<const C&>()) } -> std::same_as<typename AsBindGroup<C>::Data>;
    {
        AsBindGroup<C>::unprepared_bind_group(std::declval<const wgpu::Device&>(),
                                              std::declval<const wgpu::BindGroupLayout&>(), std::declval<const C&>(),
                                              std::declval<typename AsBindGroup<C>::Param&>(), false)
    } -> std::same_as<std::expected<UnpreparedBindGroup, AsBindGroupError>>;
    // The bindless surface, which Bevy's derive emits for every type deriving `AsBindGroup`.
    // Defaulted there, and a specialization cannot inherit the primary template's members,
    // so a specialization carries them by inheriting `AsBindGroupBase`.
    { AsBindGroup<C>::bindless_slot_count() } -> std::same_as<std::optional<BindlessSlabResourceLimit>>;
    { AsBindGroup<C>::bindless_descriptor() } -> std::same_as<std::optional<BindlessDescriptor>>;
    { AsBindGroup<C>::bindless_supported(std::declval<const wgpu::Device&>()) } -> std::same_as<bool>;
};

}  // namespace detail

/** @brief The default members of Bevy's `AsBindGroup` trait, carried by
 * a C++ specialization through inheritance.
 *
 * Bevy's derive emits these per type, only for one marked bindless, and bakes the type's two
 * counts into the generated `bindless_supported` - so its callers pass only the device. A C++
 * full specialization of `AsBindGroup` cannot inherit members from the primary template, so
 * the defaults live here and the specialization inherits them. A type that
 * opts in hides `bindless_supported` with a one-argument overload calling the counted one
 * with its own values.
 *
 * The name is this port's: Bevy has no such type, the members belonging to `AsBindGroup`
 * there. The base is the carrier C++ needs for the defaults. */
EPIX_EXPORT struct AsBindGroupBase {
    /** @brief How many slots this type's bindless slabs hold, or nothing when it is not
     *  bindless. Bevy's derive supplies `Some(Auto)` or `Some(Custom(n))` for a type marked
     *  `#[bindless]` and nothing for one that is not. */
    [[nodiscard]] static std::optional<BindlessSlabResourceLimit> bindless_slot_count() { return std::nullopt; }

    /** @brief This type's bindless resources, or nothing when it has none. */
    [[nodiscard]] static std::optional<BindlessDescriptor> bindless_descriptor() { return std::nullopt; }

    /** @brief Whether the device can support this type's bindless arrays.
     *
     *  Bevy's derive bakes the type's two counts into the generated method, so its callers
     *  pass only the device; a type that opts in hides this with an overload that calls the
     *  counted one below with its own values. The trait's default is true, not a
     *  hardware query or an opt-in: a type still needs a bindless slot count.
     *  Handwritten implementations may retain this default, as in native Bevy. */
    [[nodiscard]] static bool bindless_supported(const wgpu::Device& device) {
        (void)device;
        return true;
    }

    /** @brief Whether the device can support a bindless array with @p bindless_count slots
     *  holding @p sampler_binding_count sampler bindings - the derive's condition verbatim:
     *  the buffer and texture binding-array features, storage buffers, and enough samplers
     *  for every sampler binding in the array. Bevy's macro knows the two counts at compile
     *  time; with no derive they are parameters. */
    [[nodiscard]] static bool bindless_supported(const wgpu::Device& device,
                                                 std::uint32_t sampler_binding_count,
                                                 std::uint32_t bindless_count) {
        if (!device.hasFeature(wgpu::FeatureName::eBufferBindingArray) ||
            !device.hasFeature(wgpu::FeatureName::eTextureBindingArray)) {
            return false;
        }
        wgpu::Limits limits;
        if (device.getLimits(&limits) != wgpu::Status::eSuccess) return false;
        return limits.maxStorageBuffersPerShaderStage > 0 &&
               limits.maxSamplersPerShaderStage >= sampler_binding_count * bindless_count;
    }

    /** @brief Native AsBindGroup's default preparation. Specializations may
     * hide this with their own prepared factory, including direct bind-group
     * creation when unprepared_bind_group cannot describe the resources. */
    template <typename C>
        requires detail::AsBindGroupSource<C>
    static std::expected<PreparedBindGroup, AsBindGroupError> as_bind_group(
        const wgpu::Device& device, const wgpu::BindGroupLayout& layout,
        const C& component, typename AsBindGroup<C>::Param& param);
};

/** @brief Complete native AsBindGroup contract, including the prepared
 * factory that the default helper or consumer actually invokes. */
EPIX_EXPORT template <typename C>
concept AsBindGroupImpl = detail::AsBindGroupSource<C> && requires(
    const wgpu::Device& device, const wgpu::BindGroupLayout& layout,
    const C& component, typename AsBindGroup<C>::Param& param) {
    { AsBindGroup<C>::as_bind_group(device, layout, component, param) }
        -> std::same_as<std::expected<PreparedBindGroup, AsBindGroupError>>;
};

/** @brief The additional Clone/Eq/Hash bound used by material plugin pipeline
 * keys. General AsBindGroup data deliberately need not satisfy this concept. */
EPIX_EXPORT template <typename C>
concept AsBindGroupDataKey = AsBindGroupImpl<C> &&
    std::copy_constructible<typename AsBindGroup<C>::Data> &&
    std::equality_comparable<typename AsBindGroup<C>::Data> &&
    requires(const typename AsBindGroup<C>::Data& data) {
        { std::hash<typename AsBindGroup<C>::Data>{}(data) } -> std::convertible_to<std::size_t>;
    };

/** @brief Create a bind group layout from the declared entries. */
EPIX_EXPORT inline wgpu::BindGroupLayout create_bind_group_layout(const wgpu::Device& device,
                                                                  std::span<const wgpu::BindGroupLayoutEntry> entries,
                                                                  std::string_view label = "AsBindGroup Layout") {
    return device.createBindGroupLayout(wgpu::BindGroupLayoutDescriptor().setLabel(label.data()).setEntries(entries));
}

/** @brief Create a bind group from per-binding entries. */
EPIX_EXPORT inline wgpu::BindGroup create_bind_group(const wgpu::Device& device,
                                                     const wgpu::BindGroupLayout& layout,
                                                     std::span<const wgpu::BindGroupEntry> entries,
                                                     std::string_view label = "AsBindGroup") {
    std::vector<wgpu::BindGroupEntry> raw_entries(entries.begin(), entries.end());
    return device.createBindGroup(
        wgpu::BindGroupDescriptor().setLabel(label.data()).setLayout(layout).setEntries(std::move(raw_entries)));
}

/** @brief Create this type's layout with its stable label (Bevy
 * `AsBindGroup::bind_group_layout`). */
EPIX_EXPORT template <AsBindGroupImpl C>
wgpu::BindGroupLayout bind_group_layout(const wgpu::Device& device) {
    const auto entries = AsBindGroup<C>::layout_entries(device, false);
    return create_bind_group_layout(device, entries, AsBindGroup<C>::label());
}

template <typename C>
    requires detail::AsBindGroupSource<C>
std::expected<PreparedBindGroup, AsBindGroupError> AsBindGroupBase::as_bind_group(
    const wgpu::Device& device, const wgpu::BindGroupLayout& layout,
    const C& component, typename AsBindGroup<C>::Param& param) {
    auto unprepared = AsBindGroup<C>::unprepared_bind_group(device, layout, component, param, false);
    if (!unprepared) {
        return std::unexpected(std::move(unprepared.error()));
    }
    auto entries = unprepared->bindings.entries();
    if (!entries) {
        return std::unexpected(std::move(entries.error()));
    }
    PreparedBindGroup prepared;
    prepared.bind_group = create_bind_group(device, layout, *entries, AsBindGroup<C>::label());
    prepared.bindings   = std::move(unprepared->bindings);
    return prepared;
}

/** @brief Dispatch the specialization's prepared factory, or the inherited
 * native default. In particular, CreateBindGroupDirectly is not consumed by a
 * default fallback when a specialization supplies its own as_bind_group. */
EPIX_EXPORT template <AsBindGroupImpl C>
std::expected<PreparedBindGroup, AsBindGroupError> as_bind_group(
    const wgpu::Device& device, const wgpu::BindGroupLayout& layout,
    const C& component, typename AsBindGroup<C>::Param& param) {
    return AsBindGroup<C>::as_bind_group(device, layout, component, param);
}

}  // namespace epix::render::render_resource
