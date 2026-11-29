#pragma once

#include <array>
#include <cstdint>
#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/ecs.hpp>
#include <epix/render.hpp>
#include <epix/render/frame_graph.hpp>
#include <epix/render/pipeline_server.hpp>
#include <epix/render/schedule.hpp>
#include <epix/render/view.hpp>
#include <epix/render/view_target.hpp>
#include <epix/shader.hpp>
#include <optional>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <webgpu/webgpu.hpp>

namespace camera_windows {
namespace detail {
using namespace epix;
using namespace epix::ecs;
using render::view::ViewTarget;
using render::view::ViewUniform;
using render::view::ViewUniformOffset;
using render::view::ViewUniforms;
namespace graph = render::graph;

inline constexpr auto blit_source = R"slang(
import epix.view;

[[vk::binding(1, 0)]] ConstantBuffer<epix::view::View> camera_view;
[[vk::binding(0, 0)]] Texture2D<float4> main_color;

[shader("vertex")]
float4 blit_vertex(uint index : SV_VulkanVertexID) : SV_Position {
    float2 xy = float2((index << 1u) & 2u, index & 2u);
    return float4(xy * 2.0 - 1.0, 0.0, 1.0);
}

[shader("fragment")]
float4 blit_fragment(float4 position : SV_Position) : SV_Target0 {
    // Color belongs only to this camera's viewport. The uploaded view data,
    // rather than the dimensions of either window, identifies that region.
    const float4 viewport = camera_view.viewport;
    if (any(position.xy < viewport.xy) || any(position.xy >= viewport.xy + viewport.zw)) discard;
    return main_color.Load(int3(int2(position.xy), 0));
}
)slang";

struct BlitPipelines {
    assets::Handle<shader::Shader> shader;
    std::unordered_map<wgpu::TextureFormat, render::CachedRenderPipelineId> by_format;
};

struct PreparedBlit {
    wgpu::RenderPipeline pipeline;
    wgpu::BindGroup source;
};

inline void queue_blit_pipelines(Query<const ViewTarget&> targets,
                                 Res<render::PipelineServer> server,
                                 ResMut<BlitPipelines> blits) {
    for (const auto& target : targets.iter()) {
        const auto format = target.output().format();
        if (blits.get().by_format.contains(format)) continue;
        const auto& shader = blits.get().shader;
        const auto id      = server->queue_render_pipeline({
            .label         = "camera example blit",
            .layout_policy = render::PipelineLayoutPolicy::Reflected,
            .vertex        = {.shader = shader, .entry_point = "blit_vertex"},
            .primitive     = wgpu::PrimitiveState{}.setTopology(wgpu::PrimitiveTopology::eTriangleList),
            .multisample   = wgpu::MultisampleState{}.setCount(1).setMask(~0u),
            .fragment =
                render::FragmentState{
                    .shader      = shader,
                    .entry_point = "blit_fragment",
                    .targets = {wgpu::ColorTargetState{}.setFormat(format).setWriteMask(wgpu::ColorWriteMask::eAll)},
                },
        });
        blits->by_format.emplace(format, id);
    }
}

inline void prepare_blits(Commands commands,
                          Query<Item<Entity, const ViewTarget&, const ViewUniformOffset&>> targets,
                          Res<ViewUniforms> uniforms,
                          Res<BlitPipelines> blits,
                          Res<render::PipelineServer> server,
                          Res<wgpu::Device> device) {
    for (auto&& [entity, target, uniform] : targets.iter()) {
        const auto pipeline = server->get_render_pipeline(blits->by_format.at(target.output().format()));
        if (!pipeline) continue;  // The shader or pipeline may still be loading.
        const auto& blit  = pipeline->get();
        const auto source = device->createBindGroup(
            wgpu::BindGroupDescriptor{}
                .setLayout(*blit.bind_group_layout(0))
                .setEntries(std::array{
                    wgpu::BindGroupEntry{}.setBinding(0).setTextureView(target.main_texture_view()),
                    wgpu::BindGroupEntry{}
                        .setBinding(1)
                        .setBuffer(uniforms->buffer)
                        .setOffset(uniform.offset)
                        .setSize(sizeof(ViewUniform)),
                }));
        // Published for Encode and removed from the camera peer at the end of the frame.
        commands.entity(entity).insert(PreparedBlit{blit.pipeline(), source});
    }
}

// Prepare bindings in ECS, then record one routed view.
class ClearColorOutput final : public graph::Node {
    using Inputs = Item<const ViewTarget&, const PreparedBlit&>;
    std::optional<QueryState<Inputs>> views_;

   public:
    void prepare(World& world) override {
        if (views_)
            views_->update_archetypes(world);
        else
            views_.emplace(world.query<Inputs>());
    }

    STDEXEC::task<std::expected<void, graph::RunError>> run(graph::GraphContext&,
                                                            graph::RenderContext& render,
                                                            const World& world,
                                                            std::optional<Entity> view) const override {
        if (!view) co_return std::unexpected(graph::RunError{graph::NodeRunError::MissingView{}});
        if (auto row = views_->get_manual(world, *view)) {
            const auto& [target, blit] = *row;
            const auto& encoder        = render.command_encoder();
            // Clear the camera's intermediate texture first. A WebGPU
            // attachment clear cannot be restricted to the output viewport.
            const auto clear = target.get_color_attachment();
            encoder.beginRenderPass(wgpu::RenderPassDescriptor{}.setColorAttachments(std::span{&clear, 1})).end();

            const auto output = target.output().color_attachment(glm::vec4(0.f, 0.f, 0.f, 1.f));
            const auto pass =
                encoder.beginRenderPass(wgpu::RenderPassDescriptor{}.setColorAttachments(std::span{&output, 1}));
            pass.setPipeline(blit.pipeline);
            pass.setBindGroup(0, blit.source, std::span<const std::uint32_t>{});
            pass.draw(3, 1, 0, 0);
            pass.end();
        }
        co_return std::expected<void, graph::RunError>{};
    }
};
}  // namespace detail

// Example fixture: supplies a graph for clearing and composing camera views.
inline void install_clear_color_graph(epix::app::App& app, epix::render::graph::GraphLabel label) {
    using namespace epix;
    using namespace epix::ecs;
    namespace graph = epix::render::graph;
    auto& shaders   = app.resource_mut<assets::Assets<shader::Shader>>();
    auto& target    = app.sub_app_mut(render::Render);
    auto child      = target.world_mut().resource_mut<graph::FrameGraph>().add_sub_graph(label);
    if (!child) throw std::logic_error(graph::to_string(child.error()));
    auto node = child->get().add_node<detail::ClearColorOutput>(render::camera::CameraNode::Output);
    if (!node) throw std::logic_error(graph::to_string(node.error()));

    target.world_mut().insert_resource(
        detail::BlitPipelines{shaders.add(shader::Shader::from_slang(detail::blit_source, "camera_windows.slang"))});
    target.add_systems(render::Render, into(detail::queue_blit_pipelines).in_set(render::RenderSystems::Queue))
        .add_systems(render::Render, into(detail::prepare_blits).in_set(render::RenderSystems::Prepare));
}
}  // namespace camera_windows
