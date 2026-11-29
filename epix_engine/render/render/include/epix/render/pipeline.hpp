#pragma once

#ifndef EPIX_CXX_MODULE
#include <algorithm>
#include <array>
#include <atomic>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <epix/assets.hpp>
#include <epix/common.hpp>
#include <epix/shader.hpp>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <vector>
#include <webgpu/webgpu.hpp>
#endif
#include <epix/render/bind_group_layout.hpp>
#include <epix/render/vertex_buffer_layout.hpp>

// Each id counter is a static data member defined in pipeline.cpp and exported
// with its type, so ids come from one sequence for the whole process: an id
// handed out inside the engine and one handed out by a caller cannot collide.
#define make_atomic_id(name)                                                                            \
    struct EPIX_API name {                                                                              \
        static std::atomic<std::uint64_t> counter;                                                      \
        static name create() noexcept { return name{counter.fetch_add(1, std::memory_order_relaxed)}; } \
        operator std::uint64_t() const noexcept { return id; }                                          \
        std::uint64_t id{0};                                                                            \
    };
namespace epix::render {
make_atomic_id(RenderPipelineId);
make_atomic_id(ComputePipelineId);

EPIX_EXPORT struct RenderPipelineDescriptor;
EPIX_EXPORT struct ComputePipelineDescriptor;

/** @brief A created render pipeline with a unique auto-incremented ID. */
EPIX_EXPORT struct RenderPipeline {
    friend struct PipelineServer;  // Only PipelineServer can create pipelines

   public:
    RenderPipelineId id() const noexcept { return _id; }
    const wgpu::RenderPipeline& pipeline() const noexcept { return _pipeline; }
    /** @brief The original descriptor used to create this pipeline. */
    const RenderPipelineDescriptor& descriptor() const noexcept { return *descriptor_; }
    std::optional<std::reference_wrapper<const shader::ShaderInterface>> interface() const noexcept {
        return interface_ ? std::optional{std::cref(*interface_)} : std::nullopt;
    }
    const std::shared_ptr<const shader::ShaderInterface>& shared_interface() const noexcept { return interface_; }
    std::optional<shader::EntryPointId> vertex_entry_id() const noexcept { return vertex_entry_; }
    std::optional<shader::EntryPointId> fragment_entry_id() const noexcept { return fragment_entry_; }
    std::optional<shader::EntryPointView> vertex_entry() const noexcept {
        if (!interface_ || !vertex_entry_) return std::nullopt;
        return (*interface_)[*vertex_entry_];
    }
    std::optional<shader::EntryPointView> fragment_entry() const noexcept {
        if (!interface_ || !fragment_entry_) return std::nullopt;
        return (*interface_)[*fragment_entry_];
    }
    std::span<const wgpu::BindGroupLayout> bind_group_layouts() const noexcept { return bind_group_layouts_; }
    std::optional<wgpu::BindGroupLayout> bind_group_layout(std::uint32_t set) const noexcept {
        if (set < bind_group_layouts_.size() && bind_group_layouts_[set]) return bind_group_layouts_[set];
        return std::nullopt;
    }

   private:
    RenderPipeline(wgpu::RenderPipeline pipeline,
                   std::shared_ptr<const shader::ShaderInterface> interface,
                   std::vector<wgpu::BindGroupLayout> bind_group_layouts,
                   std::shared_ptr<const RenderPipelineDescriptor> descriptor,
                   std::optional<shader::EntryPointId> vertex_entry,
                   std::optional<shader::EntryPointId> fragment_entry)
        : _id(RenderPipelineId::create()),
          _pipeline(std::move(pipeline)),
          interface_(std::move(interface)),
          bind_group_layouts_(std::move(bind_group_layouts)),
          descriptor_(std::move(descriptor)),
          vertex_entry_(vertex_entry),
          fragment_entry_(fragment_entry) {}

    RenderPipelineId _id;
    wgpu::RenderPipeline _pipeline;
    std::shared_ptr<const shader::ShaderInterface> interface_;
    std::vector<wgpu::BindGroupLayout> bind_group_layouts_;
    std::shared_ptr<const RenderPipelineDescriptor> descriptor_;
    std::optional<shader::EntryPointId> vertex_entry_;
    std::optional<shader::EntryPointId> fragment_entry_;
};

/** @brief A created compute pipeline with a unique auto-incremented ID. */
EPIX_EXPORT struct ComputePipeline {
    friend struct PipelineServer;  // Only PipelineServer can create pipelines

   public:
    ComputePipelineId id() const noexcept { return _id; }
    const wgpu::ComputePipeline& pipeline() const noexcept { return _pipeline; }
    /** @brief The original descriptor used to create this pipeline. */
    const ComputePipelineDescriptor& descriptor() const noexcept { return *descriptor_; }
    std::optional<std::reference_wrapper<const shader::ShaderInterface>> interface() const noexcept {
        return interface_ ? std::optional{std::cref(*interface_)} : std::nullopt;
    }
    const std::shared_ptr<const shader::ShaderInterface>& shared_interface() const noexcept { return interface_; }
    std::optional<shader::EntryPointId> entry_id() const noexcept { return entry_; }
    std::optional<shader::EntryPointView> entry() const noexcept {
        if (!interface_ || !entry_) return std::nullopt;
        return (*interface_)[*entry_];
    }
    std::optional<std::array<std::uint32_t, 3>> workgroup_size() const noexcept {
        if (auto e = entry()) return e->workgroup_size();
        return std::nullopt;
    }
    std::span<const wgpu::BindGroupLayout> bind_group_layouts() const noexcept { return bind_group_layouts_; }
    std::optional<wgpu::BindGroupLayout> bind_group_layout(std::uint32_t set) const noexcept {
        if (set < bind_group_layouts_.size() && bind_group_layouts_[set]) return bind_group_layouts_[set];
        return std::nullopt;
    }

   private:
    ComputePipeline(wgpu::ComputePipeline pipeline,
                    std::shared_ptr<const shader::ShaderInterface> interface,
                    std::vector<wgpu::BindGroupLayout> bind_group_layouts,
                    std::shared_ptr<const ComputePipelineDescriptor> descriptor,
                    std::optional<shader::EntryPointId> entry)
        : _id(ComputePipelineId::create()),
          _pipeline(std::move(pipeline)),
          interface_(std::move(interface)),
          bind_group_layouts_(std::move(bind_group_layouts)),
          descriptor_(std::move(descriptor)),
          entry_(entry) {}

    ComputePipelineId _id;
    wgpu::ComputePipeline _pipeline;
    std::shared_ptr<const shader::ShaderInterface> interface_;
    std::vector<wgpu::BindGroupLayout> bind_group_layouts_;
    std::shared_ptr<const ComputePipelineDescriptor> descriptor_;
    std::optional<shader::EntryPointId> entry_;
};

/** @brief Vertex stage configuration: shader, entry point, and vertex buffer layouts. */
EPIX_EXPORT struct VertexState {
    /** @brief Handle to the vertex shader. */
    assets::Handle<shader::Shader> shader;
    /** @brief Per-stage shader specialization configuration. */
    shader::ShaderSpecializations specialization;
    /** @brief Optional entry-point function name (defaults to "main" in pipeline compilation). */
    std::optional<std::string> entry_point;
    /** @brief Raw interleaved vertex buffer layouts describing attribute bindings. */
    std::vector<RawVertexBufferLayout> buffers;

    /** @brief Set the vertex shader handle. */
    auto&& set_shader(this auto&& self, assets::Handle<shader::Shader> shader) {
        self.shader = std::move(shader);
        return std::forward<decltype(self)>(self);
    }
    /** @brief Replace the shader specialization configuration. */
    auto&& set_specialization(this auto&& self, shader::ShaderSpecializations specialization) {
        self.specialization = std::move(specialization);
        return std::forward<decltype(self)>(self);
    }
    /** @brief Modify the shader specialization configuration in place via a callable. */
    template <typename Fn>
        requires(!std::convertible_to<Fn, shader::ShaderSpecializations> &&
                 std::invocable<Fn, shader::ShaderSpecializations&>)
    auto&& set_specialization(this auto&& self, Fn&& fn) {
        std::invoke(std::forward<Fn>(fn), self.specialization);
        return std::forward<decltype(self)>(self);
    }
    /** @brief Merge additional shader specialization settings into the current configuration. */
    auto&& add_specialization(this auto&& self, shader::ShaderSpecializations specialization) {
        self.specialization.merge(std::move(specialization));
        return std::forward<decltype(self)>(self);
    }
    /** @brief Set the vertex shader entry-point name. */
    auto&& set_entry_point(this auto&& self, std::string entry_point) {
        self.entry_point = std::move(entry_point);
        return std::forward<decltype(self)>(self);
    }
    /** @brief Set a vertex buffer layout at a specific binding index. */
    auto&& set_buffer(this auto&& self, std::uint32_t index, RawVertexBufferLayout layout) {
        self.buffers.resize(std::max(self.buffers.size(), static_cast<std::size_t>(index) + 1));
        self.buffers[index] = std::move(layout);
        return std::forward<decltype(self)>(self);
    }
    /** @brief Set all vertex buffer layouts from a range. */
    auto&& set_buffers(this auto&& self, std::ranges::range auto&& buffers)
        requires std::convertible_to<std::ranges::range_value_t<decltype(buffers)>, RawVertexBufferLayout>
    {
        self.buffers = std::ranges::to<std::vector<RawVertexBufferLayout>>(std::forward<decltype(buffers)>(buffers));
        return std::forward<decltype(self)>(self);
    }
};

/** @brief Error returned when a RenderPipelineDescriptor has no fragment stage. */
EPIX_EXPORT struct NoFragmentStateError {};

/** @brief Fragment stage configuration: shader, entry point, and color targets. */
EPIX_EXPORT struct FragmentState {
    assets::Handle<shader::Shader> shader;
    /** @brief Per-stage shader specialization configuration. */
    shader::ShaderSpecializations specialization;
    std::optional<std::string> entry_point;
    std::vector<wgpu::ColorTargetState> targets;
    /** @brief Set the fragment shader handle. */
    auto&& set_shader(this auto&& self, assets::Handle<shader::Shader> shader) {
        self.shader = std::move(shader);
        return std::forward<decltype(self)>(self);
    }
    /** @brief Replace the shader specialization configuration. */
    auto&& set_specialization(this auto&& self, shader::ShaderSpecializations specialization) {
        self.specialization = std::move(specialization);
        return std::forward<decltype(self)>(self);
    }
    /** @brief Modify the shader specialization configuration in place via a callable. */
    template <typename Fn>
        requires(!std::convertible_to<Fn, shader::ShaderSpecializations> &&
                 std::invocable<Fn, shader::ShaderSpecializations&>)
    auto&& set_specialization(this auto&& self, Fn&& fn) {
        std::invoke(std::forward<Fn>(fn), self.specialization);
        return std::forward<decltype(self)>(self);
    }
    /** @brief Merge additional shader specialization settings into the current configuration. */
    auto&& add_specialization(this auto&& self, shader::ShaderSpecializations specialization) {
        self.specialization.merge(std::move(specialization));
        return std::forward<decltype(self)>(self);
    }
    /** @brief Set the fragment shader entry-point name. */
    auto&& set_entry_point(this auto&& self, std::string entry_point) {
        self.entry_point = std::move(entry_point);
        return std::forward<decltype(self)>(self);
    }
    /** @brief Add a color target state to the fragment stage. */
    auto&& add_target(this auto&& self, wgpu::ColorTargetState target) {
        self.targets.push_back(std::move(target));
        return std::forward<decltype(self)>(self);
    }
};

/** @brief One push-constant range. */
EPIX_EXPORT struct PushConstantRange {
    wgpu::ShaderStage stages = wgpu::ShaderStage::eNone;
    std::uint32_t start      = 0;
    std::uint32_t end        = 0;

    friend constexpr bool operator==(const PushConstantRange&, const PushConstantRange&) = default;
};

/** @brief Pipeline layout resolution mode: explicit `Native` descriptors vs Slang `Reflected` synthesis with per-set
 * overrides. */
EPIX_EXPORT enum class PipelineLayoutPolicy { Native, Reflected };

/** @brief Full descriptor for creating a render pipeline, including layout, vertex/fragment stages, primitive state,
 * depth-stencil, and multisampling. */
EPIX_EXPORT struct RenderPipelineDescriptor {
    std::string label;
    /** @brief Per-set bind group layout descriptors (indexed by `@group(set)`). Unset slots (`std::nullopt`) are
     * synthesized from reflection under `Reflected` or treated as empty layouts under `Native`. */
    std::vector<std::optional<BindGroupLayoutDescriptor>> layouts;
    PipelineLayoutPolicy layout_policy = PipelineLayoutPolicy::Native;
    std::vector<PushConstantRange> push_constant_ranges;
    VertexState vertex;
    wgpu::PrimitiveState primitive;
    std::optional<wgpu::DepthStencilState> depth_stencil;
    wgpu::MultisampleState multisample;
    std::optional<FragmentState> fragment;

    auto&& set_label(this auto&& self, std::string label) {
        self.label = std::move(label);
        return std::forward<decltype(self)>(self);
    }
    auto&& set_layout_policy(this auto&& self, PipelineLayoutPolicy policy) {
        self.layout_policy = policy;
        return std::forward<decltype(self)>(self);
    }
    auto&& add_layout(this auto&& self, BindGroupLayoutDescriptor layout) {
        self.layouts.emplace_back(std::move(layout));
        return std::forward<decltype(self)>(self);
    }
    auto&& set_layout(this auto&& self, std::uint32_t set, BindGroupLayoutDescriptor layout) {
        const auto idx = static_cast<std::size_t>(set);
        if (self.layouts.size() <= idx) self.layouts.resize(idx + 1);
        self.layouts[idx] = std::move(layout);
        return std::forward<decltype(self)>(self);
    }
    auto&& set_layouts(this auto&& self, std::ranges::input_range auto&& layouts)
        requires std::convertible_to<std::ranges::range_reference_t<decltype(layouts)>,
                                     std::optional<BindGroupLayoutDescriptor>>
    {
        self.layouts.clear();
        for (auto&& layout : layouts) {
            self.layouts.emplace_back(std::forward<decltype(layout)>(layout));
        }
        return std::forward<decltype(self)>(self);
    }
    auto&& set_push_constant_ranges(this auto&& self, std::ranges::range auto&& ranges)
        requires std::convertible_to<std::ranges::range_value_t<decltype(ranges)>, PushConstantRange>
    {
        self.push_constant_ranges =
            std::ranges::to<std::vector<PushConstantRange>>(std::forward<decltype(ranges)>(ranges));
        return std::forward<decltype(self)>(self);
    }
    auto&& set_vertex(this auto&& self, VertexState vertex) {
        self.vertex = std::move(vertex);
        return std::forward<decltype(self)>(self);
    }
    auto&& set_primitive(this auto&& self, wgpu::PrimitiveState primitive) {
        self.primitive = std::move(primitive);
        return std::forward<decltype(self)>(self);
    }
    auto&& set_depth_stencil(this auto&& self, wgpu::DepthStencilState depth_stencil) {
        self.depth_stencil = std::move(depth_stencil);
        return std::forward<decltype(self)>(self);
    }
    auto&& set_multisample(this auto&& self, wgpu::MultisampleState multisample) {
        self.multisample = std::move(multisample);
        return std::forward<decltype(self)>(self);
    }
    auto&& set_fragment(this auto&& self, FragmentState fragment) {
        self.fragment = std::move(fragment);
        return std::forward<decltype(self)>(self);
    }
    /** @brief Mutable access to the fragment state, or an error when no fragment stage is configured. */
    std::expected<FragmentState*, NoFragmentStateError> fragment_mut() {
        if (fragment) return &*fragment;
        return std::unexpected(NoFragmentStateError{});
    }
};
EPIX_EXPORT EPIX_API bool operator==(const RenderPipelineDescriptor& lhs, const RenderPipelineDescriptor& rhs);

/** @brief Full descriptor for creating a compute pipeline, including layout, shader, and entry point. */
EPIX_EXPORT struct ComputePipelineDescriptor {
    std::string label;
    /** @brief Per-set bind group layout descriptors (indexed by `@group(set)`). Unset slots (`std::nullopt`) are
     * synthesized from reflection under `Reflected` or treated as empty layouts under `Native`. */
    std::vector<std::optional<BindGroupLayoutDescriptor>> layouts;
    PipelineLayoutPolicy layout_policy = PipelineLayoutPolicy::Native;
    std::vector<PushConstantRange> push_constant_ranges;
    assets::Handle<shader::Shader> shader;
    /** @brief Shader specialization configuration for this pipeline. */
    shader::ShaderSpecializations specialization;
    std::optional<std::string> entry_point;

    auto&& set_label(this auto&& self, std::string label) {
        self.label = std::move(label);
        return std::forward<decltype(self)>(self);
    }
    auto&& set_layout_policy(this auto&& self, PipelineLayoutPolicy policy) {
        self.layout_policy = policy;
        return std::forward<decltype(self)>(self);
    }
    auto&& add_layout(this auto&& self, BindGroupLayoutDescriptor layout) {
        self.layouts.emplace_back(std::move(layout));
        return std::forward<decltype(self)>(self);
    }
    auto&& set_layout(this auto&& self, std::uint32_t set, BindGroupLayoutDescriptor layout) {
        const auto idx = static_cast<std::size_t>(set);
        if (self.layouts.size() <= idx) self.layouts.resize(idx + 1);
        self.layouts[idx] = std::move(layout);
        return std::forward<decltype(self)>(self);
    }
    auto&& set_layouts(this auto&& self, std::ranges::input_range auto&& layouts)
        requires std::convertible_to<std::ranges::range_reference_t<decltype(layouts)>,
                                     std::optional<BindGroupLayoutDescriptor>>
    {
        self.layouts.clear();
        for (auto&& layout : layouts) {
            self.layouts.emplace_back(std::forward<decltype(layout)>(layout));
        }
        return std::forward<decltype(self)>(self);
    }
    auto&& set_push_constant_ranges(this auto&& self, std::ranges::range auto&& ranges)
        requires std::convertible_to<std::ranges::range_value_t<decltype(ranges)>, PushConstantRange>
    {
        self.push_constant_ranges =
            std::ranges::to<std::vector<PushConstantRange>>(std::forward<decltype(ranges)>(ranges));
        return std::forward<decltype(self)>(self);
    }
    auto&& set_shader(this auto&& self, assets::Handle<shader::Shader> shader) {
        self.shader = std::move(shader);
        return std::forward<decltype(self)>(self);
    }
    /** @brief Replace the shader specialization configuration. */
    auto&& set_specialization(this auto&& self, shader::ShaderSpecializations specialization) {
        self.specialization = std::move(specialization);
        return std::forward<decltype(self)>(self);
    }
    /** @brief Modify the shader specialization configuration in place via a callable. */
    template <typename Fn>
        requires(!std::convertible_to<Fn, shader::ShaderSpecializations> &&
                 std::invocable<Fn, shader::ShaderSpecializations&>)
    auto&& set_specialization(this auto&& self, Fn&& fn) {
        std::invoke(std::forward<Fn>(fn), self.specialization);
        return std::forward<decltype(self)>(self);
    }
    /** @brief Merge additional shader specialization settings into the current configuration. */
    auto&& add_specialization(this auto&& self, shader::ShaderSpecializations specialization) {
        self.specialization.merge(std::move(specialization));
        return std::forward<decltype(self)>(self);
    }
    auto&& set_entry_point(this auto&& self, std::string entry_point) {
        self.entry_point = std::move(entry_point);
        return std::forward<decltype(self)>(self);
    }
};
EPIX_EXPORT EPIX_API bool operator==(const ComputePipelineDescriptor& lhs, const ComputePipelineDescriptor& rhs);

}  // namespace epix::render
