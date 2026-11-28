#pragma once

#ifndef EPIX_CXX_MODULE
#include <glm/glm.hpp>

#include <array>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>
#endif
#include <epix/render/pipeline.hpp>

namespace epix::render {

/** @brief Native WebGPU buffer slice bound to a shader descriptor slot. */
EPIX_EXPORT struct BufferBinding {
    wgpu::Buffer buffer;
    std::uint64_t offset = 0;
    std::uint64_t size   = WGPU_WHOLE_SIZE;
};

namespace detail {
template <typename T>
consteval shader::ScalarType mapped_scalar() noexcept {
    using S = shader::ScalarType;
    using U = std::remove_cv_t<T>;
    if constexpr (std::same_as<U, float>) return S::Float32;
    else if constexpr (std::same_as<U, double>) return S::Float64;
    else if constexpr (std::same_as<U, std::int32_t>) return S::Int32;
    else if constexpr (std::same_as<U, std::uint32_t>) return S::UInt32;
    else if constexpr (std::same_as<U, std::int16_t>) return S::Int16;
    else if constexpr (std::same_as<U, std::uint16_t>) return S::UInt16;
    else if constexpr (std::same_as<U, std::int8_t>) return S::Int8;
    else if constexpr (std::same_as<U, std::uint8_t>) return S::UInt8;
    else if constexpr (std::same_as<U, std::int64_t>) return S::Int64;
    else if constexpr (std::same_as<U, std::uint64_t>) return S::UInt64;
    else if constexpr (std::same_as<U, bool>) return S::Bool;
    else return S::None;
}

struct ValueShape {
    shader::TypeKind kind     = shader::TypeKind::None;
    shader::ScalarType scalar = shader::ScalarType::None;
    std::uint8_t rows         = 0;
    std::uint8_t columns      = 0;
    std::size_t host_bytes    = 0;
};

template <typename T>
struct is_expected_buffer : std::false_type {};

template <typename E>
struct is_expected_buffer<std::expected<BufferBinding, E>> : std::true_type {};

}  // namespace detail

/** @brief Pure declarative metadata describing how a host C++/GLM type maps to a reflected shader type. */
EPIX_EXPORT template <typename T>
struct ShaderValueTraits {
    static constexpr bool is_supported = false;
};

template <typename T>
    requires(detail::mapped_scalar<T>() != shader::ScalarType::None)
struct ShaderValueTraits<T> {
    static constexpr bool is_supported         = true;
    static constexpr shader::TypeKind kind     = shader::TypeKind::Scalar;
    static constexpr shader::ScalarType scalar = detail::mapped_scalar<T>();
    static constexpr std::uint8_t rows         = 1;
    static constexpr std::uint8_t columns      = 1;
};

template <glm::length_t L, typename T, glm::qualifier Q>
    requires(detail::mapped_scalar<T>() != shader::ScalarType::None)
struct ShaderValueTraits<glm::vec<L, T, Q>> {
    static constexpr bool is_supported         = true;
    static constexpr shader::TypeKind kind     = shader::TypeKind::Vector;
    static constexpr shader::ScalarType scalar = detail::mapped_scalar<T>();
    static constexpr std::uint8_t rows         = 1;
    static constexpr std::uint8_t columns      = static_cast<std::uint8_t>(L);
};

template <glm::length_t C, glm::length_t R, typename T, glm::qualifier Q>
    requires(detail::mapped_scalar<T>() != shader::ScalarType::None && !std::same_as<std::remove_cv_t<T>, bool>)
struct ShaderValueTraits<glm::mat<C, R, T, Q>> {
    static constexpr bool is_supported         = true;
    static constexpr shader::TypeKind kind     = shader::TypeKind::Matrix;
    static constexpr shader::ScalarType scalar = detail::mapped_scalar<T>();
    static constexpr std::uint8_t rows         = static_cast<std::uint8_t>(R);
    static constexpr std::uint8_t columns      = static_cast<std::uint8_t>(C);
};

EPIX_EXPORT template <typename T>
concept ShaderValueType = ShaderValueTraits<std::remove_cvref_t<T>>::is_supported;

/** @brief Errors reported when initializing `ShaderArguments` or `UniformWriter`. */
EPIX_EXPORT struct ShaderArgInitError {
    struct MissingInterface {
        friend constexpr bool operator==(const MissingInterface&, const MissingInterface&) noexcept = default;
    };
    struct MissingLayout {
        std::uint32_t set                                                                 = 0;
        friend constexpr bool operator==(const MissingLayout&, const MissingLayout&) noexcept = default;
    };
    struct EntryPointNotFound {
        wgpu::ShaderStage stage = wgpu::ShaderStage::eNone;
        friend constexpr bool operator==(const EntryPointNotFound&, const EntryPointNotFound&) noexcept = default;
    };
    struct SetOutOfRange {
        std::uint32_t set            = 0;
        std::uint32_t available_sets = 0;
        friend constexpr bool operator==(const SetOutOfRange&, const SetOutOfRange&) noexcept = default;
    };
    struct UnsupportedBinding {
        shader::BindingId binding{};
        friend constexpr bool operator==(const UnsupportedBinding&, const UnsupportedBinding&) noexcept = default;
    };
    struct BufferTooSmall {
        std::size_t required_bytes = 0;
        std::size_t provided_bytes = 0;
        friend constexpr bool operator==(const BufferTooSmall&, const BufferTooSmall&) noexcept = default;
    };

    using Kind = std::variant<MissingInterface, MissingLayout, EntryPointNotFound, SetOutOfRange, UnsupportedBinding,
                              BufferTooSmall>;
    Kind kind;

    constexpr ShaderArgInitError(MissingInterface v) noexcept : kind(v) {}
    constexpr ShaderArgInitError(MissingLayout v) noexcept : kind(v) {}
    constexpr ShaderArgInitError(EntryPointNotFound v) noexcept : kind(v) {}
    constexpr ShaderArgInitError(SetOutOfRange v) noexcept : kind(v) {}
    constexpr ShaderArgInitError(UnsupportedBinding v) noexcept : kind(v) {}
    constexpr ShaderArgInitError(BufferTooSmall v) noexcept : kind(v) {}

    template <typename T>
    [[nodiscard]] constexpr bool is() const noexcept {
        return std::holds_alternative<T>(kind);
    }
    template <typename T>
    [[nodiscard]] constexpr const T* get_if() const noexcept {
        return std::get_if<T>(&kind);
    }
    friend constexpr bool operator==(const ShaderArgInitError&, const ShaderArgInitError&) noexcept = default;
};

/** @brief Errors reported when resolving bindings or uniform fields. */
EPIX_EXPORT struct ShaderArgLookupError {
    struct BindingNotFound {
        std::optional<shader::BindingId> id{};
        friend constexpr bool operator==(const BindingNotFound&, const BindingNotFound&) noexcept = default;
    };
    struct BindingNotActive {
        shader::BindingId binding{};
        friend constexpr bool operator==(const BindingNotActive&, const BindingNotActive&) noexcept = default;
    };
    struct ForeignBinding {
        shader::BindingId binding{};
        friend constexpr bool operator==(const ForeignBinding&, const ForeignBinding&) noexcept = default;
    };
    struct NotUniformBinding {
        shader::BindingId binding{};
        friend constexpr bool operator==(const NotUniformBinding&, const NotUniformBinding&) noexcept = default;
    };
    struct FieldNotFound {
        std::optional<shader::BindingId> binding{};
        friend constexpr bool operator==(const FieldNotFound&, const FieldNotFound&) noexcept = default;
    };

    using Kind = std::variant<BindingNotFound, BindingNotActive, ForeignBinding, NotUniformBinding, FieldNotFound>;
    Kind kind;

    constexpr ShaderArgLookupError(BindingNotFound v) noexcept : kind(v) {}
    constexpr ShaderArgLookupError(BindingNotActive v) noexcept : kind(v) {}
    constexpr ShaderArgLookupError(ForeignBinding v) noexcept : kind(v) {}
    constexpr ShaderArgLookupError(NotUniformBinding v) noexcept : kind(v) {}
    constexpr ShaderArgLookupError(FieldNotFound v) noexcept : kind(v) {}

    template <typename T>
    [[nodiscard]] constexpr bool is() const noexcept {
        return std::holds_alternative<T>(kind);
    }
    template <typename T>
    [[nodiscard]] constexpr const T* get_if() const noexcept {
        return std::get_if<T>(&kind);
    }
    friend constexpr bool operator==(const ShaderArgLookupError&, const ShaderArgLookupError&) noexcept = default;
};

/** @brief Errors reported when packing scalar, vector, matrix, or array values into uniform bytes. */
EPIX_EXPORT struct UniformWriteError {
    struct ForeignField {
        std::size_t field_offset = 0;
        friend constexpr bool operator==(const ForeignField&, const ForeignField&) noexcept = default;
    };
    struct WholeBufferAlreadyBound {
        friend constexpr bool operator==(const WholeBufferAlreadyBound&, const WholeBufferAlreadyBound&) noexcept = default;
    };
    struct DuplicateFieldWrite {
        std::size_t byte_offset = 0;
        friend constexpr bool operator==(const DuplicateFieldWrite&, const DuplicateFieldWrite&) noexcept = default;
    };
    struct UnsupportedFieldLayout {
        std::size_t field_offset  = 0;
        shader::TypeKind field_kind = shader::TypeKind::None;
        friend constexpr bool operator==(const UnsupportedFieldLayout&, const UnsupportedFieldLayout&) noexcept = default;
    };
    struct TypeMismatch {
        std::size_t field_offset = 0;
        shader::TypeKind expected_kind = shader::TypeKind::None;
        shader::NumericLayout expected_numeric{};
        shader::TypeKind actual_kind    = shader::TypeKind::None;
        shader::ScalarType actual_scalar = shader::ScalarType::None;
        std::uint8_t actual_rows        = 0;
        std::uint8_t actual_columns     = 0;
        friend constexpr bool operator==(const TypeMismatch&, const TypeMismatch&) noexcept = default;
    };
    struct LengthMismatch {
        std::size_t field_offset   = 0;
        std::size_t expected_count = 0;
        std::size_t actual_count   = 0;
        friend constexpr bool operator==(const LengthMismatch&, const LengthMismatch&) noexcept = default;
    };
    struct IncompleteWrite {
        std::size_t first_unassigned_byte = 0;
        friend constexpr bool operator==(const IncompleteWrite&, const IncompleteWrite&) noexcept = default;
    };

    using Kind = std::variant<ForeignField, WholeBufferAlreadyBound, DuplicateFieldWrite, UnsupportedFieldLayout,
                              TypeMismatch, LengthMismatch, IncompleteWrite>;
    Kind kind;

    constexpr UniformWriteError(ForeignField v) noexcept : kind(v) {}
    constexpr UniformWriteError(WholeBufferAlreadyBound v) noexcept : kind(v) {}
    constexpr UniformWriteError(DuplicateFieldWrite v) noexcept : kind(v) {}
    constexpr UniformWriteError(UnsupportedFieldLayout v) noexcept : kind(v) {}
    constexpr UniformWriteError(TypeMismatch v) noexcept : kind(v) {}
    constexpr UniformWriteError(LengthMismatch v) noexcept : kind(v) {}
    constexpr UniformWriteError(IncompleteWrite v) noexcept : kind(v) {}

    template <typename T>
    [[nodiscard]] constexpr bool is() const noexcept {
        return std::holds_alternative<T>(kind);
    }
    template <typename T>
    [[nodiscard]] constexpr const T* get_if() const noexcept {
        return std::get_if<T>(&kind);
    }
    friend constexpr bool operator==(const UniformWriteError&, const UniformWriteError&) noexcept = default;
};

/** @brief Errors reported when assigning native GPU resources to descriptor slots. */
EPIX_EXPORT struct ResourceBindError {
    enum class ExpectedCategory : std::uint8_t {
        UniformBuffer,
        StorageBuffer,
        Texture,
        Sampler,
    };

    struct NullResource {
        friend constexpr bool operator==(const NullResource&, const NullResource&) noexcept = default;
    };
    struct DuplicateBinding {
        friend constexpr bool operator==(const DuplicateBinding&, const DuplicateBinding&) noexcept = default;
    };
    struct CategoryMismatch {
        ExpectedCategory expected{};
        shader::BindingCategory actual = shader::BindingCategory::Unsupported;
        friend constexpr bool operator==(const CategoryMismatch&, const CategoryMismatch&) noexcept = default;
    };

    using Kind = std::variant<NullResource, DuplicateBinding, CategoryMismatch>;
    Kind kind;

    constexpr ResourceBindError(NullResource v) noexcept : kind(v) {}
    constexpr ResourceBindError(DuplicateBinding v) noexcept : kind(v) {}
    constexpr ResourceBindError(CategoryMismatch v) noexcept : kind(v) {}

    template <typename T>
    [[nodiscard]] constexpr bool is() const noexcept {
        return std::holds_alternative<T>(kind);
    }
    template <typename T>
    [[nodiscard]] constexpr const T* get_if() const noexcept {
        return std::get_if<T>(&kind);
    }
    friend constexpr bool operator==(const ResourceBindError&, const ResourceBindError&) noexcept = default;
};

/** @brief Errors reported while materializing `wgpu::BindGroup` objects. */
EPIX_EXPORT struct ShaderArgBuildError {
    struct NotSingleSetMode {
        friend constexpr bool operator==(const NotSingleSetMode&, const NotSingleSetMode&) noexcept = default;
    };
    struct SetMismatch {
        std::uint32_t requested_set = 0;
        std::uint32_t target_set    = 0;
        friend constexpr bool operator==(const SetMismatch&, const SetMismatch&) noexcept = default;
    };
    struct LayoutUnavailable {
        std::uint32_t set = 0;
        friend constexpr bool operator==(const LayoutUnavailable&, const LayoutUnavailable&) noexcept = default;
    };
    struct MissingBinding {
        shader::BindingId binding{};
        friend constexpr bool operator==(const MissingBinding&, const MissingBinding&) noexcept = default;
    };
    struct IncompleteUniform {
        shader::BindingId binding{};
        UniformWriteError cause;
        friend constexpr bool operator==(const IncompleteUniform&, const IncompleteUniform&) noexcept = default;
    };
    struct UniformUploadFailed {
        shader::BindingId binding{};
        friend constexpr bool operator==(const UniformUploadFailed&, const UniformUploadFailed&) noexcept = default;
    };
    struct TextureViewCreationFailed {
        shader::BindingId binding{};
        friend constexpr bool operator==(const TextureViewCreationFailed&,
                                         const TextureViewCreationFailed&) noexcept = default;
    };
    struct BindGroupCreationFailed {
        std::uint32_t set = 0;
        friend constexpr bool operator==(const BindGroupCreationFailed&, const BindGroupCreationFailed&) noexcept = default;
    };

    using Kind = std::variant<NotSingleSetMode, SetMismatch, LayoutUnavailable, MissingBinding, IncompleteUniform,
                              UniformUploadFailed, TextureViewCreationFailed, BindGroupCreationFailed>;
    Kind kind;

    constexpr ShaderArgBuildError(NotSingleSetMode v) noexcept : kind(v) {}
    constexpr ShaderArgBuildError(SetMismatch v) noexcept : kind(v) {}
    constexpr ShaderArgBuildError(LayoutUnavailable v) noexcept : kind(v) {}
    constexpr ShaderArgBuildError(MissingBinding v) noexcept : kind(v) {}
    constexpr ShaderArgBuildError(IncompleteUniform v) noexcept : kind(v) {}
    constexpr ShaderArgBuildError(UniformUploadFailed v) noexcept : kind(v) {}
    constexpr ShaderArgBuildError(TextureViewCreationFailed v) noexcept : kind(v) {}
    constexpr ShaderArgBuildError(BindGroupCreationFailed v) noexcept : kind(v) {}

    template <typename T>
    [[nodiscard]] constexpr bool is() const noexcept {
        return std::holds_alternative<T>(kind);
    }
    template <typename T>
    [[nodiscard]] constexpr const T* get_if() const noexcept {
        return std::get_if<T>(&kind);
    }
    friend constexpr bool operator==(const ShaderArgBuildError&, const ShaderArgBuildError&) noexcept = default;
};

/** @brief Root tree-structured error returned by `ShaderArguments` operations. */
EPIX_EXPORT struct ShaderArgumentError {
    struct UniformError {
        shader::BindingId binding{};
        UniformWriteError cause;
        friend constexpr bool operator==(const UniformError&, const UniformError&) noexcept = default;
    };
    struct ResourceError {
        shader::BindingId binding{};
        ResourceBindError cause;
        friend constexpr bool operator==(const ResourceError&, const ResourceError&) noexcept = default;
    };

    using Kind = std::variant<ShaderArgInitError, ShaderArgLookupError, UniformError, ResourceError, ShaderArgBuildError>;
    Kind kind;

    constexpr ShaderArgumentError(ShaderArgInitError v) noexcept : kind(v) {}
    constexpr ShaderArgumentError(ShaderArgLookupError v) noexcept : kind(v) {}
    constexpr ShaderArgumentError(UniformError v) noexcept : kind(v) {}
    constexpr ShaderArgumentError(ResourceError v) noexcept : kind(v) {}
    constexpr ShaderArgumentError(ShaderArgBuildError v) noexcept : kind(v) {}

    template <typename T>
    [[nodiscard]] constexpr bool is() const noexcept {
        return std::holds_alternative<T>(kind);
    }
    template <typename T>
    [[nodiscard]] constexpr const T* get_if() const noexcept {
        return std::get_if<T>(&kind);
    }
    friend constexpr bool operator==(const ShaderArgumentError&, const ShaderArgumentError&) noexcept = default;
};

namespace detail {
template <typename R>
inline constexpr bool is_uniform_upload_result_v =
    std::same_as<R, BufferBinding> || std::same_as<R, std::optional<BufferBinding>> || is_expected_buffer<R>::value;
}  // namespace detail

template <typename Fn>
concept UniformUploadCallback = std::invocable<Fn&, shader::BindingId, std::span<const std::byte>> &&
    detail::is_uniform_upload_result_v<std::remove_cvref_t<std::invoke_result_t<Fn&, shader::BindingId, std::span<const std::byte>>>>;

/** @brief Allocation-free writer that packs C++/GLM values into a caller-supplied reflected uniform byte span. */
EPIX_EXPORT class EPIX_API UniformWriter {
   public:
    /** @brief Create a writer for a reflected struct layout targeting `dst` (optionally tracking written leaf bytes in
     * `leaf_mask`). When `leaf_mask` is non-empty, both `dst` and `leaf_mask` are initialized for completeness
     * tracking; when `leaf_mask` is empty, `dst` is left untouched to support partial/repeated in-place updates. */
    static std::expected<UniformWriter, ShaderArgInitError> create(
        shader::StructView layout, std::span<std::byte> dst, std::span<std::uint8_t> leaf_mask = {}) noexcept;

    /** @brief Create a writer for a uniform binding's struct layout targeting `dst`. */
    static std::expected<UniformWriter, ShaderArgInitError> create(
        shader::BindingView uniform_binding,
        std::span<std::byte> dst,
        std::span<std::uint8_t> leaf_mask = {}) noexcept;

    [[nodiscard]] shader::StructView layout() const noexcept { return layout_; }
    [[nodiscard]] std::size_t byte_size() const noexcept { return layout_.size(); }
    [[nodiscard]] std::span<std::byte> bytes() const noexcept { return dst_; }

    /** @brief Resolve a reflected field path inside this uniform layout. */
    [[nodiscard]] std::expected<shader::FieldView, ShaderArgLookupError> field(std::string_view path) const noexcept;

    /** @brief Write a scalar, vector, or matrix value into `f`. */
    template <ShaderValueType T>
    std::expected<void, UniformWriteError> set(shader::FieldView f, const T& value) noexcept {
        using Traits = ShaderValueTraits<std::remove_cvref_t<T>>;
        return set_value(f, detail::ValueShape{Traits::kind, Traits::scalar, Traits::rows, Traits::columns, sizeof(T)},
                         std::as_bytes(std::span<const T, 1>(&value, 1)));
    }
    /** @brief Write a fixed std::array into a vector or array field `f`. */
    template <ShaderValueType E, std::size_t N>
    std::expected<void, UniformWriteError> set(shader::FieldView f, const std::array<E, N>& values) noexcept {
        return set(f, std::span<const E>(values));
    }
    /** @brief Write a span of scalars, vectors, or matrices into a vector or array field `f`. */
    template <ShaderValueType E>
    std::expected<void, UniformWriteError> set(shader::FieldView f, std::span<const E> values) noexcept {
        using Elem   = std::remove_cv_t<E>;
        using Traits = ShaderValueTraits<Elem>;
        return set_array(
            f, detail::ValueShape{Traits::kind, Traits::scalar, Traits::rows, Traits::columns, sizeof(Elem)},
            values.size(), std::as_bytes(values));
    }

    /** @brief Verify that the layout has no unsupported leaf fields and, if `leaf_mask` is enabled, all writable leaf
     * bytes were written. */
    [[nodiscard]] std::expected<void, UniformWriteError> validate_complete() const noexcept;

   private:
    friend class ShaderArguments;

    struct UnsupportedLeaf {
        std::size_t field_offset    = 0;
        shader::TypeKind field_kind = shader::TypeKind::None;
    };

    UniformWriter(shader::StructView layout,
                  std::span<std::byte> dst,
                  std::span<std::uint8_t> leaf_mask,
                  std::optional<UnsupportedLeaf> first_unsupported) noexcept
        : layout_(layout), dst_(dst), leaf_mask_(leaf_mask), first_unsupported_(first_unsupported) {}

    [[nodiscard]] std::expected<void, UniformWriteError> set_value(const shader::FieldView& f,
                                                                   const detail::ValueShape& shape,
                                                                   std::span<const std::byte> src) noexcept;
    [[nodiscard]] std::expected<void, UniformWriteError> set_array(const shader::FieldView& f,
                                                                   const detail::ValueShape& elem_shape,
                                                                   std::size_t count,
                                                                   std::span<const std::byte> src) noexcept;
    [[nodiscard]] std::expected<std::size_t, UniformWriteError> validate_write_target(const shader::FieldView& f) const noexcept;
    void mark_written(const shader::FieldView& f) noexcept;

    shader::StructView layout_;
    std::span<std::byte> dst_;
    std::span<std::uint8_t> leaf_mask_;
    std::optional<UnsupportedLeaf> first_unsupported_;
};

/** @brief Reflected descriptor binding builder supporting whole-pipeline and single-set `wgpu::BindGroup` construction. */
EPIX_EXPORT class EPIX_API ShaderArguments {
   public:
    struct Binding {
        const shader::ShaderInterface* interface = nullptr;
        shader::BindingId id{};
    };
    struct Field {
        Binding binding;
        shader::FieldView view;
    };
    struct Group {
        std::uint32_t index = 0;
        wgpu::BindGroup group;
    };

    /** @brief Create an argument set covering the active and explicitly supplied layouts of a compute pipeline. */
    static std::expected<ShaderArguments, ShaderArgInitError> create(const ComputePipeline& pipeline);
    /** @brief Create an argument set covering all active sets of a named compute entry point. */
    static std::expected<ShaderArguments, ShaderArgInitError> create(const ComputePipeline& pipeline,
                                                                     std::string_view entry);
    /** @brief Create an argument set covering the active and explicitly supplied layouts of a render pipeline. */
    static std::expected<ShaderArguments, ShaderArgInitError> create(const RenderPipeline& pipeline);
    /** @brief Create an argument set covering specific vertex and optional fragment entry points. */
    static std::expected<ShaderArguments, ShaderArgInitError> create(const RenderPipeline& pipeline,
                                                                     std::string_view vertex,
                                                                     std::string_view fragment = {});

    /** @brief Create an argument set restricted to one `@group(set)` of a compute pipeline. */
    static std::expected<ShaderArguments, ShaderArgInitError> create(const ComputePipeline& pipeline,
                                                                     std::uint32_t set);
    /** @brief Create an argument set restricted to one `@group(set)` of a render pipeline. */
    static std::expected<ShaderArguments, ShaderArgInitError> create(const RenderPipeline& pipeline, std::uint32_t set);
    /** @brief Create a standalone single-set argument builder directly from a reflected interface and layout. */
    static std::expected<ShaderArguments, ShaderArgInitError> create(
        std::shared_ptr<const shader::ShaderInterface> interface,
        wgpu::BindGroupLayout layout,
        std::uint32_t set,
        std::span<const shader::EntryPointId> active_entries = {});

    [[nodiscard]] const shader::ShaderInterface& interface() const noexcept { return *interface_; }
    [[nodiscard]] bool is_single_set() const noexcept { return target_set_.has_value(); }
    [[nodiscard]] std::optional<std::uint32_t> target_set() const noexcept { return target_set_; }
    [[nodiscard]] std::array<std::uint32_t, 3> workgroup() const noexcept { return workgroup_; }

    [[nodiscard]] std::expected<Binding, ShaderArgLookupError> binding(std::string_view name) const noexcept;
    [[nodiscard]] std::expected<Binding, ShaderArgLookupError> binding(shader::BindingId id) const noexcept;
    /** @brief Look up a slot by coordinate, including slots present only in an explicit pipeline layout. */
    [[nodiscard]] std::expected<Binding, ShaderArgLookupError> binding(std::uint32_t set,
                                                                       std::uint32_t index) const noexcept;
    [[nodiscard]] std::expected<Binding, ShaderArgLookupError> binding(shader::BindingView view) const noexcept;
    [[nodiscard]] std::expected<Field, ShaderArgLookupError> field(Binding b, std::string_view path) const noexcept;
    [[nodiscard]] std::expected<Field, ShaderArgLookupError> field(std::string_view binding_name,
                                                                   std::string_view path) const noexcept;

    /** @brief Write a scalar, vector, or matrix value into a lazily allocated CPU staging uniform buffer. */
    template <ShaderValueType T>
    std::expected<void, ShaderArgumentError> set(Field f, const T& value) {
        using Traits = ShaderValueTraits<std::remove_cvref_t<T>>;
        return set_value(f, detail::ValueShape{Traits::kind, Traits::scalar, Traits::rows, Traits::columns, sizeof(T)},
                         std::as_bytes(std::span<const T, 1>(&value, 1)));
    }
    /** @brief Write a fixed array into a uniform vector or array field. */
    template <ShaderValueType E, std::size_t N>
    std::expected<void, ShaderArgumentError> set(Field f, const std::array<E, N>& values) {
        return set(f, std::span<const E>(values));
    }
    /** @brief Write a span into a uniform vector or array field. */
    template <ShaderValueType E>
    std::expected<void, ShaderArgumentError> set(Field f, std::span<const E> values) {
        using Elem   = std::remove_cv_t<E>;
        using Traits = ShaderValueTraits<Elem>;
        return set_array(
            f, detail::ValueShape{Traits::kind, Traits::scalar, Traits::rows, Traits::columns, sizeof(Elem)},
            values.size(), std::as_bytes(values));
    }

    std::expected<void, ShaderArgumentError> uniform(Binding b, BufferBinding buf);
    std::expected<void, ShaderArgumentError> storage_buffer(Binding b, BufferBinding buf);
    std::expected<void, ShaderArgumentError> texture(Binding b, wgpu::TextureView view);
    std::expected<void, ShaderArgumentError> texture(Binding b,
                                                     wgpu::Texture tex,
                                                     wgpu::TextureViewDescriptor view = {});
    std::expected<void, ShaderArgumentError> sampler(Binding b, wgpu::Sampler sampler);

    /** @brief Build bind groups for every nonempty argument set, creating GPU buffers for inline uniform fields. */
    [[nodiscard]] std::expected<std::vector<Group>, ShaderArgBuildError> build(const wgpu::Device& device) const;
    /** @brief Build bind groups for every active set using `upload_fn(BindingId, span<const byte>)` to place inline
     * uniform bytes into caller-managed buffers. */
    template <UniformUploadCallback UploadFn>
    [[nodiscard]] std::expected<std::vector<Group>, ShaderArgBuildError> build(const wgpu::Device& device,
                                                                               UploadFn&& upload_fn) const {
        return build_impl(device, static_cast<void*>(std::addressof(upload_fn)), &invoke_upload<UploadFn>);
    }

    /** @brief Build the single `wgpu::BindGroup` in single-set mode. */
    [[nodiscard]] std::expected<wgpu::BindGroup, ShaderArgBuildError> build_group(const wgpu::Device& device) const;
    /** @brief Build the single `wgpu::BindGroup` in single-set mode using a custom uniform upload callback. */
    template <UniformUploadCallback UploadFn>
    [[nodiscard]] std::expected<wgpu::BindGroup, ShaderArgBuildError> build_group(const wgpu::Device& device,
                                                                                  UploadFn&& upload_fn) const {
        if (!target_set_) return std::unexpected(ShaderArgBuildError::NotSingleSetMode{});
        return build_set_impl(*target_set_, device, static_cast<void*>(std::addressof(upload_fn)),
                              &invoke_upload<UploadFn>);
    }

    /** @brief Build a specific `set`'s `wgpu::BindGroup`. */
    [[nodiscard]] std::expected<wgpu::BindGroup, ShaderArgBuildError> build_group(std::uint32_t set,
                                                                                  const wgpu::Device& device) const;
    /** @brief Build a specific `set`'s `wgpu::BindGroup` using a custom uniform upload callback. */
    template <UniformUploadCallback UploadFn>
    [[nodiscard]] std::expected<wgpu::BindGroup, ShaderArgBuildError> build_group(std::uint32_t set,
                                                                                  const wgpu::Device& device,
                                                                                  UploadFn&& upload_fn) const {
        if (target_set_ && set != *target_set_) {
            return std::unexpected(ShaderArgBuildError::SetMismatch{set, *target_set_});
        }
        return build_set_impl(set, device, static_cast<void*>(std::addressof(upload_fn)), &invoke_upload<UploadFn>);
    }

   private:
    struct BindingSlot {
        shader::BindingId id{};
        std::optional<std::uint32_t> reflection_slot;
        shader::BindingCategory category = shader::BindingCategory::Unsupported;
        wgpu::TextureViewDimension view_dimension = wgpu::TextureViewDimension::eUndefined;
        std::size_t min_uniform_size = 0;
    };
    struct UniformStaging {
        std::vector<std::byte> bytes;
        std::vector<std::uint8_t> leaf_mask;
        std::optional<UniformWriteError::UnsupportedFieldLayout> unsupported;
    };
    using TextureBinding = std::variant<wgpu::TextureView, std::pair<wgpu::Texture, wgpu::TextureViewDescriptor>>;
    using Value          = std::variant<std::monostate, UniformStaging, BufferBinding, TextureBinding, wgpu::Sampler>;
    using FallbackPipeline = std::variant<std::monostate, wgpu::ComputePipeline, wgpu::RenderPipeline>;
    using UploadThunk      = std::optional<BufferBinding> (*)(void*, shader::BindingId, std::span<const std::byte>);

    ShaderArguments(std::shared_ptr<const shader::ShaderInterface> interface,
                    std::optional<std::uint32_t> target_set,
                    std::vector<wgpu::BindGroupLayout> layouts,
                    FallbackPipeline fallback_pipeline,
                    std::vector<BindingSlot> slots,
                    std::array<std::uint32_t, 3> workgroup) noexcept
        : interface_(std::move(interface)),
          target_set_(target_set),
          layouts_(std::move(layouts)),
          fallback_pipeline_(std::move(fallback_pipeline)),
          slots_(std::move(slots)),
          values_(slots_.size()),
          workgroup_(workgroup) {}

    template <typename UploadFn>
    static std::optional<BufferBinding> invoke_upload(void* ctx,
                                                      shader::BindingId id,
                                                      std::span<const std::byte> bytes) {
        auto& fn = *static_cast<std::remove_reference_t<UploadFn>*>(ctx);
        using R  = std::remove_cvref_t<std::invoke_result_t<UploadFn&, shader::BindingId, std::span<const std::byte>>>;
        if constexpr (std::same_as<R, BufferBinding>) {
            auto b = std::invoke(fn, id, bytes);
            return b.buffer ? std::optional<BufferBinding>{std::move(b)} : std::nullopt;
        } else {
            auto res = std::invoke(fn, id, bytes);
            if (!res || !res->buffer) return std::nullopt;
            return std::move(*res);
        }
    }

    static std::expected<ShaderArguments, ShaderArgInitError> create_for_pipeline(
        const auto& pipeline, std::optional<std::uint32_t> target_set, std::span<const shader::EntryPointId> entries);

    static std::expected<ShaderArguments, ShaderArgInitError> init_common(
        std::shared_ptr<const shader::ShaderInterface> interface,
        std::optional<std::uint32_t> target_set,
        std::vector<wgpu::BindGroupLayout> layouts,
        FallbackPipeline fallback_pipeline,
        std::span<const shader::EntryPointId> entries,
        std::span<const std::optional<BindGroupLayoutDescriptor>> layout_overrides = {});

    [[nodiscard]] std::expected<std::size_t, ShaderArgLookupError> lookup_slot(Binding b) const noexcept;
    [[nodiscard]] std::optional<shader::BindingView> reflection(const BindingSlot& slot) const noexcept;
    [[nodiscard]] wgpu::BindGroupLayout layout_for_set(std::uint32_t set) const noexcept;
    [[nodiscard]] std::expected<UniformWriter, ShaderArgumentError> prepare_uniform_staging(std::size_t index);
    [[nodiscard]] std::expected<void, ShaderArgumentError> assign_resource(Binding b,
                                                                           bool non_null,
                                                                           ResourceBindError::ExpectedCategory expected,
                                                                           Value value);

    [[nodiscard]] std::expected<void, ShaderArgumentError> set_value(const Field& f,
                                                                     const detail::ValueShape& shape,
                                                                     std::span<const std::byte> src);
    [[nodiscard]] std::expected<void, ShaderArgumentError> set_array(const Field& f,
                                                                     const detail::ValueShape& elem_shape,
                                                                     std::size_t count,
                                                                     std::span<const std::byte> src);

    [[nodiscard]] std::expected<std::vector<Group>, ShaderArgBuildError> build_impl(const wgpu::Device& device,
                                                                                    void* upload_ctx,
                                                                                    UploadThunk upload_thunk) const;
    [[nodiscard]] std::expected<wgpu::BindGroup, ShaderArgBuildError> build_set_impl(std::uint32_t set,
                                                                                     const wgpu::Device& device,
                                                                                     void* upload_ctx,
                                                                                     UploadThunk upload_thunk) const;

    std::shared_ptr<const shader::ShaderInterface> interface_;
    std::optional<std::uint32_t> target_set_;
    std::vector<wgpu::BindGroupLayout> layouts_;
    FallbackPipeline fallback_pipeline_;
    std::vector<BindingSlot> slots_;
    std::vector<Value> values_;
    std::array<std::uint32_t, 3> workgroup_{};
};

}  // namespace epix::render
