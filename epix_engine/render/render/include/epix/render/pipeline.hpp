#pragma once

#ifndef EPIX_CXX_MODULE
#include <algorithm>
#include <atomic>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <epix/assets.hpp>
#include <epix/common.hpp>
#include <epix/mesh/vertex_buffer_layout.hpp>
#include <epix/shader.hpp>
#include <functional>
#include <optional>
#include <ranges>
#include <string>
#include <utility>
#include <vector>
#include <webgpu/webgpu.hpp>
#endif
#include <epix/render/bind_group_layout.hpp>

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
/** @brief A created render pipeline with a unique auto-incremented ID. */
EPIX_EXPORT struct RenderPipeline {
    friend struct PipelineServer;  // Only PipelineServer can create pipelines
   public:
    RenderPipelineId id() const noexcept { return _id; }
    const wgpu::RenderPipeline& pipeline() const noexcept { return _pipeline; }

   private:
    RenderPipeline(wgpu::RenderPipeline pipeline) : _id(RenderPipelineId::create()), _pipeline(std::move(pipeline)) {}

    RenderPipelineId _id;
    wgpu::RenderPipeline _pipeline;
};
/** @brief A created compute pipeline with a unique auto-incremented ID. */
EPIX_EXPORT struct ComputePipeline {
    friend struct PipelineServer;  // Only PipelineServer can create pipelines
   public:
    ComputePipelineId id() const noexcept { return _id; }
    const wgpu::ComputePipeline& pipeline() const noexcept { return _pipeline; }

   private:
    ComputePipeline(wgpu::ComputePipeline pipeline)
        : _id(ComputePipelineId::create()), _pipeline(std::move(pipeline)) {}

    ComputePipelineId _id;
    wgpu::ComputePipeline _pipeline;
};

/** @brief Vertex stage configuration: shader, entry point, and vertex
 * buffer layouts. */
EPIX_EXPORT struct VertexState {
    /** @brief Handle to the vertex shader. */
    assets::Handle<shader::Shader> shader;
    /** @brief Per-stage shader specialization configuration. */
    shader::ShaderSpecializations specialization;
    /** @brief Optional entry-point function name (defaults to "vs_main"). */
    std::optional<std::string> entry_point;
    /** @brief Vertex buffer layouts describing attribute bindings (Bevy
     * `VertexState::buffers`, whose element type is `bevy_mesh::VertexBufferLayout`,
     * not the wgpu type). */
    std::vector<::epix::mesh::VertexBufferLayout> buffers;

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
        requires (!std::convertible_to<Fn, shader::ShaderSpecializations> &&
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
    auto&& set_buffer(this auto&& self, std::uint32_t index, ::epix::mesh::VertexBufferLayout layout) {
        self.buffers.resize(std::max(self.buffers.size(), static_cast<std::size_t>(index + 1)));
        self.buffers[index] = std::move(layout);
        return std::forward<decltype(self)>(self);
    }
    /** @brief Set all vertex buffer layouts from a range. */
    auto&& set_buffers(this auto&& self, std::ranges::range auto&& buffers)
        requires std::convertible_to<std::ranges::range_value_t<decltype(buffers)>, ::epix::mesh::VertexBufferLayout>
    {
        self.buffers =
            std::ranges::to<std::vector<::epix::mesh::VertexBufferLayout>>(std::forward<decltype(buffers)>(buffers));
        return std::forward<decltype(self)>(self);
    }
};
/** @brief Fragment stage configuration: shader, entry point, and color
 * targets. */
/** @brief Error returned when a RenderPipelineDescriptor has no fragment
 * stage (Bevy NoFragmentStateError, pipeline.rs:131-133). */
EPIX_EXPORT struct NoFragmentStateError {};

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
        requires (!std::convertible_to<Fn, shader::ShaderSpecializations> &&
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
/** @brief One push-constant range (Bevy `PushConstantRange`).
 *
 *  wgpu renamed push constants to immediates and removed the range type from
 *  its API, keeping only one immediate size on the pipeline layout, so this is
 *  Epix's own type. The range list is retained to keep Bevy's descriptor shape
 *  and is reduced to that size when the layout is created. */
EPIX_EXPORT struct PushConstantRange {
    wgpu::ShaderStage stages = wgpu::ShaderStage::eNone;
    std::uint32_t start      = 0;
    std::uint32_t end        = 0;

    friend constexpr bool operator==(const PushConstantRange&, const PushConstantRange&) = default;
};

/** @brief Full descriptor for creating a render pipeline, including
 * layout, vertex/fragment stages, primitive state, depth-stencil, and
 * multisampling. Uses a builder pattern with `set_*` methods. */
EPIX_EXPORT struct RenderPipelineDescriptor {
    std::string label;
    std::vector<BindGroupLayoutDescriptor> layouts;
    /** @brief Push constant ranges (Bevy RenderPipelineDescriptor::push_constant_ranges). */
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
    auto&& add_layout(this auto&& self, wgpu::BindGroupLayout layout) {
        self.layouts.push_back(std::move(layout));
        return std::forward<decltype(self)>(self);
    }
    auto&& set_layouts(this auto&& self, std::ranges::range auto&& layouts)
        requires std::convertible_to<std::ranges::range_value_t<decltype(layouts)>, wgpu::BindGroupLayout>
    {
        self.layouts = std::ranges::to<std::vector<wgpu::BindGroupLayout>>(std::forward<decltype(layouts)>(layouts));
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
    /** @brief Mutable access to the fragment state, or an error when no
     * fragment stage is configured (Bevy fragment_mut, pipeline.rs:136-138). */
    std::expected<FragmentState*, NoFragmentStateError> fragment_mut() {
        if (fragment) return &*fragment;
        return std::unexpected(NoFragmentStateError{});
    }
};
/** @brief Bevy's derived `PartialEq` for render descriptors. */
EPIX_API bool operator==(const RenderPipelineDescriptor& lhs, const RenderPipelineDescriptor& rhs);

/** @brief Full descriptor for creating a compute pipeline, including
 * layout, shader, and entry point. Uses a builder pattern. */
EPIX_EXPORT struct ComputePipelineDescriptor {
    std::string label;
    std::vector<BindGroupLayoutDescriptor> layouts;
    /** @brief Push constant ranges (Bevy ComputePipelineDescriptor::push_constant_ranges). */
    std::vector<PushConstantRange> push_constant_ranges;
    assets::Handle<shader::Shader> shader;
    /** @brief Shader specialization configuration for this pipeline. */
    shader::ShaderSpecializations specialization;
    std::optional<std::string> entry_point;

    auto&& set_label(this auto&& self, std::string label) {
        self.label = std::move(label);
        return std::forward<decltype(self)>(self);
    }
    auto&& add_layout(this auto&& self, wgpu::BindGroupLayout layout) {
        self.layouts.push_back(std::move(layout));
        return std::forward<decltype(self)>(self);
    }
    auto&& set_layouts(this auto&& self, std::ranges::range auto&& layouts)
        requires std::convertible_to<std::ranges::range_value_t<decltype(layouts)>, wgpu::BindGroupLayout>
    {
        self.layouts = std::ranges::to<std::vector<wgpu::BindGroupLayout>>(std::forward<decltype(layouts)>(layouts));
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
        requires (!std::convertible_to<Fn, shader::ShaderSpecializations> &&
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
}  // namespace epix::render
