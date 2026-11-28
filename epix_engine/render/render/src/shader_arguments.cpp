#include <epix/render/shader_arguments.hpp>

#include <algorithm>
#include <cstring>

namespace epix::render {
namespace {

bool is_writable_scalar(shader::ScalarType s) noexcept {
    using S = shader::ScalarType;
    switch (s) {
        case S::Bool:
        case S::Int32:
        case S::UInt32:
        case S::Int64:
        case S::UInt64:
        case S::Float32:
        case S::Float64:
        case S::Int8:
        case S::UInt8:
        case S::Int16:
        case S::UInt16:
            return true;
        default:
            return false;
    }
}

template <typename OnSpan, typename OnUnsupported>
void walk_matrix_spans(std::size_t rel_base,
                       const shader::NumericLayout& num,
                       OnSpan&& on_span,
                       OnUnsupported&& on_unsupported) {
    if (!is_writable_scalar(num.scalar) || num.scalar == shader::ScalarType::Bool || num.rows == 0 ||
        num.columns == 0) {
        on_unsupported(rel_base, shader::TypeKind::Matrix);
        return;
    }
    const std::size_t elem_bytes = shader::scalar_byte_size(num.scalar);
    const bool row_major         = num.matrix_layout == shader::MatrixLayout::RowMajor;
    const std::size_t majors     = row_major ? num.rows : num.columns;
    const std::size_t minors     = row_major ? num.columns : num.rows;
    const std::size_t vec_bytes  = minors * elem_bytes;
    const std::size_t stride     = num.matrix_stride ? num.matrix_stride : vec_bytes;
    for (std::size_t i = 0; i < majors; ++i) on_span(rel_base + i * stride, vec_bytes);
}

template <typename OnSpan, typename OnUnsupported>
void walk_field_leaf_spans_rel(const shader::FieldView& fv,
                               std::size_t base_offset,
                               OnSpan&& on_span,
                               OnUnsupported&& on_unsupported) {
    using Kind            = shader::TypeKind;
    const std::size_t rel = fv.offset() >= base_offset ? (fv.offset() - base_offset) : 0;

    if (fv.is_scalar() || fv.is_vector()) {
        if (!is_writable_scalar(fv.numeric().scalar) || fv.size() == 0) {
            on_unsupported(rel, fv.kind());
            return;
        }
        on_span(rel, fv.size());
        return;
    }
    if (fv.is_matrix()) {
        walk_matrix_spans(rel, fv.numeric(), on_span, on_unsupported);
        return;
    }
    if (auto sub = fv.as_struct()) {
        for (auto child : sub->fields()) walk_field_leaf_spans_rel(child, base_offset, on_span, on_unsupported);
        return;
    }
    if (fv.is_array()) {
        if (fv.is_unbounded_array()) {
            on_unsupported(rel, Kind::Array);
            return;
        }
        const std::size_t count  = fv.array_count();
        const std::size_t stride = fv.array_stride();
        const auto ekind         = fv.element_kind();
        if (ekind == Kind::Struct) {
            for (std::size_t i = 0; i < count; ++i) {
                auto elem = fv.struct_element(i);
                if (!elem) {
                    on_unsupported(rel + i * stride, Kind::Struct);
                    return;
                }
                for (auto child : elem->fields()) {
                    walk_field_leaf_spans_rel(child, base_offset, on_span, on_unsupported);
                }
            }
            return;
        }
        if (ekind == Kind::Scalar || ekind == Kind::Vector) {
            if (!is_writable_scalar(fv.numeric().scalar) || fv.element_size() == 0) {
                on_unsupported(rel, ekind);
                return;
            }
            for (std::size_t i = 0; i < count; ++i) on_span(rel + i * stride, fv.element_size());
            return;
        }
        if (ekind == Kind::Matrix) {
            for (std::size_t i = 0; i < count; ++i) {
                walk_matrix_spans(rel + i * stride, fv.numeric(), on_span, on_unsupported);
            }
            return;
        }
    }
    on_unsupported(rel, fv.kind());
}

bool struct_contains_field(shader::StructView st, const shader::FieldView& target) noexcept {
    for (const auto fv : st.fields()) {
        if (fv == target) return true;
        if (const auto sub = fv.as_struct()) {
            if (struct_contains_field(*sub, target)) return true;
        } else if (fv.is_array() && fv.element_kind() == shader::TypeKind::Struct && !fv.is_unbounded_array()) {
            const std::size_t count = fv.array_count();
            for (std::size_t i = 0; i < count; ++i) {
                if (const auto elem = fv.struct_element(i); elem && struct_contains_field(*elem, target)) {
                    return true;
                }
            }
        }
    }
    return false;
}

std::expected<void, UniformWriteError> pack_single_item(std::size_t rel_offset,
                                                        std::size_t dst_size,
                                                        shader::TypeKind dst_kind,
                                                        const shader::NumericLayout& dst_num,
                                                        const detail::ValueShape& src_shape,
                                                        std::span<const std::byte> src,
                                                        std::span<std::byte> dst_buffer,
                                                        std::size_t report_offset) noexcept {
    if (dst_kind != src_shape.kind || dst_num.scalar != src_shape.scalar || dst_num.rows != src_shape.rows ||
        dst_num.columns != src_shape.columns) {
        return std::unexpected(UniformWriteError::TypeMismatch{
            .field_offset     = report_offset,
            .expected_kind    = dst_kind,
            .expected_numeric = dst_num,
            .actual_kind      = src_shape.kind,
            .actual_scalar    = src_shape.scalar,
            .actual_rows      = src_shape.rows,
            .actual_columns   = src_shape.columns,
        });
    }
    if (rel_offset > dst_buffer.size()) {
        return std::unexpected(UniformWriteError::ForeignField{report_offset});
    }

    if (dst_kind == shader::TypeKind::Matrix) {
        const std::size_t elem_bytes = shader::scalar_byte_size(dst_num.scalar);
        const std::size_t rows       = dst_num.rows;
        const std::size_t cols       = dst_num.columns;
        if (elem_bytes == 0 || rows == 0 || cols == 0) {
            return std::unexpected(UniformWriteError::UnsupportedFieldLayout{report_offset, dst_kind});
        }
        const bool row_major         = dst_num.matrix_layout == shader::MatrixLayout::RowMajor;
        const std::size_t majors     = row_major ? rows : cols;
        const std::size_t minors     = row_major ? cols : rows;
        const std::size_t vec_bytes  = minors * elem_bytes;
        const std::size_t stride     = dst_num.matrix_stride ? dst_num.matrix_stride : vec_bytes;
        const std::size_t span_bytes = (majors - 1) * stride + vec_bytes;
        if (src.size() != rows * cols * elem_bytes || stride < vec_bytes || dst_size < span_bytes ||
            dst_buffer.size() - rel_offset < span_bytes) {
            return std::unexpected(UniformWriteError::UnsupportedFieldLayout{report_offset, dst_kind});
        }
        std::byte* base = dst_buffer.data() + rel_offset;
        if (row_major) {
            for (std::size_t r = 0; r < rows; ++r) {
                for (std::size_t c = 0; c < cols; ++c) {
                    std::memcpy(base + r * stride + c * elem_bytes, src.data() + (c * rows + r) * elem_bytes,
                                elem_bytes);
                }
            }
        } else {
            for (std::size_t c = 0; c < cols; ++c) {
                std::memcpy(base + c * stride, src.data() + c * vec_bytes, vec_bytes);
            }
        }
        return {};
    }

    if (dst_num.scalar == shader::ScalarType::Bool) {
        const std::size_t count     = src_shape.columns;
        const std::size_t comp_size = count == 0 ? 0 : (dst_size / count);
        if ((comp_size != 1 && comp_size != 4) || comp_size * count != dst_size || src.size() != count ||
            dst_buffer.size() - rel_offset < dst_size) {
            return std::unexpected(UniformWriteError::UnsupportedFieldLayout{report_offset, dst_kind});
        }
        std::byte* base = dst_buffer.data() + rel_offset;
        for (std::size_t i = 0; i < count; ++i) {
            const bool val = src[i] != std::byte{0};
            if (comp_size == 4) {
                const std::uint32_t encoded = val ? 1u : 0u;
                std::memcpy(base + i * 4, &encoded, sizeof(encoded));
            } else {
                const std::uint8_t encoded = val ? 1u : 0u;
                std::memcpy(base + i, &encoded, sizeof(encoded));
            }
        }
        return {};
    }

    if (src.size() != dst_size || dst_buffer.size() - rel_offset < dst_size) {
        return std::unexpected(UniformWriteError::UnsupportedFieldLayout{report_offset, dst_kind});
    }
    std::memcpy(dst_buffer.data() + rel_offset, src.data(), dst_size);
    return {};
}

std::expected<void, UniformWriteError> check_leaf_completeness(
    std::span<const std::uint8_t> leaf_mask,
    std::optional<UniformWriteError::UnsupportedFieldLayout> unsupported) noexcept {
    if (unsupported) {
        return std::unexpected(UniformWriteError{*unsupported});
    }
    for (std::size_t i = 0; i < leaf_mask.size(); ++i) {
        if (leaf_mask[i] == 1) {
            return std::unexpected(UniformWriteError::IncompleteWrite{i});
        }
    }
    return {};
}

std::optional<BufferBinding> upload_mapped_uniform(const wgpu::Device& device, std::span<const std::byte> data) {
    if (!device) return std::nullopt;
    const std::uint64_t aligned_size = std::max<std::uint64_t>(4u, (data.size() + 3u) & ~std::size_t{3});
    wgpu::Buffer buf                 = device.createBuffer(wgpu::BufferDescriptor{}
                                                               .setSize(aligned_size)
                                                               .setUsage(wgpu::BufferUsage::eUniform)
                                                               .setMappedAtCreation(wgpu::Bool{true}));
    if (!buf) return std::nullopt;
    if (!data.empty()) {
        if (void* mapped = buf.getMappedRange(0, aligned_size)) {
            std::memcpy(mapped, data.data(), data.size());
        } else {
            return std::nullopt;
        }
    }
    buf.unmap();
    return BufferBinding{std::move(buf), 0, aligned_size};
}

template <typename NativePipe, typename Fallback>
void extract_whole_pipeline_layouts(std::span<const wgpu::BindGroupLayout> pipe_layouts,
                                    const NativePipe& native,
                                    std::vector<wgpu::BindGroupLayout>& out_layouts,
                                    Fallback& out_fallback) {
    out_layouts.assign(pipe_layouts.begin(), pipe_layouts.end());
    if (out_layouts.empty()) out_fallback = native;
}

template <typename NativePipe, typename Fallback>
std::expected<void, ShaderArgInitError> extract_single_set_layout(std::span<const wgpu::BindGroupLayout> pipe_layouts,
                                                                  const NativePipe& native,
                                                                  std::uint32_t set,
                                                                  std::vector<wgpu::BindGroupLayout>& out_layouts,
                                                                  Fallback& out_fallback) {
    if (!pipe_layouts.empty()) {
        if (set >= pipe_layouts.size()) {
            return std::unexpected(
                ShaderArgInitError::SetOutOfRange{set, static_cast<std::uint32_t>(pipe_layouts.size())});
        }
        if (!pipe_layouts[set]) return std::unexpected(ShaderArgInitError::MissingLayout{set});
        out_layouts.push_back(pipe_layouts[set]);
    } else {
        out_fallback = native;
    }
    return {};
}

shader::BindingCategory layout_category(const wgpu::BindGroupLayoutEntry& entry) noexcept {
    using shader::BindingCategory;
    using enum wgpu::BufferBindingType;
    if (entry.bindingArraySize != 0) return BindingCategory::Unsupported;
    if (entry.buffer.type == eUniform || entry.buffer.type == eUndefined) return BindingCategory::Uniform;
    if (entry.buffer.type == eStorage || entry.buffer.type == eReadOnlyStorage) return BindingCategory::StorageBuffer;
    if (entry.texture.sampleType != wgpu::TextureSampleType::eBindingNotUsed) return BindingCategory::SampledTexture;
    if (entry.storageTexture.access != wgpu::StorageTextureAccess::eBindingNotUsed) return BindingCategory::StorageTexture;
    if (entry.sampler.type != wgpu::SamplerBindingType::eBindingNotUsed) return BindingCategory::Sampler;
    return BindingCategory::Unsupported;
}

}  // namespace

// ── UniformWriter ─────────────────────────────────────────────────────────────

std::expected<UniformWriter, ShaderArgInitError> UniformWriter::create(
    shader::StructView layout, std::span<std::byte> dst, std::span<std::uint8_t> leaf_mask) noexcept {
    const std::size_t required = layout.size();
    if (dst.size() < required) {
        return std::unexpected(ShaderArgInitError::BufferTooSmall{required, dst.size()});
    }
    if (!leaf_mask.empty() && leaf_mask.size() < required) {
        return std::unexpected(ShaderArgInitError::BufferTooSmall{required, leaf_mask.size()});
    }
    if (!leaf_mask.empty()) {
        std::memset(dst.data(), 0, required);
        std::memset(leaf_mask.data(), 0, required);
    }

    std::optional<UnsupportedLeaf> first_unsupported;
    for (const auto fv : layout.fields()) {
        walk_field_leaf_spans_rel(
            fv, layout.base_offset(),
            [&](std::size_t off, std::size_t len) {
                if (leaf_mask.empty()) return;
                const std::size_t end = std::min(off + len, required);
                for (std::size_t p = off; p < end; ++p) leaf_mask[p] = 1;
            },
            [&](std::size_t off, shader::TypeKind kind) {
                if (!first_unsupported) first_unsupported = UnsupportedLeaf{off, kind};
            });
    }

    return UniformWriter(layout, dst.first(required),
                         leaf_mask.empty() ? std::span<std::uint8_t>{} : leaf_mask.first(required),
                         first_unsupported);
}

std::expected<UniformWriter, ShaderArgInitError> UniformWriter::create(
    shader::BindingView uniform_binding, std::span<std::byte> dst, std::span<std::uint8_t> leaf_mask) noexcept {
    if (!uniform_binding.is_uniform()) {
        return std::unexpected(ShaderArgInitError::UnsupportedBinding{uniform_binding.id()});
    }
    const auto st = uniform_binding.as_struct();
    if (!st) {
        return std::unexpected(ShaderArgInitError::UnsupportedBinding{uniform_binding.id()});
    }
    return create(*st, dst, leaf_mask);
}

std::expected<shader::FieldView, ShaderArgLookupError> UniformWriter::field(std::string_view path) const noexcept {
    if (auto found = layout_.resolve_field(path)) return *found;
    return std::unexpected(ShaderArgLookupError::FieldNotFound{std::nullopt});
}

std::expected<std::size_t, UniformWriteError> UniformWriter::validate_write_target(
    const shader::FieldView& f) const noexcept {
    if (!struct_contains_field(layout_, f)) {
        return std::unexpected(UniformWriteError::ForeignField{f.offset()});
    }
    const std::size_t rel = f.offset() - layout_.base_offset();
    if (!leaf_mask_.empty()) {
        bool has_unsupported        = false;
        bool already_assigned       = false;
        std::size_t first_dup       = 0;
        std::size_t unsup_off       = 0;
        shader::TypeKind unsup_kind = shader::TypeKind::None;
        walk_field_leaf_spans_rel(
            f, layout_.base_offset(),
            [&](std::size_t off, std::size_t len) {
                const std::size_t end = std::min(off + len, leaf_mask_.size());
                for (std::size_t p = off; p < end; ++p) {
                    if (leaf_mask_[p] == 2 && !already_assigned) {
                        already_assigned = true;
                        first_dup        = p;
                    }
                }
            },
            [&](std::size_t off, shader::TypeKind kind) {
                if (!has_unsupported) {
                    has_unsupported = true;
                    unsup_off       = off;
                    unsup_kind      = kind;
                }
            });
        if (has_unsupported) {
            return std::unexpected(UniformWriteError::UnsupportedFieldLayout{unsup_off, unsup_kind});
        }
        if (already_assigned) {
            return std::unexpected(UniformWriteError::DuplicateFieldWrite{first_dup});
        }
    }
    return rel;
}

void UniformWriter::mark_written(const shader::FieldView& f) noexcept {
    if (leaf_mask_.empty()) return;
    walk_field_leaf_spans_rel(
        f, layout_.base_offset(),
        [&](std::size_t off, std::size_t len) {
            const std::size_t end = std::min(off + len, leaf_mask_.size());
            for (std::size_t p = off; p < end; ++p) leaf_mask_[p] = 2;
        },
        [](std::size_t, shader::TypeKind) {});
}

std::expected<void, UniformWriteError> UniformWriter::set_value(const shader::FieldView& f,
                                                                const detail::ValueShape& shape,
                                                                std::span<const std::byte> src) noexcept {
    const auto rel = validate_write_target(f);
    if (!rel) return std::unexpected(rel.error());
    auto res = pack_single_item(*rel, f.size(), f.kind(), f.numeric(), shape, src, dst_, f.offset());
    if (!res) return res;
    mark_written(f);
    return {};
}

std::expected<void, UniformWriteError> UniformWriter::set_array(const shader::FieldView& f,
                                                                const detail::ValueShape& elem_shape,
                                                                std::size_t count,
                                                                std::span<const std::byte> src) noexcept {
    const auto rel = validate_write_target(f);
    if (!rel) return std::unexpected(rel.error());

    if (f.is_vector() && elem_shape.kind == shader::TypeKind::Scalar) {
        const auto num = f.numeric();
        if (count != num.columns) {
            return std::unexpected(UniformWriteError::LengthMismatch{f.offset(), num.columns, count});
        }
        const detail::ValueShape vec_shape{shader::TypeKind::Vector, elem_shape.scalar, 1,
                                           static_cast<std::uint8_t>(count), elem_shape.host_bytes * count};
        auto res = pack_single_item(*rel, f.size(), f.kind(), num, vec_shape, src, dst_, f.offset());
        if (!res) return res;
    } else if (f.is_array()) {
        if (f.is_unbounded_array() || f.element_kind() == shader::TypeKind::Struct ||
            f.element_kind() == shader::TypeKind::Array) {
            return std::unexpected(UniformWriteError::UnsupportedFieldLayout{f.offset(), f.element_kind()});
        }
        if (count != f.array_count()) {
            return std::unexpected(UniformWriteError::LengthMismatch{f.offset(), f.array_count(), count});
        }
        const auto num          = f.numeric();
        const auto ekind        = f.element_kind();
        const auto esize        = f.element_size();
        const auto astride      = f.array_stride();
        const std::size_t hstep = elem_shape.host_bytes;
        for (std::size_t i = 0; i < count; ++i) {
            auto res = pack_single_item(*rel + i * astride, esize, ekind, num, elem_shape,
                                        src.subspan(i * hstep, hstep), dst_, f.offset());
            if (!res) return res;
        }
    } else {
        return std::unexpected(UniformWriteError::TypeMismatch{
            .field_offset     = f.offset(),
            .expected_kind    = f.kind(),
            .expected_numeric = f.numeric(),
            .actual_kind      = shader::TypeKind::Array,
            .actual_scalar    = elem_shape.scalar,
            .actual_rows      = elem_shape.rows,
            .actual_columns   = elem_shape.columns,
        });
    }

    mark_written(f);
    return {};
}

std::expected<void, UniformWriteError> UniformWriter::validate_complete() const noexcept {
    std::optional<UniformWriteError::UnsupportedFieldLayout> unsupported;
    if (first_unsupported_) {
        unsupported =
            UniformWriteError::UnsupportedFieldLayout{first_unsupported_->field_offset, first_unsupported_->field_kind};
    }
    return check_leaf_completeness(leaf_mask_, unsupported);
}

// ── ShaderArguments ───────────────────────────────────────────────────────────

std::expected<ShaderArguments, ShaderArgInitError> ShaderArguments::init_common(
    std::shared_ptr<const shader::ShaderInterface> interface,
    std::optional<std::uint32_t> target_set,
    std::vector<wgpu::BindGroupLayout> layouts,
    FallbackPipeline fallback_pipeline,
    std::span<const shader::EntryPointId> entries,
    std::span<const std::optional<BindGroupLayoutDescriptor>> layout_overrides) {
    if (!interface) return std::unexpected(ShaderArgInitError::MissingInterface{});

    const auto all_bindings = interface->bindings();
    std::vector<BindingSlot> slots;
    std::array<std::uint32_t, 3> workgroup{};
    const auto find_reflection = [&](shader::BindingId id) {
        return std::lower_bound(all_bindings.begin(), all_bindings.end(), id,
                                [](shader::BindingView bv, shader::BindingId key) { return bv.id() < key; });
    };
    const auto add_reflected = [&](shader::BindingView bv, std::uint32_t index) {
        slots.push_back({bv.id(), index, bv.category(), bv.texture_view_dimension()});
    };

    if (!entries.empty()) {
        for (std::size_t e = 0; e < entries.size(); ++e) {
            const auto ep_id = entries[e];
            if (ep_id.index >= interface->entry_count()) {
                return std::unexpected(ShaderArgInitError::EntryPointNotFound{});
            }
            const auto ep = (*interface)[ep_id];
            if (e == 0) workgroup = ep.workgroup_size();
            for (const auto bv : ep.active_bindings()) {
                if (target_set && bv.set() != *target_set) continue;
                if (bv.set() < layout_overrides.size() && layout_overrides[bv.set()]) continue;
                add_reflected(bv, static_cast<std::uint32_t>(find_reflection(bv.id()) - all_bindings.begin()));
            }
        }
    } else if (target_set) {
        for (std::uint32_t i = 0; i < all_bindings.size(); ++i) {
            const auto bv = all_bindings[i];
            if (bv.set() == *target_set) add_reflected(bv, i);
        }
    } else {
        return std::unexpected(ShaderArgInitError::EntryPointNotFound{});
    }

    // An explicit layout replaces the entire set. Reflection only supplies names and fields for matching slots.
    using shader::BindingCategory;
    for (std::uint32_t set = 0; set < layout_overrides.size(); ++set) {
        if ((target_set && set != *target_set) || !layout_overrides[set]) continue;
        for (const auto& entry : layout_overrides[set]->entries) {
            BindingSlot slot{.id = {set, entry.binding}, .category = layout_category(entry)};
            const auto it = find_reflection(slot.id);
            if (it != all_bindings.end() && (*it).id() == slot.id && (*it).category() == slot.category) {
                slot.reflection_slot = static_cast<std::uint32_t>(it - all_bindings.begin());
            }
            if (slot.category == BindingCategory::SampledTexture) slot.view_dimension = entry.texture.viewDimension;
            if (slot.category == BindingCategory::StorageTexture) slot.view_dimension = entry.storageTexture.viewDimension;
            if (slot.category == BindingCategory::Uniform) slot.min_uniform_size = entry.buffer.minBindingSize;
            slots.push_back(slot);
        }
    }
    std::ranges::sort(slots, {}, &BindingSlot::id);
    const auto duplicates = std::ranges::unique(slots, {}, &BindingSlot::id);
    slots.erase(duplicates.begin(), duplicates.end());
    for (const auto& slot : slots) {
        if (slot.category == BindingCategory::Unsupported) {
            return std::unexpected(ShaderArgInitError::UnsupportedBinding{slot.id});
        }
    }

    return ShaderArguments(std::move(interface), target_set, std::move(layouts), std::move(fallback_pipeline),
                           std::move(slots), workgroup);
}

std::expected<ShaderArguments, ShaderArgInitError> ShaderArguments::create(const ComputePipeline& pipeline) {
    const auto& iface = pipeline.shared_interface();
    if (!iface) return std::unexpected(ShaderArgInitError::MissingInterface{});
    const auto eid = pipeline.entry_id();
    if (!eid) return std::unexpected(ShaderArgInitError::EntryPointNotFound{wgpu::ShaderStage::eCompute});
    std::vector<wgpu::BindGroupLayout> layouts;
    FallbackPipeline fallback;
    extract_whole_pipeline_layouts(pipeline.bind_group_layouts(), pipeline.pipeline(), layouts, fallback);
    return init_common(iface, std::nullopt, std::move(layouts), std::move(fallback), std::span{&*eid, 1},
                       pipeline.descriptor_->layouts);
}

std::expected<ShaderArguments, ShaderArgInitError> ShaderArguments::create(const ComputePipeline& pipeline,
                                                                           std::string_view entry) {
    const auto& iface = pipeline.shared_interface();
    if (!iface) return std::unexpected(ShaderArgInitError::MissingInterface{});
    if (entry.empty()) return std::unexpected(ShaderArgInitError::EntryPointNotFound{wgpu::ShaderStage::eCompute});
    const auto found = iface->entry(entry);
    if (!found) return std::unexpected(ShaderArgInitError::EntryPointNotFound{wgpu::ShaderStage::eCompute});
    const auto eid = found->id();
    std::vector<wgpu::BindGroupLayout> layouts;
    FallbackPipeline fallback;
    extract_whole_pipeline_layouts(pipeline.bind_group_layouts(), pipeline.pipeline(), layouts, fallback);
    return init_common(iface, std::nullopt, std::move(layouts), std::move(fallback), std::span{&eid, 1},
                       pipeline.descriptor_->layouts);
}

std::expected<ShaderArguments, ShaderArgInitError> ShaderArguments::create(const RenderPipeline& pipeline) {
    const auto& iface = pipeline.shared_interface();
    if (!iface) return std::unexpected(ShaderArgInitError::MissingInterface{});
    const auto vs = pipeline.vertex_entry_id();
    if (!vs) return std::unexpected(ShaderArgInitError::EntryPointNotFound{wgpu::ShaderStage::eVertex});
    std::array<shader::EntryPointId, 2> eps{*vs, {}};
    std::size_t count = 1;
    if (const auto fs = pipeline.fragment_entry_id()) {
        eps[count++] = *fs;
    }
    std::vector<wgpu::BindGroupLayout> layouts;
    FallbackPipeline fallback;
    extract_whole_pipeline_layouts(pipeline.bind_group_layouts(), pipeline.pipeline(), layouts, fallback);
    return init_common(iface, std::nullopt, std::move(layouts), std::move(fallback),
                       std::span<const shader::EntryPointId>{eps.data(), count}, pipeline.descriptor_->layouts);
}

std::expected<ShaderArguments, ShaderArgInitError> ShaderArguments::create(const RenderPipeline& pipeline,
                                                                           std::string_view vertex,
                                                                           std::string_view fragment) {
    const auto& iface = pipeline.shared_interface();
    if (!iface) return std::unexpected(ShaderArgInitError::MissingInterface{});
    if (vertex.empty()) return std::unexpected(ShaderArgInitError::EntryPointNotFound{wgpu::ShaderStage::eVertex});
    const auto vs_found = iface->entry(vertex);
    if (!vs_found) return std::unexpected(ShaderArgInitError::EntryPointNotFound{wgpu::ShaderStage::eVertex});

    std::array<shader::EntryPointId, 2> eps{vs_found->id(), {}};
    std::size_t count = 1;
    if (!fragment.empty()) {
        const auto fs_found = iface->entry(fragment);
        if (!fs_found) return std::unexpected(ShaderArgInitError::EntryPointNotFound{wgpu::ShaderStage::eFragment});
        eps[count++] = fs_found->id();
    }
    std::vector<wgpu::BindGroupLayout> layouts;
    FallbackPipeline fallback;
    extract_whole_pipeline_layouts(pipeline.bind_group_layouts(), pipeline.pipeline(), layouts, fallback);
    return init_common(iface, std::nullopt, std::move(layouts), std::move(fallback),
                       std::span<const shader::EntryPointId>{eps.data(), count}, pipeline.descriptor_->layouts);
}

std::expected<ShaderArguments, ShaderArgInitError> ShaderArguments::create(const ComputePipeline& pipeline,
                                                                           std::uint32_t set) {
    const auto& iface = pipeline.shared_interface();
    if (!iface) return std::unexpected(ShaderArgInitError::MissingInterface{});
    const auto eid = pipeline.entry_id();
    if (!eid) return std::unexpected(ShaderArgInitError::EntryPointNotFound{wgpu::ShaderStage::eCompute});

    std::vector<wgpu::BindGroupLayout> single_layout;
    FallbackPipeline fallback;
    if (const auto res = extract_single_set_layout(pipeline.bind_group_layouts(), pipeline.pipeline(), set,
                                                   single_layout, fallback);
        !res) {
        return std::unexpected(res.error());
    }
    return init_common(iface, set, std::move(single_layout), std::move(fallback), std::span{&*eid, 1},
                       pipeline.descriptor_->layouts);
}

std::expected<ShaderArguments, ShaderArgInitError> ShaderArguments::create(const RenderPipeline& pipeline,
                                                                           std::uint32_t set) {
    const auto& iface = pipeline.shared_interface();
    if (!iface) return std::unexpected(ShaderArgInitError::MissingInterface{});
    const auto vs = pipeline.vertex_entry_id();
    if (!vs) return std::unexpected(ShaderArgInitError::EntryPointNotFound{wgpu::ShaderStage::eVertex});

    std::vector<wgpu::BindGroupLayout> single_layout;
    FallbackPipeline fallback;
    if (const auto res = extract_single_set_layout(pipeline.bind_group_layouts(), pipeline.pipeline(), set,
                                                   single_layout, fallback);
        !res) {
        return std::unexpected(res.error());
    }

    std::array<shader::EntryPointId, 2> eps{*vs, {}};
    std::size_t count = 1;
    if (const auto fs = pipeline.fragment_entry_id()) {
        eps[count++] = *fs;
    }
    return init_common(iface, set, std::move(single_layout), std::move(fallback),
                       std::span<const shader::EntryPointId>{eps.data(), count}, pipeline.descriptor_->layouts);
}

std::expected<ShaderArguments, ShaderArgInitError> ShaderArguments::create(
    std::shared_ptr<const shader::ShaderInterface> interface,
    wgpu::BindGroupLayout layout,
    std::uint32_t set,
    std::span<const shader::EntryPointId> active_entries) {
    if (!interface) return std::unexpected(ShaderArgInitError::MissingInterface{});
    if (!layout) return std::unexpected(ShaderArgInitError::MissingLayout{set});
    std::vector<wgpu::BindGroupLayout> single_layout;
    single_layout.push_back(std::move(layout));
    return init_common(std::move(interface), set, std::move(single_layout), FallbackPipeline{}, active_entries);
}

std::expected<std::size_t, ShaderArgLookupError> ShaderArguments::lookup_slot(Binding handle) const noexcept {
    if (handle.interface != interface_.get()) {
        return std::unexpected(ShaderArgLookupError::ForeignBinding{handle.id});
    }
    const auto it = std::ranges::lower_bound(slots_, handle.id, {}, &BindingSlot::id);
    if (it == slots_.end() || it->id != handle.id) {
        if (interface_->binding(handle.id)) {
            return std::unexpected(ShaderArgLookupError::BindingNotActive{handle.id});
        }
        return std::unexpected(ShaderArgLookupError::BindingNotFound{handle.id});
    }
    return static_cast<std::size_t>(it - slots_.begin());
}

std::optional<shader::BindingView> ShaderArguments::reflection(const BindingSlot& slot) const noexcept {
    if (!slot.reflection_slot) return std::nullopt;
    return interface_->bindings()[*slot.reflection_slot];
}

wgpu::BindGroupLayout ShaderArguments::layout_for_set(std::uint32_t set) const noexcept {
    if (target_set_) {
        if (set == *target_set_ && !layouts_.empty() && layouts_[0]) return layouts_[0];
    } else if (set < layouts_.size() && layouts_[set]) {
        return layouts_[set];
    }
    return std::visit(
        [set](const auto& pipe) -> wgpu::BindGroupLayout {
            if constexpr (std::same_as<std::decay_t<decltype(pipe)>, std::monostate>) {
                return {};
            } else {
                return pipe.getBindGroupLayout(set);
            }
        },
        fallback_pipeline_);
}

std::expected<ShaderArguments::Binding, ShaderArgLookupError> ShaderArguments::binding(
    std::string_view name) const noexcept {
    for (const auto& slot : slots_) {
        if (auto bv = reflection(slot); bv && bv->name() == name) return Binding{interface_.get(), slot.id};
    }
    if (auto found = interface_->binding(name)) {
        return std::unexpected(ShaderArgLookupError::BindingNotActive{found->id()});
    }
    return std::unexpected(ShaderArgLookupError::BindingNotFound{std::nullopt});
}

std::expected<ShaderArguments::Binding, ShaderArgLookupError> ShaderArguments::binding(
    shader::BindingId id) const noexcept {
    Binding handle{interface_.get(), id};
    if (const auto idx = lookup_slot(handle); !idx) return std::unexpected(idx.error());
    return handle;
}

std::expected<ShaderArguments::Binding, ShaderArgLookupError> ShaderArguments::binding(
    std::uint32_t set, std::uint32_t index) const noexcept {
    return binding(shader::BindingId{set, index});
}

std::expected<ShaderArguments::Binding, ShaderArgLookupError> ShaderArguments::binding(
    shader::BindingView view) const noexcept {
    const auto idx = lookup_slot(Binding{interface_.get(), view.id()});
    if (!idx) return std::unexpected(idx.error());
    if (reflection(slots_[*idx]) != view) {
        return std::unexpected(ShaderArgLookupError::ForeignBinding{view.id()});
    }
    return Binding{interface_.get(), view.id()};
}

std::expected<ShaderArguments::Field, ShaderArgLookupError> ShaderArguments::field(
    Binding b, std::string_view path) const noexcept {
    const auto idx = lookup_slot(b);
    if (!idx) return std::unexpected(idx.error());
    const auto& slot = slots_[*idx];
    if (slot.category != shader::BindingCategory::Uniform) {
        return std::unexpected(ShaderArgLookupError::NotUniformBinding{b.id});
    }
    const auto bv = reflection(slot);
    const auto fv = bv ? bv->field(path) : std::nullopt;
    if (!fv) return std::unexpected(ShaderArgLookupError::FieldNotFound{b.id});
    return Field{b, *fv};
}

std::expected<ShaderArguments::Field, ShaderArgLookupError> ShaderArguments::field(
    std::string_view binding_name, std::string_view path) const noexcept {
    const auto b = binding(binding_name);
    if (!b) return std::unexpected(b.error());
    return field(*b, path);
}

std::expected<UniformWriter, ShaderArgumentError> ShaderArguments::prepare_uniform_staging(std::size_t index) {
    const auto& slot = slots_[index];
    if (slot.category != shader::BindingCategory::Uniform) {
        return std::unexpected(ShaderArgumentError{ShaderArgLookupError::NotUniformBinding{slot.id}});
    }
    const auto bv = reflection(slot);
    if (!bv) return std::unexpected(ShaderArgumentError{ShaderArgLookupError::FieldNotFound{slot.id}});
    if (auto* staging = std::get_if<UniformStaging>(&values_[index])) {
        const auto st = bv->as_struct();
        std::optional<UniformWriter::UnsupportedLeaf> unsup;
        if (staging->unsupported) {
            unsup = UniformWriter::UnsupportedLeaf{staging->unsupported->field_offset, staging->unsupported->field_kind};
        }
        return UniformWriter(*st, std::span<std::byte>(staging->bytes).first(st->size()), staging->leaf_mask, unsup);
    }
    if (!std::holds_alternative<std::monostate>(values_[index])) {
        return std::unexpected(
            ShaderArgumentError::UniformError{slot.id, UniformWriteError::WholeBufferAlreadyBound{}});
    }
    const auto st = bv->as_struct();
    if (!st) {
        return std::unexpected(
            ShaderArgumentError::UniformError{slot.id, UniformWriteError::UnsupportedFieldLayout{0, bv->type_kind()}});
    }

    const auto required = std::max<std::size_t>({st->size(), bv->size(), slot.min_uniform_size});
    const auto alloc_bytes = (required + 3u) & ~std::size_t{3};
    UniformStaging staging{
        .bytes     = std::vector<std::byte>(alloc_bytes, std::byte{0}),
        .leaf_mask = std::vector<std::uint8_t>(st->size(), std::uint8_t{0}),
    };
    auto writer_exp = *UniformWriter::create(*st, std::span<std::byte>(staging.bytes).first(st->size()), staging.leaf_mask);
    if (writer_exp.first_unsupported_) {
        staging.unsupported = UniformWriteError::UnsupportedFieldLayout{
            writer_exp.first_unsupported_->field_offset,
            writer_exp.first_unsupported_->field_kind,
        };
    }
    const auto unsup    = writer_exp.first_unsupported_;
    values_[index] = std::move(staging);
    auto& stored   = std::get<UniformStaging>(values_[index]);
    return UniformWriter(*st, std::span<std::byte>(stored.bytes).first(st->size()), stored.leaf_mask, unsup);
}

std::expected<void, ShaderArgumentError> ShaderArguments::assign_resource(
    Binding b, bool non_null, ResourceBindError::ExpectedCategory expected, Value value) {
    if (!non_null) {
        return std::unexpected(ShaderArgumentError::ResourceError{b.id, ResourceBindError::NullResource{}});
    }
    const auto idx = lookup_slot(b);
    if (!idx) return std::unexpected(ShaderArgumentError{idx.error()});
    using shader::BindingCategory;
    const auto category = slots_[*idx].category;
    bool match    = false;
    switch (expected) {
        case ResourceBindError::ExpectedCategory::UniformBuffer:
            match = category == BindingCategory::Uniform;
            break;
        case ResourceBindError::ExpectedCategory::StorageBuffer:
            match = category == BindingCategory::StorageBuffer;
            break;
        case ResourceBindError::ExpectedCategory::Texture:
            match = category == BindingCategory::SampledTexture || category == BindingCategory::StorageTexture;
            break;
        case ResourceBindError::ExpectedCategory::Sampler:
            match = category == BindingCategory::Sampler;
            break;
    }
    if (!match) {
        return std::unexpected(ShaderArgumentError::ResourceError{
            b.id, ResourceBindError::CategoryMismatch{expected, category}});
    }
    if (!std::holds_alternative<std::monostate>(values_[*idx])) {
        return std::unexpected(ShaderArgumentError::ResourceError{b.id, ResourceBindError::DuplicateBinding{}});
    }
    values_[*idx] = std::move(value);
    return {};
}

std::expected<void, ShaderArgumentError> ShaderArguments::set_value(const Field& f,
                                                                    const detail::ValueShape& shape,
                                                                    std::span<const std::byte> src) {
    const auto idx = lookup_slot(f.binding);
    if (!idx) return std::unexpected(ShaderArgumentError{idx.error()});
    auto writer = prepare_uniform_staging(*idx);
    if (!writer) return std::unexpected(writer.error());
    auto res = writer->set_value(f.view, shape, src);
    if (!res) return std::unexpected(ShaderArgumentError::UniformError{f.binding.id, res.error()});
    return {};
}

std::expected<void, ShaderArgumentError> ShaderArguments::set_array(const Field& f,
                                                                    const detail::ValueShape& elem_shape,
                                                                    std::size_t count,
                                                                    std::span<const std::byte> src) {
    const auto idx = lookup_slot(f.binding);
    if (!idx) return std::unexpected(ShaderArgumentError{idx.error()});
    auto writer = prepare_uniform_staging(*idx);
    if (!writer) return std::unexpected(writer.error());
    auto res = writer->set_array(f.view, elem_shape, count, src);
    if (!res) return std::unexpected(ShaderArgumentError::UniformError{f.binding.id, res.error()});
    return {};
}

std::expected<void, ShaderArgumentError> ShaderArguments::uniform(Binding b, BufferBinding buf) {
    const bool valid = static_cast<bool>(buf.buffer);
    return assign_resource(b, valid, ResourceBindError::ExpectedCategory::UniformBuffer, Value{std::move(buf)});
}

std::expected<void, ShaderArgumentError> ShaderArguments::storage_buffer(Binding b, BufferBinding buf) {
    const bool valid = static_cast<bool>(buf.buffer);
    return assign_resource(b, valid, ResourceBindError::ExpectedCategory::StorageBuffer, Value{std::move(buf)});
}

std::expected<void, ShaderArgumentError> ShaderArguments::texture(Binding b, wgpu::TextureView view) {
    const bool valid = static_cast<bool>(view);
    return assign_resource(b, valid, ResourceBindError::ExpectedCategory::Texture,
                           Value{TextureBinding{std::move(view)}});
}

std::expected<void, ShaderArgumentError> ShaderArguments::texture(Binding b,
                                                                  wgpu::Texture tex,
                                                                  wgpu::TextureViewDescriptor view) {
    const bool valid = static_cast<bool>(tex);
    return assign_resource(b, valid, ResourceBindError::ExpectedCategory::Texture,
                           Value{TextureBinding{std::pair{std::move(tex), std::move(view)}}});
}

std::expected<void, ShaderArgumentError> ShaderArguments::sampler(Binding b, wgpu::Sampler sampler) {
    const bool valid = static_cast<bool>(sampler);
    return assign_resource(b, valid, ResourceBindError::ExpectedCategory::Sampler, Value{std::move(sampler)});
}

std::expected<wgpu::BindGroup, ShaderArgBuildError> ShaderArguments::build_set_impl(std::uint32_t set,
                                                                                    const wgpu::Device& device,
                                                                                    void* upload_ctx,
                                                                                    UploadThunk upload_thunk) const {
    const auto layout = layout_for_set(set);
    if (!layout) {
        return std::unexpected(ShaderArgBuildError::LayoutUnavailable{set});
    }

    const auto begin_it = std::ranges::lower_bound(slots_, shader::BindingId{set, 0}, {}, &BindingSlot::id);
    const std::size_t begin_idx = static_cast<std::size_t>(begin_it - slots_.begin());
    std::size_t end_idx         = begin_idx;
    while (end_idx < slots_.size() && slots_[end_idx].id.set == set) {
        ++end_idx;
    }

    std::vector<wgpu::BindGroupEntry> entries;
    std::vector<wgpu::TextureView> created_views;
    std::vector<wgpu::Buffer> created_buffers;
    entries.reserve(end_idx - begin_idx);

    for (std::size_t i = begin_idx; i < end_idx; ++i) {
        const auto& slot = slots_[i];
        if (std::holds_alternative<std::monostate>(values_[i])) {
            return std::unexpected(ShaderArgBuildError::MissingBinding{slot.id});
        }

        wgpu::BindGroupEntry entry;
        entry.setBinding(slot.id.index);

        auto bind_buffer = [&](const BufferBinding& buf) {
            const std::uint64_t total = buf.buffer.getSize();
            const std::uint64_t size =
                (buf.size == WGPU_WHOLE_SIZE && buf.offset <= total) ? (total - buf.offset) : buf.size;
            entry.setBuffer(buf.buffer).setOffset(buf.offset).setSize(size);
        };

        if (const auto* staging = std::get_if<UniformStaging>(&values_[i])) {
            std::optional<UniformWriteError::UnsupportedFieldLayout> unsup;
            if (staging->unsupported) unsup = *staging->unsupported;
            if (const auto complete = check_leaf_completeness(staging->leaf_mask, unsup); !complete) {
                return std::unexpected(ShaderArgBuildError::IncompleteUniform{slot.id, complete.error()});
            }
            const auto uploaded = upload_thunk ? upload_thunk(upload_ctx, slot.id, staging->bytes)
                                               : upload_mapped_uniform(device, staging->bytes);
            if (!uploaded || !uploaded->buffer) {
                return std::unexpected(ShaderArgBuildError::UniformUploadFailed{slot.id});
            }
            if (!upload_thunk) created_buffers.push_back(uploaded->buffer);
            bind_buffer(*uploaded);
        } else if (const auto* buf = std::get_if<BufferBinding>(&values_[i])) {
            bind_buffer(*buf);
        } else if (const auto* tex = std::get_if<TextureBinding>(&values_[i])) {
            if (const auto* view = std::get_if<wgpu::TextureView>(tex)) {
                entry.setTextureView(*view);
            } else {
                const auto& [native_tex, raw_desc] = std::get<std::pair<wgpu::Texture, wgpu::TextureViewDescriptor>>(*tex);
                auto desc                          = raw_desc;
                if (desc.dimension == wgpu::TextureViewDimension::eUndefined &&
                    slot.view_dimension != wgpu::TextureViewDimension::eUndefined) {
                    desc.setDimension(slot.view_dimension);
                }
                auto created = native_tex.createView(desc);
                if (!created) {
                    return std::unexpected(ShaderArgBuildError::TextureViewCreationFailed{slot.id});
                }
                created_views.push_back(std::move(created));
                entry.setTextureView(created_views.back());
            }
        } else if (const auto* samp = std::get_if<wgpu::Sampler>(&values_[i])) {
            entry.setSampler(*samp);
        }
        entries.push_back(std::move(entry));
    }

    if (!device) {
        return std::unexpected(ShaderArgBuildError::BindGroupCreationFailed{set});
    }
    auto group = device.createBindGroup(wgpu::BindGroupDescriptor{}.setLayout(layout).setEntries(entries));
    if (!group) {
        return std::unexpected(ShaderArgBuildError::BindGroupCreationFailed{set});
    }
    return group;
}

std::expected<std::vector<ShaderArguments::Group>, ShaderArgBuildError> ShaderArguments::build_impl(
    const wgpu::Device& device, void* upload_ctx, UploadThunk upload_thunk) const {
    std::vector<Group> prepared;
    if (target_set_) {
        auto group = build_set_impl(*target_set_, device, upload_ctx, upload_thunk);
        if (!group) return std::unexpected(group.error());
        prepared.push_back(Group{*target_set_, std::move(*group)});
        return prepared;
    }

    std::optional<std::uint32_t> current_set;
    for (const auto& slot : slots_) {
        if (current_set && *current_set == slot.id.set) continue;
        current_set = slot.id.set;
        auto group  = build_set_impl(*current_set, device, upload_ctx, upload_thunk);
        if (!group) return std::unexpected(group.error());
        prepared.push_back(Group{*current_set, std::move(*group)});
    }
    return prepared;
}

std::expected<std::vector<ShaderArguments::Group>, ShaderArgBuildError> ShaderArguments::build(
    const wgpu::Device& device) const {
    return build_impl(device, nullptr, nullptr);
}

std::expected<wgpu::BindGroup, ShaderArgBuildError> ShaderArguments::build_group(const wgpu::Device& device) const {
    if (!target_set_) return std::unexpected(ShaderArgBuildError::NotSingleSetMode{});
    return build_set_impl(*target_set_, device, nullptr, nullptr);
}

std::expected<wgpu::BindGroup, ShaderArgBuildError> ShaderArguments::build_group(std::uint32_t set,
                                                                                 const wgpu::Device& device) const {
    if (target_set_ && set != *target_set_) {
        return std::unexpected(ShaderArgBuildError::SetMismatch{set, *target_set_});
    }
    return build_set_impl(set, device, nullptr, nullptr);
}

}  // namespace epix::render
