#pragma once

#ifndef EPIX_CXX_MODULE
#include <slang.h>

#include <epix/common.hpp>

#include <algorithm>
#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#endif

namespace epix::shader {

EPIX_EXPORT inline constexpr std::size_t k_unbounded_count = SLANG_UNBOUNDED_SIZE;

EPIX_EXPORT using TypeKind    = slang::TypeReflection::Kind;
EPIX_EXPORT using ScalarType  = slang::TypeReflection::ScalarType;
EPIX_EXPORT using BindingType = slang::BindingType;

/** @brief Byte size of one element of `scalar` on the host/target uniform ABI (`0` for `None`/`Void`). */
EPIX_EXPORT [[nodiscard]] constexpr std::size_t scalar_byte_size(ScalarType scalar) noexcept {
    switch (scalar) {
        case ScalarType::Int8:
        case ScalarType::UInt8:
        case ScalarType::FloatE4M3:
        case ScalarType::FloatE5M2:
            return 1;
        case ScalarType::Int16:
        case ScalarType::UInt16:
        case ScalarType::Float16:
        case ScalarType::BFloat16:
            return 2;
        case ScalarType::Bool:
        case ScalarType::Int32:
        case ScalarType::UInt32:
        case ScalarType::Float32:
            return 4;
        case ScalarType::Int64:
        case ScalarType::UInt64:
        case ScalarType::Float64:
            return 8;
        case ScalarType::IntPtr:
        case ScalarType::UIntPtr:
            return sizeof(std::uintptr_t);
        case ScalarType::None:
        case ScalarType::Void:
        default:
            return 0;
    }
}

/** @brief Matrix storage layout backed directly by Slang's matrix layout mode. */
EPIX_EXPORT enum class MatrixLayout : SlangMatrixLayoutModeIntegral {
    Unknown     = SLANG_MATRIX_LAYOUT_MODE_UNKNOWN,
    RowMajor    = SLANG_MATRIX_LAYOUT_ROW_MAJOR,
    ColumnMajor = SLANG_MATRIX_LAYOUT_COLUMN_MAJOR,
};

/** @brief Shader resource access qualifier backed directly by Slang's resource access enum. */
EPIX_EXPORT enum class ResourceAccess : SlangResourceAccessIntegral {
    None          = SLANG_RESOURCE_ACCESS_NONE,
    Read          = SLANG_RESOURCE_ACCESS_READ,
    ReadWrite     = SLANG_RESOURCE_ACCESS_READ_WRITE,
    RasterOrdered = SLANG_RESOURCE_ACCESS_RASTER_ORDERED,
    Append        = SLANG_RESOURCE_ACCESS_APPEND,
    Consume       = SLANG_RESOURCE_ACCESS_CONSUME,
    Write         = SLANG_RESOURCE_ACCESS_WRITE,
    Feedback      = SLANG_RESOURCE_ACCESS_FEEDBACK,
    Unknown       = SLANG_RESOURCE_ACCESS_UNKNOWN,
};

/** @brief Shader execution stage backed directly by Slang's `SlangStage`. */
EPIX_EXPORT enum class ShaderStage : SlangStageIntegral {
    None          = SLANG_STAGE_NONE,
    Vertex        = SLANG_STAGE_VERTEX,
    Hull          = SLANG_STAGE_HULL,
    Domain        = SLANG_STAGE_DOMAIN,
    Geometry      = SLANG_STAGE_GEOMETRY,
    Fragment      = SLANG_STAGE_FRAGMENT,
    Compute       = SLANG_STAGE_COMPUTE,
    RayGeneration = SLANG_STAGE_RAY_GENERATION,
    Intersection  = SLANG_STAGE_INTERSECTION,
    AnyHit        = SLANG_STAGE_ANY_HIT,
    ClosestHit    = SLANG_STAGE_CLOSEST_HIT,
    Miss          = SLANG_STAGE_MISS,
    Callable      = SLANG_STAGE_CALLABLE,
    Mesh          = SLANG_STAGE_MESH,
    Amplification = SLANG_STAGE_AMPLIFICATION,
    Dispatch      = SLANG_STAGE_DISPATCH,
};

/** @brief Storage image format backed directly by `SlangImageFormat`. */
EPIX_EXPORT enum class ImageFormat : SlangImageFormatIntegral {
    Unknown      = SLANG_IMAGE_FORMAT_unknown,
    Rgba32f      = SLANG_IMAGE_FORMAT_rgba32f,
    Rgba16f      = SLANG_IMAGE_FORMAT_rgba16f,
    Rg32f        = SLANG_IMAGE_FORMAT_rg32f,
    Rg16f        = SLANG_IMAGE_FORMAT_rg16f,
    R11fG11fB10f = SLANG_IMAGE_FORMAT_r11f_g11f_b10f,
    R32f         = SLANG_IMAGE_FORMAT_r32f,
    R16f         = SLANG_IMAGE_FORMAT_r16f,
    Rgba16       = SLANG_IMAGE_FORMAT_rgba16,
    Rgb10A2      = SLANG_IMAGE_FORMAT_rgb10_a2,
    Rgba8        = SLANG_IMAGE_FORMAT_rgba8,
    Rg16         = SLANG_IMAGE_FORMAT_rg16,
    Rg8          = SLANG_IMAGE_FORMAT_rg8,
    R16          = SLANG_IMAGE_FORMAT_r16,
    R8           = SLANG_IMAGE_FORMAT_r8,
    Rgba16Snorm  = SLANG_IMAGE_FORMAT_rgba16_snorm,
    Rgba8Snorm   = SLANG_IMAGE_FORMAT_rgba8_snorm,
    Rg16Snorm    = SLANG_IMAGE_FORMAT_rg16_snorm,
    Rg8Snorm     = SLANG_IMAGE_FORMAT_rg8_snorm,
    R16Snorm     = SLANG_IMAGE_FORMAT_r16_snorm,
    R8Snorm      = SLANG_IMAGE_FORMAT_r8_snorm,
    Rgba32i      = SLANG_IMAGE_FORMAT_rgba32i,
    Rgba16i      = SLANG_IMAGE_FORMAT_rgba16i,
    Rgba8i       = SLANG_IMAGE_FORMAT_rgba8i,
    Rg32i        = SLANG_IMAGE_FORMAT_rg32i,
    Rg16i        = SLANG_IMAGE_FORMAT_rg16i,
    Rg8i         = SLANG_IMAGE_FORMAT_rg8i,
    R32i         = SLANG_IMAGE_FORMAT_r32i,
    R16i         = SLANG_IMAGE_FORMAT_r16i,
    R8i          = SLANG_IMAGE_FORMAT_r8i,
    Rgba32ui     = SLANG_IMAGE_FORMAT_rgba32ui,
    Rgba16ui     = SLANG_IMAGE_FORMAT_rgba16ui,
    Rgb10A2ui    = SLANG_IMAGE_FORMAT_rgb10_a2ui,
    Rgba8ui      = SLANG_IMAGE_FORMAT_rgba8ui,
    Rg32ui       = SLANG_IMAGE_FORMAT_rg32ui,
    Rg16ui       = SLANG_IMAGE_FORMAT_rg16ui,
    Rg8ui        = SLANG_IMAGE_FORMAT_rg8ui,
    R32ui        = SLANG_IMAGE_FORMAT_r32ui,
    R16ui        = SLANG_IMAGE_FORMAT_r16ui,
    R8ui         = SLANG_IMAGE_FORMAT_r8ui,
    R64ui        = SLANG_IMAGE_FORMAT_r64ui,
    R64i         = SLANG_IMAGE_FORMAT_r64i,
    Bgra8        = SLANG_IMAGE_FORMAT_bgra8,
};

/** @brief Bitmask set of `ShaderStage` flags active on a reflected binding. */
EPIX_EXPORT struct ShaderStageSet {
    std::uint32_t bits = 0;

    [[nodiscard]] static constexpr ShaderStageSet from_stage(ShaderStage stage) noexcept {
        const auto value = static_cast<std::uint32_t>(stage);
        if (stage == ShaderStage::None || value >= 32u) return {};
        return {std::uint32_t{1} << value};
    }

    [[nodiscard]] constexpr bool empty() const noexcept { return bits == 0; }
    [[nodiscard]] constexpr bool contains(ShaderStage stage) const noexcept {
        const auto mask = from_stage(stage).bits;
        return mask != 0 && (bits & mask) == mask;
    }

    [[nodiscard]] constexpr ShaderStageSet operator|(ShaderStageSet rhs) const noexcept { return {bits | rhs.bits}; }
    constexpr ShaderStageSet& operator|=(ShaderStageSet rhs) noexcept {
        bits |= rhs.bits;
        return *this;
    }
    [[nodiscard]] constexpr ShaderStageSet operator&(ShaderStageSet rhs) const noexcept { return {bits & rhs.bits}; }
    [[nodiscard]] friend constexpr bool operator==(ShaderStageSet, ShaderStageSet) noexcept = default;
};

/** @brief Value wrapper around `SlangResourceShape` exposing base shapes and texture flags. */
EPIX_EXPORT struct ResourceShape {
    SlangResourceShape raw = SLANG_RESOURCE_NONE;

    [[nodiscard]] constexpr SlangResourceShape base() const noexcept {
        return static_cast<SlangResourceShape>(raw & SLANG_RESOURCE_BASE_SHAPE_MASK);
    }
    [[nodiscard]] constexpr bool is_texture_1d() const noexcept { return base() == SLANG_TEXTURE_1D; }
    [[nodiscard]] constexpr bool is_texture_2d() const noexcept { return base() == SLANG_TEXTURE_2D; }
    [[nodiscard]] constexpr bool is_texture_3d() const noexcept { return base() == SLANG_TEXTURE_3D; }
    [[nodiscard]] constexpr bool is_texture_cube() const noexcept { return base() == SLANG_TEXTURE_CUBE; }
    [[nodiscard]] constexpr bool is_buffer_texel() const noexcept { return base() == SLANG_TEXTURE_BUFFER; }
    [[nodiscard]] constexpr bool is_buffer_structured() const noexcept { return base() == SLANG_STRUCTURED_BUFFER; }
    [[nodiscard]] constexpr bool is_buffer_byte_address() const noexcept {
        return base() == SLANG_BYTE_ADDRESS_BUFFER;
    }
    [[nodiscard]] constexpr bool is_buffer() const noexcept {
        return is_buffer_structured() || is_buffer_byte_address() || is_buffer_texel();
    }
    [[nodiscard]] constexpr bool is_texture() const noexcept {
        return is_texture_1d() || is_texture_2d() || is_texture_3d() || is_texture_cube();
    }
    [[nodiscard]] constexpr bool is_texture_array() const noexcept { return (raw & SLANG_TEXTURE_ARRAY_FLAG) != 0; }
    [[nodiscard]] constexpr bool is_texture_multisample() const noexcept {
        return (raw & SLANG_TEXTURE_MULTISAMPLE_FLAG) != 0;
    }
    [[nodiscard]] constexpr bool is_texture_shadow() const noexcept { return (raw & SLANG_TEXTURE_SHADOW_FLAG) != 0; }
    [[nodiscard]] constexpr bool is_texture_combined() const noexcept {
        return (raw & SLANG_TEXTURE_COMBINED_FLAG) != 0;
    }
    [[nodiscard]] constexpr std::uint32_t texture_dimensions() const noexcept {
        switch (base()) {
            case SLANG_TEXTURE_1D:
                return 1;
            case SLANG_TEXTURE_2D:
            case SLANG_TEXTURE_CUBE:
                return 2;
            case SLANG_TEXTURE_3D:
                return 3;
            default:
                return 0;
        }
    }
    [[nodiscard]] friend constexpr bool operator==(ResourceShape, ResourceShape) noexcept = default;
};

/** @brief Vulkan-aligned descriptor binding coordinate (`set`, `index`). */
EPIX_EXPORT struct BindingId {
    std::uint32_t set   = 0;
    std::uint32_t index = 0;

    [[nodiscard]] friend constexpr bool operator==(BindingId, BindingId) noexcept  = default;
    [[nodiscard]] friend constexpr auto operator<=>(BindingId, BindingId) noexcept = default;
};

/** @brief Strongly-typed 32-bit index identifying a reflected struct layout inside `ShaderInterface`. */
EPIX_EXPORT struct StructId {
    std::uint32_t index = 0;

    [[nodiscard]] friend constexpr bool operator==(StructId, StructId) noexcept = default;
};

/** @brief Strongly-typed 32-bit index identifying a reflected entry point inside `ShaderInterface`. */
EPIX_EXPORT struct EntryPointId {
    std::uint32_t index = 0;

    [[nodiscard]] friend constexpr bool operator==(EntryPointId, EntryPointId) noexcept = default;
};

/** @brief Layout metrics for scalar, vector, and matrix types (or array elements). */
EPIX_EXPORT struct NumericLayout {
    ScalarType scalar           = ScalarType::None;
    MatrixLayout matrix_layout  = MatrixLayout::Unknown;
    std::uint8_t rows           = 0;
    std::uint8_t columns        = 0;
    std::uint16_t matrix_stride = 0;

    [[nodiscard]] constexpr bool is_scalar() const noexcept {
        return matrix_layout == MatrixLayout::Unknown && rows == 1 && columns == 1;
    }
    [[nodiscard]] constexpr bool is_vector() const noexcept {
        return matrix_layout == MatrixLayout::Unknown && rows == 1 && columns > 1;
    }
    [[nodiscard]] constexpr bool is_matrix() const noexcept {
        return matrix_layout != MatrixLayout::Unknown && rows >= 1 && columns >= 1;
    }
    [[nodiscard]] friend constexpr bool operator==(NumericLayout, NumericLayout) noexcept = default;
};

}  // namespace epix::shader

template <>
struct std::hash<epix::shader::BindingId> {
    std::size_t operator()(const epix::shader::BindingId& id) const noexcept {
        const auto h1 = std::hash<std::uint32_t>{}(id.set);
        const auto h2 = std::hash<std::uint32_t>{}(id.index);
        return h1 ^ (h2 + 0x9e3779b9u + (h1 << 6) + (h1 >> 2));
    }
};

namespace epix::shader {

class FieldView;
class StructView;
class BindingView;
class EntryPointView;
class ShaderInterface;

namespace detail {

struct ReflectBuilder;

class InterfaceData {
   public:
    friend bool operator==(const InterfaceData&, const InterfaceData&) = default;

   private:
    struct NameRange {
        std::uint32_t offset = 0;
        std::uint32_t length = 0;

        friend constexpr bool operator==(NameRange, NameRange) noexcept = default;
    };

    struct FieldRecord {
        NameRange name{};
        std::size_t offset      = 0;
        std::size_t size        = 0;
        std::size_t stride      = 0;
        std::uint32_t alignment = 0;
        TypeKind kind           = TypeKind::None;
        NumericLayout numeric{};
        std::optional<StructId> struct_id{};
        std::size_t array_count  = 0;
        std::size_t array_stride = 0;
        TypeKind element_kind    = TypeKind::None;
        std::size_t element_size = 0;

        friend constexpr bool operator==(const FieldRecord&, const FieldRecord&) noexcept = default;
    };

    struct StructRecord {
        NameRange name{};
        std::size_t size          = 0;
        std::size_t stride        = 0;
        std::uint32_t alignment   = 0;
        std::uint32_t first_field = 0;
        std::uint32_t field_count = 0;
        bool has_unbounded_array  = false;

        friend constexpr bool operator==(const StructRecord&, const StructRecord&) noexcept = default;
    };

    struct BindingRecord {
        enum class Category : std::uint8_t {
            Uniform,
            Buffer,
            Texture,
            Sampler,
            Unsupported,
        };

        NameRange name{};
        BindingId id{};
        BindingType binding_type = BindingType::Unknown;
        TypeKind type_kind       = TypeKind::None;
        ShaderStageSet stages{};
        std::size_t descriptor_count = 1;
        Category category            = Category::Unsupported;

        ResourceShape shape{};
        ResourceAccess access    = ResourceAccess::None;
        ImageFormat format       = ImageFormat::Unknown;
        ScalarType sample_scalar = ScalarType::None;
        std::optional<StructId> struct_id{};
        std::size_t size           = 0;
        std::uint32_t alignment    = 0;
        std::size_t element_stride = 0;
        TypeKind element_kind      = TypeKind::None;
        NumericLayout element_numeric{};
        bool comparison_sampler = false;
        bool raw_byte_address   = false;
        bool storage_block      = false;

        friend constexpr bool operator==(const BindingRecord&, const BindingRecord&) noexcept = default;
    };

    struct EntryRecord {
        NameRange name{};
        ShaderStage stage = ShaderStage::None;
        std::array<std::uint32_t, 3> workgroup_size{};
        std::uint32_t first_slot = 0;
        std::uint32_t slot_count = 0;

        friend constexpr bool operator==(const EntryRecord&, const EntryRecord&) noexcept = default;
    };

    [[nodiscard]] std::string_view name_view(NameRange range) const noexcept {
        return std::string_view(names_).substr(range.offset, range.length);
    }

    std::string names_;
    std::vector<FieldRecord> fields_;
    std::vector<StructRecord> structs_;
    std::vector<BindingRecord> bindings_;
    std::vector<std::uint32_t> entry_binding_slots_;
    std::vector<EntryRecord> entries_;

    friend struct ReflectBuilder;
    friend class epix::shader::FieldView;
    friend class epix::shader::StructView;
    friend class epix::shader::BindingView;
    friend class epix::shader::EntryPointView;
    friend class epix::shader::ShaderInterface;
};

}  // namespace detail

/** @brief 16-byte read-only view of one field inside a reflected struct (carrying accumulated `base_offset_`). */
EPIX_EXPORT class FieldView {
   public:
    [[nodiscard]] std::string_view name() const noexcept { return data_->name_view(data_->fields_[slot_].name); }
    [[nodiscard]] std::size_t offset() const noexcept {
        return static_cast<std::size_t>(base_offset_) + data_->fields_[slot_].offset;
    }
    [[nodiscard]] std::size_t local_offset() const noexcept { return data_->fields_[slot_].offset; }
    [[nodiscard]] std::size_t size() const noexcept { return data_->fields_[slot_].size; }
    [[nodiscard]] std::size_t stride() const noexcept { return data_->fields_[slot_].stride; }
    [[nodiscard]] std::uint32_t alignment() const noexcept { return data_->fields_[slot_].alignment; }
    [[nodiscard]] TypeKind kind() const noexcept { return data_->fields_[slot_].kind; }
    [[nodiscard]] bool is_scalar() const noexcept { return data_->fields_[slot_].kind == TypeKind::Scalar; }
    [[nodiscard]] bool is_vector() const noexcept { return data_->fields_[slot_].kind == TypeKind::Vector; }
    [[nodiscard]] bool is_matrix() const noexcept { return data_->fields_[slot_].kind == TypeKind::Matrix; }
    [[nodiscard]] bool is_struct() const noexcept { return data_->fields_[slot_].kind == TypeKind::Struct; }
    [[nodiscard]] bool is_array() const noexcept { return data_->fields_[slot_].kind == TypeKind::Array; }
    [[nodiscard]] bool is_unbounded_array() const noexcept {
        const auto& r = data_->fields_[slot_];
        return r.kind == TypeKind::Array && r.array_count == k_unbounded_count;
    }
    [[nodiscard]] NumericLayout numeric() const noexcept { return data_->fields_[slot_].numeric; }
    [[nodiscard]] std::optional<StructView> as_struct() const noexcept;
    [[nodiscard]] std::optional<StructView> struct_element(std::size_t index) const noexcept;
    [[nodiscard]] std::size_t array_count() const noexcept { return data_->fields_[slot_].array_count; }
    [[nodiscard]] std::size_t array_stride() const noexcept { return data_->fields_[slot_].array_stride; }
    [[nodiscard]] TypeKind element_kind() const noexcept { return data_->fields_[slot_].element_kind; }
    [[nodiscard]] std::size_t element_size() const noexcept { return data_->fields_[slot_].element_size; }

    [[nodiscard]] friend constexpr bool operator==(FieldView, FieldView) noexcept = default;

   private:
    constexpr FieldView(const detail::InterfaceData* data, std::uint32_t slot, std::uint32_t base_offset = 0) noexcept
        : data_(data), slot_(slot), base_offset_(base_offset) {}

    const detail::InterfaceData* data_ = nullptr;
    std::uint32_t slot_                = 0;
    std::uint32_t base_offset_         = 0;

    friend class ShaderInterface;
    friend class StructView;
};

/** @brief 16-byte read-only view of a reflected struct layout inside `ShaderInterface`. */
EPIX_EXPORT class StructView {
   public:
    [[nodiscard]] constexpr StructId id() const noexcept { return {slot_}; }
    [[nodiscard]] constexpr std::size_t base_offset() const noexcept { return base_offset_; }
    [[nodiscard]] std::string_view name() const noexcept { return data_->name_view(data_->structs_[slot_].name); }
    [[nodiscard]] std::size_t size() const noexcept { return data_->structs_[slot_].size; }
    [[nodiscard]] std::size_t stride() const noexcept { return data_->structs_[slot_].stride; }
    [[nodiscard]] std::uint32_t alignment() const noexcept { return data_->structs_[slot_].alignment; }
    [[nodiscard]] bool has_unbounded_array() const noexcept { return data_->structs_[slot_].has_unbounded_array; }
    [[nodiscard]] std::size_t field_count() const noexcept { return data_->structs_[slot_].field_count; }
    [[nodiscard]] auto fields() const noexcept {
        const auto& r = data_->structs_[slot_];
        return std::views::iota(r.first_field, r.first_field + r.field_count) |
               std::views::transform([data = data_, base = base_offset_](std::uint32_t slot) noexcept {
                   return FieldView{data, slot, base};
               });
    }
    [[nodiscard]] std::optional<FieldView> field(std::string_view name) const noexcept {
        for (auto f : fields()) {
            if (f.name() == name) return f;
        }
        return std::nullopt;
    }
    [[nodiscard]] EPIX_API std::optional<FieldView> resolve_field(std::string_view path) const noexcept;

    [[nodiscard]] friend constexpr bool operator==(StructView, StructView) noexcept = default;

   private:
    constexpr StructView(const detail::InterfaceData* data, std::uint32_t slot, std::uint32_t base_offset = 0) noexcept
        : data_(data), slot_(slot), base_offset_(base_offset) {}

    const detail::InterfaceData* data_ = nullptr;
    std::uint32_t slot_                = 0;
    std::uint32_t base_offset_         = 0;

    friend class ShaderInterface;
    friend class FieldView;
    friend class BindingView;
    friend struct detail::ReflectBuilder;
};

// Required after StructView becomes complete because FieldView and StructView reference each other.
inline std::optional<StructView> FieldView::as_struct() const noexcept {
    const auto& r = data_->fields_[slot_];
    if (r.kind != TypeKind::Struct || !r.struct_id) return std::nullopt;
    return StructView{data_, r.struct_id->index, static_cast<std::uint32_t>(offset())};
}

inline std::optional<StructView> FieldView::struct_element(std::size_t index) const noexcept {
    const auto& r = data_->fields_[slot_];
    if (r.kind != TypeKind::Array || r.element_kind != TypeKind::Struct || !r.struct_id) return std::nullopt;
    if (r.array_count != k_unbounded_count && index >= r.array_count) return std::nullopt;
    return StructView{data_, r.struct_id->index, static_cast<std::uint32_t>(offset() + index * r.array_stride)};
}

/** @brief 16-byte read-only view of one reflected descriptor binding inside `ShaderInterface`. */
EPIX_EXPORT class BindingView {
   public:
    [[nodiscard]] BindingId id() const noexcept { return data_->bindings_[slot_].id; }
    [[nodiscard]] std::uint32_t set() const noexcept { return data_->bindings_[slot_].id.set; }
    [[nodiscard]] std::uint32_t index() const noexcept { return data_->bindings_[slot_].id.index; }
    [[nodiscard]] std::string_view name() const noexcept { return data_->name_view(data_->bindings_[slot_].name); }
    [[nodiscard]] BindingType binding_type() const noexcept { return data_->bindings_[slot_].binding_type; }
    [[nodiscard]] TypeKind type_kind() const noexcept { return data_->bindings_[slot_].type_kind; }
    [[nodiscard]] ShaderStageSet stages() const noexcept { return data_->bindings_[slot_].stages; }
    [[nodiscard]] std::size_t descriptor_count() const noexcept { return data_->bindings_[slot_].descriptor_count; }
    [[nodiscard]] bool is_unbounded_array() const noexcept {
        return data_->bindings_[slot_].descriptor_count == k_unbounded_count;
    }
    [[nodiscard]] bool is_supported() const noexcept {
        return data_->bindings_[slot_].category != detail::InterfaceData::BindingRecord::Category::Unsupported;
    }
    [[nodiscard]] bool is_uniform() const noexcept {
        return data_->bindings_[slot_].category == detail::InterfaceData::BindingRecord::Category::Uniform;
    }
    [[nodiscard]] bool is_buffer() const noexcept {
        return data_->bindings_[slot_].category == detail::InterfaceData::BindingRecord::Category::Buffer;
    }
    [[nodiscard]] bool is_texture() const noexcept {
        return data_->bindings_[slot_].category == detail::InterfaceData::BindingRecord::Category::Texture;
    }
    [[nodiscard]] bool is_sampler() const noexcept {
        return data_->bindings_[slot_].category == detail::InterfaceData::BindingRecord::Category::Sampler;
    }

    [[nodiscard]] std::size_t size() const noexcept { return data_->bindings_[slot_].size; }
    [[nodiscard]] std::uint32_t alignment() const noexcept { return data_->bindings_[slot_].alignment; }
    [[nodiscard]] std::optional<StructView> as_struct() const noexcept {
        const auto& r = data_->bindings_[slot_];
        if (!r.struct_id) return std::nullopt;
        return StructView{data_, r.struct_id->index};
    }
    [[nodiscard]] std::optional<FieldView> field(std::string_view path) const noexcept {
        const auto& r = data_->bindings_[slot_];
        if (r.category != detail::InterfaceData::BindingRecord::Category::Uniform || !r.struct_id) return std::nullopt;
        return StructView{data_, r.struct_id->index}.resolve_field(path);
    }

    [[nodiscard]] ResourceShape shape() const noexcept { return data_->bindings_[slot_].shape; }
    [[nodiscard]] ResourceAccess access() const noexcept { return data_->bindings_[slot_].access; }
    [[nodiscard]] bool is_buffer_read_only() const noexcept {
        const auto& r = data_->bindings_[slot_];
        return r.category == detail::InterfaceData::BindingRecord::Category::Buffer && r.access == ResourceAccess::Read;
    }
    [[nodiscard]] bool is_buffer_read_write() const noexcept {
        const auto& r = data_->bindings_[slot_];
        return r.category == detail::InterfaceData::BindingRecord::Category::Buffer && r.access != ResourceAccess::Read;
    }
    [[nodiscard]] bool is_buffer_byte_address() const noexcept { return data_->bindings_[slot_].raw_byte_address; }
    [[nodiscard]] bool is_buffer_storage_block() const noexcept { return data_->bindings_[slot_].storage_block; }
    [[nodiscard]] std::size_t element_stride() const noexcept { return data_->bindings_[slot_].element_stride; }
    [[nodiscard]] TypeKind element_kind() const noexcept { return data_->bindings_[slot_].element_kind; }
    [[nodiscard]] std::optional<NumericLayout> element_numeric() const noexcept {
        const auto& r = data_->bindings_[slot_];
        if (r.element_numeric.scalar == ScalarType::None) return std::nullopt;
        return r.element_numeric;
    }

    [[nodiscard]] bool is_texture_sampled() const noexcept {
        const auto& r = data_->bindings_[slot_];
        return r.category == detail::InterfaceData::BindingRecord::Category::Texture &&
               r.binding_type != BindingType::MutableTexture && r.access == ResourceAccess::Read;
    }
    [[nodiscard]] bool is_texture_storage() const noexcept {
        const auto& r = data_->bindings_[slot_];
        return r.category == detail::InterfaceData::BindingRecord::Category::Texture && !is_texture_sampled();
    }
    [[nodiscard]] ImageFormat format() const noexcept { return data_->bindings_[slot_].format; }
    [[nodiscard]] ScalarType sample_scalar() const noexcept { return data_->bindings_[slot_].sample_scalar; }
    [[nodiscard]] std::uint32_t texture_dimensions() const noexcept {
        return data_->bindings_[slot_].shape.texture_dimensions();
    }
    [[nodiscard]] bool is_texture_array() const noexcept { return data_->bindings_[slot_].shape.is_texture_array(); }
    [[nodiscard]] bool is_texture_multisample() const noexcept {
        return data_->bindings_[slot_].shape.is_texture_multisample();
    }
    [[nodiscard]] bool is_texture_shadow() const noexcept {
        return data_->bindings_[slot_].shape.is_texture_shadow();
    }

    [[nodiscard]] bool is_sampler_comparison() const noexcept {
        const auto& r = data_->bindings_[slot_];
        return r.category == detail::InterfaceData::BindingRecord::Category::Sampler && r.comparison_sampler;
    }
    [[nodiscard]] bool is_sampler_filtering() const noexcept {
        const auto& r = data_->bindings_[slot_];
        return r.category == detail::InterfaceData::BindingRecord::Category::Sampler && !r.comparison_sampler;
    }

    [[nodiscard]] friend constexpr bool operator==(BindingView, BindingView) noexcept = default;

   private:
    constexpr BindingView(const detail::InterfaceData* data, std::uint32_t slot) noexcept : data_(data), slot_(slot) {}

    const detail::InterfaceData* data_ = nullptr;
    std::uint32_t slot_                = 0;

    friend class ShaderInterface;
    friend class EntryPointView;
};

/** @brief 16-byte read-only view of one reflected entry point and its active bindings. */
EPIX_EXPORT class EntryPointView {
   public:
    [[nodiscard]] constexpr EntryPointId id() const noexcept { return {slot_}; }
    [[nodiscard]] std::string_view name() const noexcept { return data_->name_view(data_->entries_[slot_].name); }
    [[nodiscard]] ShaderStage stage() const noexcept { return data_->entries_[slot_].stage; }
    [[nodiscard]] std::array<std::uint32_t, 3> workgroup_size() const noexcept {
        return data_->entries_[slot_].workgroup_size;
    }
    [[nodiscard]] auto active_bindings() const noexcept {
        return active_binding_slots() |
               std::views::transform([data = data_](std::uint32_t slot) noexcept { return BindingView{data, slot}; });
    }
    [[nodiscard]] std::optional<BindingView> binding(std::string_view name) const noexcept {
        for (const auto s : active_binding_slots()) {
            if (data_->name_view(data_->bindings_[s].name) == name) return BindingView{data_, s};
        }
        return std::nullopt;
    }
    [[nodiscard]] std::optional<BindingView> binding(BindingId id) const noexcept {
        for (const auto s : active_binding_slots()) {
            if (data_->bindings_[s].id == id) return BindingView{data_, s};
        }
        return std::nullopt;
    }
    [[nodiscard]] std::optional<BindingView> binding(std::uint32_t set, std::uint32_t index) const noexcept {
        return binding(BindingId{set, index});
    }
    [[nodiscard]] bool uses(BindingId id) const noexcept { return binding(id).has_value(); }

    [[nodiscard]] friend constexpr bool operator==(EntryPointView, EntryPointView) noexcept = default;

   private:
    constexpr EntryPointView(const detail::InterfaceData* data, std::uint32_t slot) noexcept
        : data_(data), slot_(slot) {}
    [[nodiscard]] std::span<const std::uint32_t> active_binding_slots() const noexcept {
        const auto& r = data_->entries_[slot_];
        return std::span<const std::uint32_t>(data_->entry_binding_slots_.data() + r.first_slot, r.slot_count);
    }

    const detail::InterfaceData* data_ = nullptr;
    std::uint32_t slot_                = 0;

    friend class ShaderInterface;
};

/** @brief Owned, flat-arena reflection of a compiled/linked Slang shader interface. */
EPIX_EXPORT class ShaderInterface {
   public:
    ShaderInterface() = default;

    /** @brief Reflect the target layout and per-entry active usage of a linked Slang component. */
    [[nodiscard]] EPIX_API static std::optional<ShaderInterface> reflect(slang::IComponentType& linked);

    /** @brief Merge two disjoint entry points from possibly separate interfaces into one shared interface. */
    [[nodiscard]] EPIX_API static std::optional<ShaderInterface> merge_disjoint(const ShaderInterface& first,
                                                                                std::string_view first_entry,
                                                                                const ShaderInterface& second,
                                                                                std::string_view second_entry);

    [[nodiscard]] std::size_t binding_count() const noexcept { return data_.bindings_.size(); }
    [[nodiscard]] std::size_t struct_count() const noexcept { return data_.structs_.size(); }
    [[nodiscard]] std::size_t entry_count() const noexcept { return data_.entries_.size(); }

    [[nodiscard]] auto bindings() const noexcept {
        return std::views::iota(std::uint32_t{0}, static_cast<std::uint32_t>(data_.bindings_.size())) |
               std::views::transform([this](std::uint32_t slot) noexcept { return BindingView{&data_, slot}; });
    }
    [[nodiscard]] auto structs() const noexcept {
        return std::views::iota(std::uint32_t{0}, static_cast<std::uint32_t>(data_.structs_.size())) |
               std::views::transform([this](std::uint32_t slot) noexcept { return StructView{&data_, slot}; });
    }
    [[nodiscard]] auto entries() const noexcept {
        return std::views::iota(std::uint32_t{0}, static_cast<std::uint32_t>(data_.entries_.size())) |
               std::views::transform([this](std::uint32_t slot) noexcept { return EntryPointView{&data_, slot}; });
    }

    [[nodiscard]] std::optional<BindingView> binding(std::string_view name) const noexcept {
        for (std::uint32_t i = 0; i < data_.bindings_.size(); ++i) {
            if (data_.name_view(data_.bindings_[i].name) == name) return BindingView{&data_, i};
        }
        return std::nullopt;
    }
    [[nodiscard]] std::optional<BindingView> binding(BindingId id) const noexcept {
        const auto it = std::lower_bound(
            data_.bindings_.begin(), data_.bindings_.end(), id,
            [](const detail::InterfaceData::BindingRecord& lhs, BindingId key) noexcept { return lhs.id < key; });
        if (it != data_.bindings_.end() && it->id == id) {
            return BindingView{&data_, static_cast<std::uint32_t>(it - data_.bindings_.begin())};
        }
        return std::nullopt;
    }
    [[nodiscard]] std::optional<BindingView> binding(std::uint32_t set, std::uint32_t index) const noexcept {
        return binding(BindingId{set, index});
    }
    [[nodiscard]] StructView operator[](StructId id) const noexcept { return StructView{&data_, id.index}; }
    [[nodiscard]] EntryPointView operator[](EntryPointId id) const noexcept { return EntryPointView{&data_, id.index}; }
    [[nodiscard]] std::optional<EntryPointView> entry(std::string_view name) const noexcept {
        for (std::uint32_t i = 0; i < data_.entries_.size(); ++i) {
            if (data_.name_view(data_.entries_[i].name) == name) return EntryPointView{&data_, i};
        }
        return std::nullopt;
    }

    friend bool operator==(const ShaderInterface&, const ShaderInterface&) = default;

   private:
    detail::InterfaceData data_;

    friend struct detail::ReflectBuilder;
};

}  // namespace epix::shader
