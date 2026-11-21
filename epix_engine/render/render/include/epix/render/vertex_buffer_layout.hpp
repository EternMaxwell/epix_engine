#pragma once

#ifndef EPIX_CXX_MODULE
#include <algorithm>
#include <compare>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <epix/common.hpp>
#include <expected>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <type_traits>
#include <unordered_set>
#include <utility>
#include <vector>
#include <webgpu/webgpu.hpp>
#endif

namespace epix::render {

/** @brief Byte size of one element of a WebGPU vertex attribute format (`0` if unrecognized). */
EPIX_EXPORT [[nodiscard]] constexpr std::size_t vertex_format_size(wgpu::VertexFormat format) noexcept {
    switch (format) {
        case wgpu::VertexFormat::eUint8:
        case wgpu::VertexFormat::eSint8:
        case wgpu::VertexFormat::eUnorm8:
        case wgpu::VertexFormat::eSnorm8:
            return 1;
        case wgpu::VertexFormat::eUint8x2:
        case wgpu::VertexFormat::eSint8x2:
        case wgpu::VertexFormat::eUnorm8x2:
        case wgpu::VertexFormat::eSnorm8x2:
        case wgpu::VertexFormat::eUint16:
        case wgpu::VertexFormat::eSint16:
        case wgpu::VertexFormat::eUnorm16:
        case wgpu::VertexFormat::eSnorm16:
        case wgpu::VertexFormat::eFloat16:
            return 2;
        case wgpu::VertexFormat::eUint8x4:
        case wgpu::VertexFormat::eSint8x4:
        case wgpu::VertexFormat::eUnorm8x4:
        case wgpu::VertexFormat::eSnorm8x4:
        case wgpu::VertexFormat::eUint16x2:
        case wgpu::VertexFormat::eSint16x2:
        case wgpu::VertexFormat::eUnorm16x2:
        case wgpu::VertexFormat::eSnorm16x2:
        case wgpu::VertexFormat::eFloat16x2:
        case wgpu::VertexFormat::eFloat32:
        case wgpu::VertexFormat::eUint32:
        case wgpu::VertexFormat::eSint32:
        case wgpu::VertexFormat::eUnorm10_10_10_2:
        case wgpu::VertexFormat::eUnorm8x4BGRA:
            return 4;
        case wgpu::VertexFormat::eUint16x4:
        case wgpu::VertexFormat::eSint16x4:
        case wgpu::VertexFormat::eUnorm16x4:
        case wgpu::VertexFormat::eSnorm16x4:
        case wgpu::VertexFormat::eFloat16x4:
        case wgpu::VertexFormat::eFloat32x2:
        case wgpu::VertexFormat::eUint32x2:
        case wgpu::VertexFormat::eSint32x2:
            return 8;
        case wgpu::VertexFormat::eFloat32x3:
        case wgpu::VertexFormat::eUint32x3:
        case wgpu::VertexFormat::eSint32x3:
            return 12;
        case wgpu::VertexFormat::eFloat32x4:
        case wgpu::VertexFormat::eUint32x4:
        case wgpu::VertexFormat::eSint32x4:
            return 16;
        default:
            return 0;
    }
}

/** @brief Unique semantic identifier of a vertex attribute. */
EPIX_EXPORT struct VertexAttributeId {
    std::uint64_t value                                        = 0;
    constexpr auto operator<=>(const VertexAttributeId&) const noexcept = default;
};

/** @brief One concrete attribute entry inside an interleaved GPU vertex buffer layout. */
EPIX_EXPORT struct VertexBufferAttribute {
    std::uint64_t offset          = 0;
    wgpu::VertexFormat format     = wgpu::VertexFormat::eFloat32;
    std::uint32_t shader_location = 0;

    bool operator==(const VertexBufferAttribute&) const noexcept = default;

    /** @brief Set the byte offset of this attribute within the vertex buffer. */
    auto&& set_offset(this auto&& self, std::uint64_t value) {
        self.offset = value;
        return std::forward<decltype(self)>(self);
    }
    /** @brief Set the attribute's format. */
    auto&& set_format(this auto&& self, wgpu::VertexFormat value) {
        self.format = value;
        return std::forward<decltype(self)>(self);
    }
    /** @brief Set the shader location this attribute binds to. */
    auto&& set_shader_location(this auto&& self, std::uint32_t value) {
        self.shader_location = value;
        return std::forward<decltype(self)>(self);
    }
};

/** @brief Pipeline request binding a semantic vertex attribute id to a shader location. */
EPIX_EXPORT struct VertexAttributeDescriptor {
    std::uint32_t shader_location = 0;
    VertexAttributeId id{};
    std::string_view name;

    /** @brief Construct a descriptor from `(shader_location, id, name)`. */
    static constexpr VertexAttributeDescriptor make(std::uint32_t shader_location,
                                                    VertexAttributeId id,
                                                    std::string_view name) noexcept {
        return VertexAttributeDescriptor{shader_location, id, name};
    }

    bool operator==(const VertexAttributeDescriptor&) const noexcept = default;
};

/** @brief Describes one named semantic vertex attribute, its stable ID, and its element format. */
EPIX_EXPORT struct VertexAttribute {
    std::string_view name;
    VertexAttributeId id{};
    wgpu::VertexFormat format = wgpu::VertexFormat::eFloat32;

    constexpr operator VertexAttributeId() const noexcept { return id; }

    /** @brief Bind this attribute to a shader input location for `VertexBufferLayout::get_layout()`. */
    [[nodiscard]] constexpr VertexAttributeDescriptor at_shader_location(
        std::uint32_t shader_location) const noexcept {
        return VertexAttributeDescriptor{
            .shader_location = shader_location,
            .id              = id,
            .name            = name,
        };
    }

    bool operator==(const VertexAttribute&) const noexcept = default;
};

/** @brief Ordered map of attribute ID to `VertexAttribute` plus primitive topology. */
EPIX_EXPORT struct VertexAttributeLayout : std::map<VertexAttributeId, VertexAttribute> {
    wgpu::PrimitiveTopology primitive_type = wgpu::PrimitiveTopology::eTriangleList;

    bool operator==(const VertexAttributeLayout& other) const noexcept {
        return primitive_type == other.primitive_type &&
               static_cast<const std::map<VertexAttributeId, VertexAttribute>&>(*this) ==
                   static_cast<const std::map<VertexAttributeId, VertexAttribute>&>(other);
    }

    /** @brief Return whether this layout contains an attribute matching both ID and descriptor. */
    [[nodiscard]] bool contains_attribute(const VertexAttribute& attribute) const noexcept {
        const auto it = this->find(attribute.id);
        return it != this->end() && it->second == attribute;
    }
    /** @brief Insert or overwrite a semantic attribute keyed by its ID. */
    void add_attribute(const VertexAttribute& attribute) { this->insert_or_assign(attribute.id, attribute); }
    /** @brief Get a const reference to an attribute matching both ID and descriptor. */
    [[nodiscard]] std::optional<std::reference_wrapper<const VertexAttribute>> get_attribute(
        const VertexAttribute& attribute) const noexcept {
        const auto it = this->find(attribute.id);
        if (it != this->end() && it->second == attribute) return std::cref(it->second);
        return std::nullopt;
    }
    /** @brief Get a const reference to an attribute by ID. */
    [[nodiscard]] std::optional<std::reference_wrapper<const VertexAttribute>> get_attribute(
        VertexAttributeId id) const noexcept {
        const auto it = this->find(id);
        if (it != this->end()) return std::cref(it->second);
        return std::nullopt;
    }
    /** @brief Get a mutable reference to an attribute matching both ID and descriptor. */
    [[nodiscard]] std::optional<std::reference_wrapper<VertexAttribute>> get_attribute_mut(
        const VertexAttribute& attribute) noexcept {
        const auto it = this->find(attribute.id);
        if (it != this->end() && it->second == attribute) return std::ref(it->second);
        return std::nullopt;
    }
    /** @brief Get a mutable reference to an attribute by ID. */
    [[nodiscard]] std::optional<std::reference_wrapper<VertexAttribute>> get_attribute_mut(
        VertexAttributeId id) noexcept {
        const auto it = this->find(id);
        if (it != this->end()) return std::ref(it->second);
        return std::nullopt;
    }
};

/** @brief Structured error returned when a requested vertex attribute is absent from a buffer layout. */
EPIX_EXPORT struct MissingVertexAttributeError {
    std::optional<std::string_view> pipeline_type{};
    VertexAttributeId id{};
    std::string_view name;

    bool operator==(const MissingVertexAttributeError&) const noexcept = default;
};

/** @brief Concrete WebGPU-level interleaved vertex buffer layout: element stride, step mode, and attribute bindings. */
EPIX_EXPORT struct RawVertexBufferLayout {
    std::uint64_t array_stride     = 0;
    wgpu::VertexStepMode step_mode = wgpu::VertexStepMode::eVertex;
    std::vector<VertexBufferAttribute> attributes;

    /** @brief Densely pack vertex formats in iteration order without padding. */
    template <std::ranges::input_range Formats>
        requires std::same_as<std::ranges::range_value_t<Formats>, wgpu::VertexFormat> &&
                 std::convertible_to<std::ranges::range_reference_t<Formats>, wgpu::VertexFormat>
    static RawVertexBufferLayout from_vertex_formats(wgpu::VertexStepMode step_mode, Formats&& vertex_formats) {
        RawVertexBufferLayout layout{.step_mode = step_mode};
        std::uint32_t shader_location = 0;
        for (const wgpu::VertexFormat format : vertex_formats) layout.append_format(format, shader_location++);
        return layout;
    }

    /** @brief Append a densely packed attribute at the current `array_stride` and advance `array_stride`. */
    EPIX_API void append_format(wgpu::VertexFormat format, std::uint32_t shader_location);

    /** @brief Consume the layout and shift every attribute's shader location. */
    RawVertexBufferLayout offset_locations_by(std::uint32_t location) && {
        for (auto& attribute : attributes) attribute.shader_location += location;
        return std::move(*this);
    }

    bool operator==(const RawVertexBufferLayout& other) const noexcept = default;

    /** @brief Set the byte stride between consecutive elements. */
    auto&& set_array_stride(this auto&& self, std::uint64_t value) {
        self.array_stride = value;
        return std::forward<decltype(self)>(self);
    }
    /** @brief Set whether the buffer advances per vertex or per instance. */
    auto&& set_step_mode(this auto&& self, wgpu::VertexStepMode value) {
        self.step_mode = value;
        return std::forward<decltype(self)>(self);
    }
    /** @brief Set the attribute list from a range of `VertexBufferAttribute`. */
    auto&& set_attributes(this auto&& self, std::ranges::range auto&& values)
        requires std::convertible_to<std::ranges::range_value_t<decltype(values)>, VertexBufferAttribute>
    {
        self.attributes =
            std::ranges::to<std::vector<VertexBufferAttribute>>(std::forward<decltype(values)>(values));
        return std::forward<decltype(self)>(self);
    }
};

/** @brief Interleaved vertex-buffer layout pairing semantic attribute IDs with their concrete raw buffer layout. */
EPIX_EXPORT struct VertexBufferLayout {
    VertexBufferLayout(std::vector<VertexAttributeId> attribute_ids, RawVertexBufferLayout layout)
        : attribute_ids_(std::move(attribute_ids)), layout_(std::move(layout)) {}

    /** @brief Return whether `attribute_id` is present in this layout. */
    [[nodiscard]] bool contains(VertexAttributeId attribute_id) const noexcept {
        return std::ranges::find(attribute_ids_, attribute_id) != attribute_ids_.end();
    }
    /** @brief Semantic attribute IDs ordered correspondingly to `layout().attributes`. */
    [[nodiscard]] std::span<const VertexAttributeId> attribute_ids() const noexcept { return attribute_ids_; }
    /** @brief Concrete raw interleaved vertex buffer layout. */
    [[nodiscard]] const RawVertexBufferLayout& layout() const noexcept { return layout_; }

    /** @brief Project and remap requested semantic attributes onto their target shader locations. */
    [[nodiscard]] std::expected<RawVertexBufferLayout, MissingVertexAttributeError> get_layout(
        std::span<const VertexAttributeDescriptor> attribute_descriptors) const {
        std::vector<VertexBufferAttribute> attributes;
        attributes.reserve(attribute_descriptors.size());
        for (const auto& descriptor : attribute_descriptors) {
            const auto it = std::ranges::find(attribute_ids_, descriptor.id);
            if (it == attribute_ids_.end()) {
                return std::unexpected(MissingVertexAttributeError{
                    .pipeline_type = std::nullopt,
                    .id            = descriptor.id,
                    .name          = descriptor.name,
                });
            }
            const auto index = static_cast<std::size_t>(std::distance(attribute_ids_.begin(), it));
            const auto& raw  = layout_.attributes[index];
            attributes.push_back(VertexBufferAttribute{
                .offset          = raw.offset,
                .format          = raw.format,
                .shader_location = descriptor.shader_location,
            });
        }
        return RawVertexBufferLayout{
            .array_stride = layout_.array_stride,
            .step_mode    = layout_.step_mode,
            .attributes   = std::move(attributes),
        };
    }

    bool operator==(const VertexBufferLayout&) const noexcept = default;

   private:
    std::vector<VertexAttributeId> attribute_ids_;
    RawVertexBufferLayout layout_;
};

/** @brief Shared reference to an interned `VertexBufferLayout` with pointer equality and pointer hashing. */
EPIX_EXPORT struct VertexBufferLayoutRef {
    std::shared_ptr<const VertexBufferLayout> value;

    bool operator==(const VertexBufferLayoutRef& other) const noexcept { return value.get() == other.value.get(); }
};

}  // namespace epix::render

/** @brief Hash specialization for `epix::render::VertexAttributeId`. */
template <>
struct std::hash<epix::render::VertexAttributeId> {
    std::size_t operator()(const epix::render::VertexAttributeId& id) const noexcept {
        return std::hash<std::uint64_t>{}(id.value);
    }
};

/** @brief Hash specialization for `epix::render::VertexBufferAttribute`. */
template <>
struct std::hash<epix::render::VertexBufferAttribute> {
    std::size_t operator()(const epix::render::VertexBufferAttribute& value) const noexcept {
        std::size_t hash   = std::hash<std::uint64_t>{}(value.offset);
        const auto combine = [&hash](std::size_t part) { hash ^= part + 0x9e3779b9 + (hash << 6) + (hash >> 2); };
        combine(std::hash<std::underlying_type_t<wgpu::VertexFormat>>{}(
            static_cast<std::underlying_type_t<wgpu::VertexFormat>>(value.format)));
        combine(std::hash<std::uint32_t>{}(value.shader_location));
        return hash;
    }
};

/** @brief Hash specialization for `epix::render::RawVertexBufferLayout`. */
template <>
struct std::hash<epix::render::RawVertexBufferLayout> {
    std::size_t operator()(const epix::render::RawVertexBufferLayout& value) const noexcept {
        std::size_t hash   = std::hash<std::uint64_t>{}(value.array_stride);
        const auto combine = [&hash](std::size_t part) { hash ^= part + 0x9e3779b9 + (hash << 6) + (hash >> 2); };
        combine(std::hash<std::underlying_type_t<wgpu::VertexStepMode>>{}(
            static_cast<std::underlying_type_t<wgpu::VertexStepMode>>(value.step_mode)));
        for (const auto& attribute : value.attributes) {
            combine(std::hash<epix::render::VertexBufferAttribute>{}(attribute));
        }
        return hash;
    }
};

/** @brief Hash specialization for `epix::render::VertexBufferLayoutRef`. */
template <>
struct std::hash<epix::render::VertexBufferLayoutRef> {
    std::size_t operator()(const epix::render::VertexBufferLayoutRef& value) const noexcept {
        return std::hash<const epix::render::VertexBufferLayout*>{}(value.value.get());
    }
};

namespace epix::render {

/** @brief Interning store for `VertexBufferLayout` instances deduplicated by structural content. */
EPIX_EXPORT struct VertexBufferLayouts {
    /** @brief Insert `layout`, reusing the existing shared instance if an identical layout is already stored. */
    [[nodiscard]] VertexBufferLayoutRef insert(VertexBufferLayout layout) {
        if (const auto existing = layouts_.find(layout); existing != layouts_.end()) {
            return VertexBufferLayoutRef{*existing};
        }
        auto value               = std::make_shared<const VertexBufferLayout>(std::move(layout));
        const auto [inserted, _] = layouts_.insert(std::move(value));
        return VertexBufferLayoutRef{*inserted};
    }

   private:
    struct StructuralHash {
        using is_transparent = void;

        static std::size_t hash(const VertexBufferLayout& value) noexcept {
            std::size_t result = std::hash<RawVertexBufferLayout>{}(value.layout());
            for (const auto id : value.attribute_ids()) {
                result ^= std::hash<VertexAttributeId>{}(id) + 0x9e3779b9u + (result << 6u) + (result >> 2u);
            }
            return result;
        }

        std::size_t operator()(const VertexBufferLayout& value) const noexcept { return hash(value); }
        std::size_t operator()(const std::shared_ptr<const VertexBufferLayout>& value) const noexcept {
            return hash(*value);
        }
    };

    struct StructuralEqual {
        using is_transparent = void;

        static const VertexBufferLayout& unwrap(const VertexBufferLayout& value) noexcept { return value; }
        static const VertexBufferLayout& unwrap(const std::shared_ptr<const VertexBufferLayout>& value) noexcept {
            return *value;
        }

        template <typename Lhs, typename Rhs>
        bool operator()(const Lhs& lhs, const Rhs& rhs) const noexcept {
            return unwrap(lhs) == unwrap(rhs);
        }
    };

    std::unordered_set<std::shared_ptr<const VertexBufferLayout>, StructuralHash, StructuralEqual> layouts_;
};

}  // namespace epix::render
