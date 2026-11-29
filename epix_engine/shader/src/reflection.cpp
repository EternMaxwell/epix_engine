#include <epix/shader/reflection.hpp>

#include <slang-com-ptr.h>

#include <algorithm>
#include <charconv>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace epix::shader {
namespace {

[[nodiscard]] std::string_view safe_cstr(const char* text) noexcept { return text ? std::string_view(text) : std::string_view{}; }

struct ParsedSegment {
    std::string_view field_name;
    std::optional<std::size_t> index;
};

[[nodiscard]] std::optional<ParsedSegment> parse_path_segment(std::string_view segment) noexcept {
    if (segment.empty()) return std::nullopt;
    const auto open = segment.find('[');
    if (open == std::string_view::npos) {
        if (segment.find(']') != std::string_view::npos) return std::nullopt;
        return ParsedSegment{segment, std::nullopt};
    }
    if (open == 0 || segment.back() != ']') return std::nullopt;
    const auto field_name = segment.substr(0, open);
    const auto index_str  = segment.substr(open + 1, segment.size() - open - 2);
    if (index_str.empty()) return std::nullopt;
    std::size_t idx = 0;
    const auto [ptr, ec] = std::from_chars(index_str.data(), index_str.data() + index_str.size(), idx);
    if (ec != std::errc{} || ptr != index_str.data() + index_str.size()) return std::nullopt;
    return ParsedSegment{field_name, idx};
}

}  // namespace

std::optional<FieldView> StructView::resolve_field(std::string_view path) const noexcept {
    if (slot_ >= data_->structs_.size() || path.empty()) return std::nullopt;
    StructView current = *this;
    std::size_t pos    = 0;

    while (true) {
        const auto dot     = path.find('.', pos);
        const bool last    = dot == std::string_view::npos;
        const auto raw_seg = last ? path.substr(pos) : path.substr(pos, dot - pos);
        const auto parsed  = parse_path_segment(raw_seg);
        if (!parsed) return std::nullopt;

        const auto fv = current.field(parsed->field_name);
        if (!fv) return std::nullopt;

        if (parsed->index.has_value()) {
            if (last) return std::nullopt;
            const auto elem = fv->struct_element(*parsed->index);
            if (!elem) return std::nullopt;
            current = *elem;
        } else {
            if (last) return fv;
            const auto sub = fv->as_struct();
            if (!sub) return std::nullopt;
            current = *sub;
        }
        pos = dot + 1;
    }
}

namespace {

std::uint32_t safe_u32(std::size_t val) noexcept {
    return val >= SLANG_UNKNOWN_SIZE ? 0u : static_cast<std::uint32_t>(val);
}

std::size_t safe_size(std::size_t val) noexcept { return val >= SLANG_UNKNOWN_SIZE ? 0u : val; }

[[nodiscard]] wgpu::ShaderStage slang_stage_to_wgpu(SlangStage stage) noexcept {
    switch (stage) {
        case SLANG_STAGE_VERTEX:
            return wgpu::ShaderStage::eVertex;
        case SLANG_STAGE_FRAGMENT:
            return wgpu::ShaderStage::eFragment;
        case SLANG_STAGE_COMPUTE:
            return wgpu::ShaderStage::eCompute;
        default:
            return wgpu::ShaderStage::eNone;
    }
}

[[nodiscard]] wgpu::TextureViewDimension slang_shape_to_wgpu_view_dimension(SlangResourceShape raw) noexcept {
    const auto base      = static_cast<SlangResourceShape>(raw & SLANG_RESOURCE_BASE_SHAPE_MASK);
    const bool is_array  = (raw & SLANG_TEXTURE_ARRAY_FLAG) != 0;
    switch (base) {
        case SLANG_TEXTURE_1D:
            return is_array ? wgpu::TextureViewDimension::eUndefined : wgpu::TextureViewDimension::e1D;
        case SLANG_TEXTURE_2D:
            return is_array ? wgpu::TextureViewDimension::e2DArray : wgpu::TextureViewDimension::e2D;
        case SLANG_TEXTURE_CUBE:
            return is_array ? wgpu::TextureViewDimension::eCubeArray : wgpu::TextureViewDimension::eCube;
        case SLANG_TEXTURE_3D:
            return is_array ? wgpu::TextureViewDimension::eUndefined : wgpu::TextureViewDimension::e3D;
        default:
            return wgpu::TextureViewDimension::eUndefined;
    }
}

[[nodiscard]] wgpu::TextureSampleType slang_sample_to_wgpu(ScalarType scalar, bool is_shadow) noexcept {
    if (is_shadow) return wgpu::TextureSampleType::eDepth;
    switch (scalar) {
        case ScalarType::Float32:
        case ScalarType::Float16:
            return wgpu::TextureSampleType::eFloat;
        case ScalarType::Int32:
        case ScalarType::Int16:
        case ScalarType::Int8:
            return wgpu::TextureSampleType::eSint;
        case ScalarType::UInt32:
        case ScalarType::UInt16:
        case ScalarType::UInt8:
            return wgpu::TextureSampleType::eUint;
        default:
            return wgpu::TextureSampleType::eUndefined;
    }
}

[[nodiscard]] wgpu::StorageTextureAccess slang_access_to_wgpu_storage(SlangResourceAccess access) noexcept {
    switch (access) {
        case SLANG_RESOURCE_ACCESS_READ:
            return wgpu::StorageTextureAccess::eReadOnly;
        case SLANG_RESOURCE_ACCESS_WRITE:
            return wgpu::StorageTextureAccess::eWriteOnly;
        case SLANG_RESOURCE_ACCESS_READ_WRITE:
            return wgpu::StorageTextureAccess::eReadWrite;
        default:
            return wgpu::StorageTextureAccess::eUndefined;
    }
}

[[nodiscard]] wgpu::TextureFormat slang_image_format_to_wgpu(SlangImageFormat format) noexcept {
    using W = wgpu::TextureFormat;
    static constexpr std::array<std::pair<SlangImageFormat, W>, 40> k_table{{
        {SLANG_IMAGE_FORMAT_rgba32f, W::eRGBA32Float},
        {SLANG_IMAGE_FORMAT_rgba16f, W::eRGBA16Float},
        {SLANG_IMAGE_FORMAT_rg32f, W::eRG32Float},
        {SLANG_IMAGE_FORMAT_rg16f, W::eRG16Float},
        {SLANG_IMAGE_FORMAT_r11f_g11f_b10f, W::eRG11B10Ufloat},
        {SLANG_IMAGE_FORMAT_r32f, W::eR32Float},
        {SLANG_IMAGE_FORMAT_r16f, W::eR16Float},
        {SLANG_IMAGE_FORMAT_rgba16, W::eRGBA16Unorm},
        {SLANG_IMAGE_FORMAT_rgb10_a2, W::eRGB10A2Unorm},
        {SLANG_IMAGE_FORMAT_rgba8, W::eRGBA8Unorm},
        {SLANG_IMAGE_FORMAT_rg16, W::eRG16Unorm},
        {SLANG_IMAGE_FORMAT_rg8, W::eRG8Unorm},
        {SLANG_IMAGE_FORMAT_r16, W::eR16Unorm},
        {SLANG_IMAGE_FORMAT_r8, W::eR8Unorm},
        {SLANG_IMAGE_FORMAT_rgba16_snorm, W::eRGBA16Snorm},
        {SLANG_IMAGE_FORMAT_rgba8_snorm, W::eRGBA8Snorm},
        {SLANG_IMAGE_FORMAT_rg16_snorm, W::eRG16Snorm},
        {SLANG_IMAGE_FORMAT_rg8_snorm, W::eRG8Snorm},
        {SLANG_IMAGE_FORMAT_r16_snorm, W::eR16Snorm},
        {SLANG_IMAGE_FORMAT_r8_snorm, W::eR8Snorm},
        {SLANG_IMAGE_FORMAT_rgba32i, W::eRGBA32Sint},
        {SLANG_IMAGE_FORMAT_rgba16i, W::eRGBA16Sint},
        {SLANG_IMAGE_FORMAT_rgba8i, W::eRGBA8Sint},
        {SLANG_IMAGE_FORMAT_rg32i, W::eRG32Sint},
        {SLANG_IMAGE_FORMAT_rg16i, W::eRG16Sint},
        {SLANG_IMAGE_FORMAT_rg8i, W::eRG8Sint},
        {SLANG_IMAGE_FORMAT_r32i, W::eR32Sint},
        {SLANG_IMAGE_FORMAT_r16i, W::eR16Sint},
        {SLANG_IMAGE_FORMAT_r8i, W::eR8Sint},
        {SLANG_IMAGE_FORMAT_rgba32ui, W::eRGBA32Uint},
        {SLANG_IMAGE_FORMAT_rgba16ui, W::eRGBA16Uint},
        {SLANG_IMAGE_FORMAT_rgb10_a2ui, W::eRGB10A2Uint},
        {SLANG_IMAGE_FORMAT_rgba8ui, W::eRGBA8Uint},
        {SLANG_IMAGE_FORMAT_rg32ui, W::eRG32Uint},
        {SLANG_IMAGE_FORMAT_rg16ui, W::eRG16Uint},
        {SLANG_IMAGE_FORMAT_rg8ui, W::eRG8Uint},
        {SLANG_IMAGE_FORMAT_r32ui, W::eR32Uint},
        {SLANG_IMAGE_FORMAT_r16ui, W::eR16Uint},
        {SLANG_IMAGE_FORMAT_r8ui, W::eR8Uint},
        {SLANG_IMAGE_FORMAT_bgra8, W::eBGRA8Unorm},
    }};
    for (const auto& [slang_fmt, wgpu_fmt] : k_table) {
        if (slang_fmt == format) return wgpu_fmt;
    }
    return W::eUndefined;
}

NumericLayout to_numeric_layout(slang::TypeLayoutReflection* t) noexcept {
    if (!t) return {};
    const auto kind = t->getKind();
    auto scalar     = t->getScalarType();
    if (scalar == ScalarType::None && t->getElementTypeLayout()) {
        scalar = t->getElementTypeLayout()->getScalarType();
    }
    if (kind == TypeKind::Scalar) {
        return NumericLayout{.scalar = scalar, .matrix_layout = MatrixLayout::Unknown, .rows = 1, .columns = 1};
    }
    if (kind == TypeKind::Vector) {
        const std::size_t elem_count = t->getElementCount();
        const std::uint32_t dim =
            (elem_count > 0 && elem_count < SLANG_UNKNOWN_SIZE)
                ? static_cast<std::uint32_t>(elem_count)
                : std::max(t->getRowCount(), t->getColumnCount());
        return NumericLayout{
            .scalar        = scalar,
            .matrix_layout = MatrixLayout::Unknown,
            .rows          = 1,
            .columns       = static_cast<std::uint8_t>(dim),
        };
    }
    if (kind == TypeKind::Matrix) {
        const std::uint8_t rows = static_cast<std::uint8_t>(t->getRowCount());
        const std::uint8_t cols = static_cast<std::uint8_t>(t->getColumnCount());
        auto layout_mode        = static_cast<MatrixLayout>(t->getMatrixLayoutMode());
        if (layout_mode == MatrixLayout::Unknown) layout_mode = MatrixLayout::ColumnMajor;
        std::size_t stride = t->getElementStride(SLANG_PARAMETER_CATEGORY_UNIFORM);
        if (stride == 0 || stride >= SLANG_UNKNOWN_SIZE) {
            if (auto* elem = t->getElementTypeLayout()) stride = elem->getStride(SLANG_PARAMETER_CATEGORY_UNIFORM);
        }
        if (stride == 0 || stride >= SLANG_UNKNOWN_SIZE) {
            const std::size_t major = (layout_mode == MatrixLayout::RowMajor) ? rows : cols;
            const std::size_t total = safe_size(t->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM));
            if (major > 0 && total > 0) stride = (total + major - 1) / major;
        }
        return NumericLayout{
            .scalar        = scalar,
            .matrix_layout = layout_mode,
            .rows          = rows,
            .columns       = cols,
            .matrix_stride = static_cast<std::uint16_t>(stride >= SLANG_UNKNOWN_SIZE ? 0u : stride),
        };
    }
    return {};
}

}  // namespace

namespace detail {

struct ReflectBuilder {
   public:
    explicit ReflectBuilder(InterfaceData& target, slang::ProgramLayout* program_layout = nullptr)
        : out_(target), program_layout_(program_layout) {}

    [[nodiscard]] static InterfaceData::NameRange intern_name(InterfaceData& data, std::string_view text) {
        if (text.empty()) return {0, 0};
        const auto offset = static_cast<std::uint32_t>(data.names_.size());
        const auto length = static_cast<std::uint32_t>(text.size());
        data.names_.append(text);
        return {offset, length};
    }

    void add_parameter(slang::VariableLayoutReflection* var,
                       const std::string& prefix,
                       std::uint32_t base_set,
                       std::uint32_t base_index,
                       bool top_level) {
        if (!var) return;
        auto* type = var->getTypeLayout();
        if (!type) return;

        const std::string_view local_name = safe_cstr(var->getName());
        std::string full_name;
        if (prefix.empty()) {
            full_name = std::string(local_name);
        } else if (local_name.empty()) {
            full_name = prefix;
        } else {
            full_name = prefix + "." + std::string(local_name);
        }

        const auto slot_space = top_level ? safe_u32(var->getBindingSpace())
                                          : safe_u32(var->getBindingSpace(SLANG_PARAMETER_CATEGORY_DESCRIPTOR_TABLE_SLOT));
        const auto slot_index = top_level ? safe_u32(var->getBindingIndex())
                                          : safe_u32(var->getOffset(SLANG_PARAMETER_CATEGORY_DESCRIPTOR_TABLE_SLOT));
        const std::uint32_t set_id   = base_set + slot_space;
        const std::uint32_t index_id = base_index + slot_index;
        const auto kind              = type->getKind();

        if (kind == TypeKind::ParameterBlock) {
            const auto sub_space_size = type->getSize(SLANG_PARAMETER_CATEGORY_SUB_ELEMENT_REGISTER_SPACE);
            std::uint32_t block_set   = set_id;
            if (sub_space_size > 0 && sub_space_size < SLANG_UNKNOWN_SIZE) {
                block_set = base_set + safe_u32(var->getOffset(SLANG_PARAMETER_CATEGORY_SUB_ELEMENT_REGISTER_SPACE));
            }
            auto* container_var = type->getContainerVarLayout();
            auto* elem_var      = type->getElementVarLayout();
            auto* elem_type     = elem_var ? elem_var->getTypeLayout() : type->getElementTypeLayout();
            if (!elem_type) {
                add_unsupported(full_name, {set_id, index_id}, type);
                return;
            }
            const std::uint32_t uniform_set =
                block_set +
                (container_var ? safe_u32(container_var->getBindingSpace(SLANG_PARAMETER_CATEGORY_DESCRIPTOR_TABLE_SLOT))
                               : 0u);
            const std::uint32_t uniform_idx =
                base_index +
                (container_var ? safe_u32(container_var->getOffset(SLANG_PARAMETER_CATEGORY_DESCRIPTOR_TABLE_SLOT))
                               : 0u);
            const std::size_t uniform_bytes = elem_type->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM);
            if (uniform_bytes > 0 && uniform_bytes < SLANG_UNKNOWN_SIZE) {
                const auto sid = intern_struct(elem_type, full_name);
                InterfaceData::BindingRecord rec{};
                rec.name             = intern_name(out_, full_name);
                rec.id               = {uniform_set, uniform_idx};
                rec.type_kind        = TypeKind::ConstantBuffer;
                rec.descriptor_count = 1;
                rec.category         = BindingCategory::Uniform;
                rec.buffer_type      = wgpu::BufferBindingType::eUniform;
                rec.struct_id        = sid;
                rec.size             = uniform_bytes;
                rec.alignment =
                    elem_type->getAlignment() > 0 ? static_cast<std::uint32_t>(elem_type->getAlignment()) : 16u;
                out_.bindings_.push_back(rec);
            }
            const std::uint32_t child_base_set =
                block_set +
                (elem_var ? safe_u32(elem_var->getBindingSpace(SLANG_PARAMETER_CATEGORY_DESCRIPTOR_TABLE_SLOT)) : 0u);
            const std::uint32_t child_base_index =
                base_index +
                (elem_var ? safe_u32(elem_var->getOffset(SLANG_PARAMETER_CATEGORY_DESCRIPTOR_TABLE_SLOT)) : 0u);
            if (elem_type->getKind() == TypeKind::Struct) {
                for (unsigned i = 0; i < elem_type->getFieldCount(); ++i) {
                    add_parameter(elem_type->getFieldByIndex(i), full_name, child_base_set, child_base_index, false);
                }
            }
            return;
        }

        if (kind == TypeKind::Struct) {
            if (type->getBindingRangeCount() > 0) {
                for (unsigned i = 0; i < type->getFieldCount(); ++i) {
                    add_parameter(type->getFieldByIndex(i), full_name, set_id, index_id, false);
                }
            }
            return;
        }

        if (kind == TypeKind::Scalar || kind == TypeKind::Vector || kind == TypeKind::Matrix) {
            return;
        }

        const auto range_count       = type->getBindingRangeCount();
        const auto btype             = range_count > 0 ? type->getBindingRangeType(0) : slang::BindingType::Unknown;
        const std::size_t desc_count = range_count > 0 ? type->getBindingRangeBindingCount(0) : 1u;

        InterfaceData::BindingRecord rec{};
        rec.name             = intern_name(out_, full_name);
        rec.id               = {set_id, index_id};
        rec.type_kind        = kind;
        rec.descriptor_count = desc_count == SLANG_UNKNOWN_SIZE ? 0u : desc_count;

        switch (kind) {
            case TypeKind::ConstantBuffer: {
                auto* elem = type->getElementTypeLayout();
                if (desc_count == 1 && elem && elem->getSize() > 0 && elem->getSize() < SLANG_UNKNOWN_SIZE) {
                    rec.category    = BindingCategory::Uniform;
                    rec.buffer_type = wgpu::BufferBindingType::eUniform;
                    rec.struct_id   = intern_struct(elem, full_name);
                    rec.size        = elem->getSize();
                    rec.alignment   = elem->getAlignment() > 0 ? static_cast<std::uint32_t>(elem->getAlignment()) : 16u;
                }
                break;
            }
            case TypeKind::Resource: {
                const auto raw_shape  = type->getResourceShape();
                const auto base_shape = static_cast<SlangResourceShape>(raw_shape & SLANG_RESOURCE_BASE_SHAPE_MASK);
                const auto raw_access = type->getResourceAccess();
                if (desc_count != 1) break;
                if (base_shape == SLANG_STRUCTURED_BUFFER || base_shape == SLANG_BYTE_ADDRESS_BUFFER) {
                    rec.category = BindingCategory::StorageBuffer;
                    rec.buffer_type =
                        raw_access == SLANG_RESOURCE_ACCESS_READ ? wgpu::BufferBindingType::eReadOnlyStorage
                                                                 : wgpu::BufferBindingType::eStorage;
                    rec.raw_byte_address = base_shape == SLANG_BYTE_ADDRESS_BUFFER;
                    if (rec.raw_byte_address) {
                        rec.element_stride = 4;
                        rec.size           = 0;
                    } else if (auto* elem = type->getElementTypeLayout()) {
                        std::size_t elem_stride = elem->getStride(SLANG_PARAMETER_CATEGORY_UNIFORM);
                        if (elem_stride == 0 || elem_stride >= SLANG_UNKNOWN_SIZE) {
                            elem_stride = safe_size(elem->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM));
                        }
                        rec.element_stride = elem_stride;
                        rec.size           = elem_stride;
                        rec.element_kind   = elem->getKind();
                        if (rec.element_kind == TypeKind::Struct) {
                            rec.struct_id = intern_struct(elem, full_name + "_element");
                        } else {
                            rec.element_numeric = to_numeric_layout(elem);
                        }
                    }
                } else if (base_shape == SLANG_TEXTURE_1D || base_shape == SLANG_TEXTURE_2D ||
                           base_shape == SLANG_TEXTURE_3D || base_shape == SLANG_TEXTURE_CUBE) {
                    rec.texture_dimension    = slang_shape_to_wgpu_view_dimension(raw_shape);
                    rec.texture_multisampled = (raw_shape & SLANG_TEXTURE_MULTISAMPLE_FLAG) != 0;
                    if (auto* res = type->getResourceResultType()) {
                        rec.sample_scalar = res->getScalarType();
                    }
                    const bool sampled =
                        btype != slang::BindingType::MutableTexture && raw_access == SLANG_RESOURCE_ACCESS_READ;
                    if (sampled) {
                        rec.category            = BindingCategory::SampledTexture;
                        const bool is_shadow    = (raw_shape & SLANG_TEXTURE_SHADOW_FLAG) != 0;
                        rec.texture_sample_type = slang_sample_to_wgpu(rec.sample_scalar, is_shadow);
                    } else {
                        rec.category       = BindingCategory::StorageTexture;
                        rec.storage_access = slang_access_to_wgpu_storage(raw_access);
                        rec.texture_format = slang_image_format_to_wgpu(var->getImageFormat());
                    }
                }
                break;
            }
            case TypeKind::ShaderStorageBuffer: {
                if (desc_count != 1) break;
                rec.category      = BindingCategory::StorageBuffer;
                rec.storage_block = true;
                const auto raw_access = type->getResourceAccess();
                rec.buffer_type = raw_access == SLANG_RESOURCE_ACCESS_READ ? wgpu::BufferBindingType::eReadOnlyStorage
                                                                           : wgpu::BufferBindingType::eStorage;
                auto* elem_var = type->getElementVarLayout();
                auto* elem     = elem_var ? elem_var->getTypeLayout() : type->getElementTypeLayout();
                if (elem && elem->getKind() == TypeKind::None) elem = type->getElementTypeLayout();
                if ((!elem || elem->getKind() == TypeKind::None) && program_layout_ && type->getType()) {
                    if (auto* gc = type->getType()->getGenericContainer(); gc && gc->getTypeParameterCount() > 0) {
                        if (auto* ct = gc->getConcreteType(gc->getTypeParameter(0))) {
                            elem = program_layout_->getTypeLayout(ct, slang::LayoutRules::DefaultStructuredBuffer);
                        }
                    }
                }
                if (elem && elem->getKind() != TypeKind::None) {
                    rec.element_kind = elem->getKind();
                    if (rec.element_kind == TypeKind::Struct) {
                        const auto sid = intern_struct(elem, full_name + "_storage");
                        rec.struct_id  = sid;
                        rec.size       = out_.structs_[sid.index].size;
                    } else {
                        rec.size            = safe_size(elem->getSize());
                        rec.element_numeric = to_numeric_layout(elem);
                    }
                    std::size_t stride = elem->getStride(SLANG_PARAMETER_CATEGORY_UNIFORM);
                    if (stride == 0 || stride >= SLANG_UNKNOWN_SIZE) stride = rec.size;
                    rec.element_stride = stride;
                }
                break;
            }
            case TypeKind::SamplerState: {
                if (desc_count != 1) break;
                rec.category     = BindingCategory::Sampler;
                rec.sampler_type = safe_cstr(type->getName()) == "SamplerComparisonState"
                                       ? wgpu::SamplerBindingType::eComparison
                                       : wgpu::SamplerBindingType::eFiltering;
                break;
            }
            default:
                break;
        }
        out_.bindings_.push_back(rec);
    }

    StructId intern_struct(slang::TypeLayoutReflection* type_layout, std::string_view fallback_name) {
        if (const auto found = struct_cache_.find(type_layout); found != struct_cache_.end()) {
            return found->second;
        }
        std::vector<InterfaceData::FieldRecord> local_fields;
        std::string_view type_name = safe_cstr(type_layout->getName());
        if (type_name.empty()) type_name = fallback_name;
        const auto name_range = intern_name(out_, type_name);
        std::size_t size      = type_layout->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM);
        std::size_t stride    = safe_size(type_layout->getStride(SLANG_PARAMETER_CATEGORY_UNIFORM));
        const std::uint32_t alignment =
            type_layout->getAlignment() > 0 ? static_cast<std::uint32_t>(type_layout->getAlignment()) : 0u;
        bool has_unbounded = false;

        if (type_layout->getKind() == TypeKind::Struct) {
            std::size_t max_fixed_end = 0;
            for (unsigned i = 0; i < type_layout->getFieldCount(); ++i) {
                auto* f = type_layout->getFieldByIndex(i);
                if (!f) continue;
                auto* ft = f->getTypeLayout();
                if (!ft) continue;
                const auto fkind = ft->getKind();
                if (fkind == TypeKind::Resource || fkind == TypeKind::SamplerState ||
                    fkind == TypeKind::ConstantBuffer || fkind == TypeKind::ParameterBlock ||
                    fkind == TypeKind::TextureBuffer || fkind == TypeKind::ShaderStorageBuffer) {
                    continue;
                }
                const std::string_view fname = safe_cstr(f->getName());
                if (fname.empty()) continue;
                const std::size_t foffset = f->getOffset(SLANG_PARAMETER_CATEGORY_UNIFORM);
                if (foffset >= SLANG_UNKNOWN_SIZE) continue;

                InterfaceData::FieldRecord field{};
                field.name      = intern_name(out_, fname);
                field.offset    = foffset;
                field.kind      = fkind;
                field.alignment = ft->getAlignment() > 0 ? static_cast<std::uint32_t>(ft->getAlignment()) : 0u;
                field.stride    = safe_size(ft->getStride(SLANG_PARAMETER_CATEGORY_UNIFORM));

                if (fkind == TypeKind::Struct) {
                    const auto child_size = ft->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM);
                    if (child_size == 0) continue;
                    const auto child_id = intern_struct(ft, fname);
                    field.struct_id     = child_id;
                    field.size          = out_.structs_[child_id.index].size;
                    has_unbounded |= out_.structs_[child_id.index].has_unbounded_array;
                } else if (fkind == TypeKind::Array) {
                    const std::size_t raw_size = ft->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM);
                    const std::size_t count    = ft->getElementCount();
                    if (count == SLANG_UNBOUNDED_SIZE || raw_size == SLANG_UNBOUNDED_SIZE) {
                        has_unbounded     = true;
                        field.array_count = k_unbounded_count;
                        field.size        = 0;
                    } else if (count >= SLANG_UNKNOWN_SIZE || raw_size >= SLANG_UNKNOWN_SIZE) {
                        continue;
                    } else {
                        field.array_count = count;
                        field.size        = raw_size;
                    }
                    std::size_t elem_stride = ft->getElementStride(SLANG_PARAMETER_CATEGORY_UNIFORM);
                    auto* elem              = ft->getElementTypeLayout();
                    if (elem) {
                        field.element_kind = elem->getKind();
                        if (elem->getKind() == TypeKind::Struct) {
                            const auto elem_id = intern_struct(elem, std::string(fname) + "_elem");
                            field.struct_id    = elem_id;
                            field.element_size = out_.structs_[elem_id.index].size;
                            if (elem_stride == 0 || elem_stride >= SLANG_UNKNOWN_SIZE) {
                                elem_stride = out_.structs_[elem_id.index].stride ? out_.structs_[elem_id.index].stride
                                                                                  : field.element_size;
                            }
                        } else {
                            field.element_size = safe_size(elem->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM));
                            field.numeric      = to_numeric_layout(elem);
                            if (elem_stride == 0 || elem_stride >= SLANG_UNKNOWN_SIZE) {
                                elem_stride = safe_size(elem->getStride(SLANG_PARAMETER_CATEGORY_UNIFORM));
                            }
                        }
                    }
                    field.array_stride = elem_stride >= SLANG_UNKNOWN_SIZE ? 0u : elem_stride;
                } else {
                    const std::size_t fsize = ft->getSize(SLANG_PARAMETER_CATEGORY_UNIFORM);
                    if (fsize >= SLANG_UNKNOWN_SIZE) continue;
                    field.size    = fsize;
                    field.numeric = to_numeric_layout(ft);
                }

                max_fixed_end = std::max(max_fixed_end, field.offset + field.size);
                local_fields.push_back(field);
            }
            if (size >= SLANG_UNKNOWN_SIZE) size = max_fixed_end;
        } else {
            const std::size_t val_size = safe_size(size);
            InterfaceData::FieldRecord field{};
            field.name      = intern_name(out_, "value");
            field.offset    = 0;
            field.size      = val_size;
            field.stride    = stride;
            field.alignment = alignment;
            field.kind      = type_layout->getKind();
            field.numeric   = to_numeric_layout(type_layout);
            local_fields.push_back(field);
            size = val_size;
        }

        const auto first_field = static_cast<std::uint32_t>(out_.fields_.size());
        const auto field_count = static_cast<std::uint32_t>(local_fields.size());
        out_.fields_.insert(out_.fields_.end(), local_fields.begin(), local_fields.end());

        const StructId id{static_cast<std::uint32_t>(out_.structs_.size())};
        out_.structs_.push_back(InterfaceData::StructRecord{
            .name                = name_range,
            .size                = safe_size(size),
            .stride              = stride,
            .alignment           = alignment,
            .first_field         = first_field,
            .field_count         = field_count,
            .has_unbounded_array = has_unbounded,
        });
        struct_cache_.emplace(type_layout, id);
        return id;
    }

   private:
    void add_unsupported(std::string_view name, BindingId id, slang::TypeLayoutReflection* type) {
        out_.bindings_.push_back(InterfaceData::BindingRecord{
            .name      = intern_name(out_, name),
            .id        = id,
            .type_kind = type->getKind(),
            .category  = BindingCategory::Unsupported,
        });
    }

   public:
    static StructId copy_struct_recursive(const InterfaceData& src,
                                          StructId src_id,
                                          InterfaceData& dst,
                                          std::unordered_map<std::uint32_t, StructId>& remap) {
        if (const auto it = remap.find(src_id.index); it != remap.end()) return it->second;
        const StructView view{&src, src_id.index};
        std::vector<InterfaceData::FieldRecord> local_fields;
        local_fields.reserve(view.field_count());
        for (auto fv : view.fields()) {
            std::optional<StructId> child_struct;
            if (auto sub = fv.as_struct()) {
                child_struct = copy_struct_recursive(src, sub->id(), dst, remap);
            } else if (auto elem = fv.struct_element(0)) {
                child_struct = copy_struct_recursive(src, elem->id(), dst, remap);
            }
            InterfaceData::FieldRecord rec{};
            rec.name         = intern_name(dst, fv.name());
            rec.offset       = fv.local_offset();
            rec.size         = fv.size();
            rec.stride       = fv.stride();
            rec.alignment    = fv.alignment();
            rec.kind         = fv.kind();
            rec.numeric      = fv.numeric();
            rec.struct_id    = child_struct;
            rec.array_count  = fv.array_count();
            rec.array_stride = fv.array_stride();
            rec.element_kind = fv.element_kind();
            rec.element_size = fv.element_size();
            local_fields.push_back(rec);
        }
        const auto first_field = static_cast<std::uint32_t>(dst.fields_.size());
        const auto field_count = static_cast<std::uint32_t>(local_fields.size());
        dst.fields_.insert(dst.fields_.end(), local_fields.begin(), local_fields.end());
        const StructId dst_id{static_cast<std::uint32_t>(dst.structs_.size())};
        dst.structs_.push_back(InterfaceData::StructRecord{
            .name                = intern_name(dst, view.name()),
            .size                = view.size(),
            .stride              = view.stride(),
            .alignment           = view.alignment(),
            .first_field         = first_field,
            .field_count         = field_count,
            .has_unbounded_array = view.has_unbounded_array(),
        });
        remap.emplace(src_id.index, dst_id);
        return dst_id;
    }

    InterfaceData& out_;
    slang::ProgramLayout* program_layout_ = nullptr;
    std::unordered_map<slang::TypeLayoutReflection*, StructId> struct_cache_;
};

}  // namespace detail

std::optional<wgpu::BindGroupLayoutEntry> BindingView::to_layout_entry(
    std::optional<wgpu::ShaderStage> visibility_override) const noexcept {
    if (is_unbounded_array()) return std::nullopt;
    const auto visibility = visibility_override.value_or(stages());
    if (visibility == wgpu::ShaderStage::eNone) return std::nullopt;

    wgpu::BindGroupLayoutEntry entry{};
    entry.setBinding(index()).setVisibility(visibility);

    switch (category()) {
        case BindingCategory::Uniform:
        case BindingCategory::StorageBuffer: {
            entry.setBuffer(wgpu::BufferBindingLayout{}.setType(buffer_type()).setMinBindingSize(size()));
            return entry;
        }
        case BindingCategory::SampledTexture: {
            const auto dim    = texture_view_dimension();
            const auto sample = texture_sample_type();
            if (dim == wgpu::TextureViewDimension::eUndefined || sample == wgpu::TextureSampleType::eUndefined) {
                return std::nullopt;
            }
            entry.setTexture(wgpu::TextureBindingLayout{}
                                 .setViewDimension(dim)
                                 .setSampleType(sample)
                                 .setMultisampled(wgpu::Bool{is_texture_multisample()}));
            return entry;
        }
        case BindingCategory::StorageTexture: {
            const auto dim    = texture_view_dimension();
            const auto access = storage_texture_access();
            const auto fmt    = texture_format();
            if (dim == wgpu::TextureViewDimension::eUndefined ||
                access == wgpu::StorageTextureAccess::eUndefined || fmt == wgpu::TextureFormat::eUndefined) {
                return std::nullopt;
            }
            entry.setStorageTexture(
                wgpu::StorageTextureBindingLayout{}.setViewDimension(dim).setAccess(access).setFormat(fmt));
            return entry;
        }
        case BindingCategory::Sampler: {
            entry.setSampler(wgpu::SamplerBindingLayout{}.setType(sampler_type()));
            return entry;
        }
        case BindingCategory::Unsupported:
        default:
            return std::nullopt;
    }
}

std::optional<ShaderInterface> ShaderInterface::reflect(slang::IComponentType& linked) {
    auto* layout = linked.getLayout(0);
    if (!layout) return std::nullopt;

    ShaderInterface out;
    detail::ReflectBuilder builder(out.data_, layout);
    for (unsigned i = 0; i < layout->getParameterCount(); ++i) {
        builder.add_parameter(layout->getParameterByIndex(i), {}, 0u, 0u, true);
    }

    using BindingRecord = detail::InterfaceData::BindingRecord;
    using EntryRecord   = detail::InterfaceData::EntryRecord;

    std::stable_sort(out.data_.bindings_.begin(), out.data_.bindings_.end(),
                     [](const BindingRecord& lhs, const BindingRecord& rhs) { return lhs.id < rhs.id; });

    const SlangUInt entry_count = layout->getEntryPointCount();
    out.data_.entries_.reserve(entry_count);
    for (SlangUInt i = 0; i < entry_count; ++i) {
        auto* entry = layout->getEntryPointByIndex(i);
        if (!entry) continue;
        const auto* name_override    = entry->getNameOverride();
        const std::string_view ename = (name_override && *name_override) ? safe_cstr(name_override)
                                                                         : safe_cstr(entry->getName());
        const auto stage             = slang_stage_to_wgpu(entry->getStage());
        std::array<std::uint32_t, 3> wg{};
        if (stage == wgpu::ShaderStage::eCompute) {
            SlangUInt dims[3]{};
            entry->getComputeThreadGroupSize(3, dims);
            for (int axis = 0; axis < 3; ++axis) wg[axis] = static_cast<std::uint32_t>(dims[axis]);
        }

        Slang::ComPtr<slang::IMetadata> metadata;
        linked.getEntryPointMetadata(static_cast<SlangInt>(i), 0, metadata.writeRef());

        const auto first_slot = static_cast<std::uint32_t>(out.data_.entry_binding_slots_.size());
        for (std::uint32_t b = 0; b < out.data_.bindings_.size(); ++b) {
            bool used = true;
            if (metadata) {
                bool reflected_usage = true;
                if (SLANG_SUCCEEDED(metadata->isParameterLocationUsed(
                        SLANG_PARAMETER_CATEGORY_DESCRIPTOR_TABLE_SLOT, out.data_.bindings_[b].id.set,
                        out.data_.bindings_[b].id.index, reflected_usage))) {
                    used = reflected_usage;
                }
            }
            if (used) {
                out.data_.entry_binding_slots_.push_back(b);
                out.data_.bindings_[b].stages |= stage;
            }
        }
        const auto count = static_cast<std::uint32_t>(out.data_.entry_binding_slots_.size()) - first_slot;
        out.data_.entries_.push_back(EntryRecord{
            .name           = detail::ReflectBuilder::intern_name(out.data_, ename),
            .stage          = stage,
            .workgroup_size = wg,
            .first_slot     = first_slot,
            .slot_count     = count,
        });
    }
    return out;
}

std::optional<ShaderInterface> ShaderInterface::merge_disjoint(const ShaderInterface& first,
                                                               std::string_view first_entry,
                                                               const ShaderInterface& second,
                                                               std::string_view second_entry) {
    const auto e1 = first.entry(first_entry);
    const auto e2 = second.entry(second_entry);
    if (!e1 || !e2 || e1->name() == e2->name()) return std::nullopt;

    using BindingRecord = detail::InterfaceData::BindingRecord;
    using EntryRecord   = detail::InterfaceData::EntryRecord;

    ShaderInterface out;
    auto copy_from = [&](const ShaderInterface& src, EntryPointView ep) -> bool {
        std::unordered_map<std::uint32_t, StructId> remap;
        const auto first_slot = static_cast<std::uint32_t>(out.data_.entry_binding_slots_.size());
        for (const auto bv : ep.active_bindings()) {
            const auto& src_rec = src.data_.bindings_[bv.slot_];
            const auto bname    = src.data_.name_view(src_rec.name);
            for (const auto& existing : out.data_.bindings_) {
                if (out.data_.name_view(existing.name) == bname || existing.id == src_rec.id) return false;
            }
            BindingRecord dst_rec = src_rec;
            dst_rec.name          = detail::ReflectBuilder::intern_name(out.data_, bname);
            dst_rec.stages        = ep.stage();
            if (src_rec.struct_id) {
                dst_rec.struct_id =
                    detail::ReflectBuilder::copy_struct_recursive(src.data_, *src_rec.struct_id, out.data_, remap);
            }
            const auto dst_slot = static_cast<std::uint32_t>(out.data_.bindings_.size());
            out.data_.bindings_.push_back(dst_rec);
            out.data_.entry_binding_slots_.push_back(dst_slot);
        }
        const auto count = static_cast<std::uint32_t>(out.data_.entry_binding_slots_.size()) - first_slot;
        out.data_.entries_.push_back(EntryRecord{
            .name           = detail::ReflectBuilder::intern_name(out.data_, ep.name()),
            .stage          = ep.stage(),
            .workgroup_size = ep.workgroup_size(),
            .first_slot     = first_slot,
            .slot_count     = count,
        });
        return true;
    };

    if (!copy_from(first, *e1) || !copy_from(second, *e2)) return std::nullopt;

    const std::size_t n = out.data_.bindings_.size();
    std::vector<std::uint32_t> order(n);
    for (std::uint32_t i = 0; i < n; ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](std::uint32_t lhs, std::uint32_t rhs) {
        return out.data_.bindings_[lhs].id < out.data_.bindings_[rhs].id;
    });

    std::vector<BindingRecord> sorted_bindings;
    sorted_bindings.reserve(n);
    std::vector<std::uint32_t> old_to_new(n);
    for (std::uint32_t new_idx = 0; new_idx < n; ++new_idx) {
        sorted_bindings.push_back(out.data_.bindings_[order[new_idx]]);
        old_to_new[order[new_idx]] = new_idx;
    }
    out.data_.bindings_ = std::move(sorted_bindings);
    for (auto& slot : out.data_.entry_binding_slots_) slot = old_to_new[slot];
    for (const auto& entry : out.data_.entries_) {
        std::sort(out.data_.entry_binding_slots_.begin() + entry.first_slot,
                  out.data_.entry_binding_slots_.begin() + entry.first_slot + entry.slot_count);
    }
    return out;
}

}  // namespace epix::shader
