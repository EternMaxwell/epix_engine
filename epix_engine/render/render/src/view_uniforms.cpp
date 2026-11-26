#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <epix/assets.hpp>
#include <epix/camera.hpp>
#include <epix/render/schedule.hpp>
#include <epix/shader.hpp>
#include <limits>
#include <span>
#include <string_view>
#include <vector>

#include "camera_systems.hpp"

namespace epix::render::view::detail {
namespace {
using namespace ecs;

constexpr std::string_view view_shader = R"slang(
module epix.view;

namespace epix::view {
public struct View {
    public float4x4 clip_from_world;
    public float4x4 unjittered_clip_from_world;
    public float4x4 world_from_clip;
    public float4x4 world_from_view;
    public float4x4 view_from_world;
    public float4x4 clip_from_view;
    public float4x4 view_from_clip;
    public float3 world_position;
    public float exposure;
    public float4 viewport;
    public float4 main_pass_viewport;
    public float4 frustum[6];
    public float mip_bias;
    public uint frame_count;
    uint2 padding;
};
}
)slang";

struct ViewShaderLibrary {
    assets::Handle<shader::Shader> shader;
};

struct ViewUniformStaging {
    std::vector<std::byte> bytes;
    std::uint32_t frame_count = 0;
};

using ViewUniformInputs = Item<Entity,
                               const ExtractedView&,
                               Opt<const camera::ExtractedCamera&>,
                               Opt<const ::epix::camera::Frustum&>,
                               Opt<const ::epix::camera::MainPassResolutionOverride&>,
                               Opt<const camera::TemporalJitter&>,
                               Opt<const camera::MipBias&>>;

void prepare_view_uniforms(Commands commands,
                           Query<ViewUniformInputs> views,
                           Res<wgpu::Device> device,
                           Res<wgpu::Queue> queue,
                           Res<wgpu::Limits> limits,
                           ResMut<ViewUniforms> uniforms,
                           Local<ViewUniformStaging> staging) {
    const auto frame_count = staging->frame_count++;
    const auto rows        = views.iter();
    const auto view_count  = rows.size();
    if (view_count == 0) return;
    const std::size_t alignment =
        std::max(alignof(ViewUniform), static_cast<std::size_t>(limits->minUniformBufferOffsetAlignment));
    const std::size_t stride = (sizeof(ViewUniform) + alignment - 1) / alignment * alignment;
    const auto max_size = std::min<std::uint64_t>(limits->maxBufferSize, std::numeric_limits<std::uint32_t>::max());
    if (view_count > max_size / stride) {
        spdlog::error("[render.view] View uniform buffer exceeds the device or offset limit.");
        return;
    }
    const auto byte_count = view_count * stride;
    staging->bytes.resize(byte_count);
    // Allocate only when the existing capacity is insufficient; all views share one upload.
    if (!uniforms->buffer || uniforms->buffer.getSize() < byte_count) {
        const auto capacity = uniforms->buffer ? uniforms->buffer.getSize() : 0;
        const auto size     = std::max<std::uint64_t>(byte_count, std::min(max_size, capacity * 2));
        auto buffer = device->createBuffer(wgpu::BufferDescriptor{}
                                               .setLabel("view uniforms")
                                               .setSize(size)
                                               .setUsage(wgpu::BufferUsage::eUniform | wgpu::BufferUsage::eCopyDst));
        if (!buffer) {
            spdlog::error("[render.view] Failed to allocate the view uniform buffer.");
            return;
        }
        uniforms->buffer = std::move(buffer);
    }

    std::size_t offset = 0;
    for (auto&& [entity, view, camera, frustum, resolution, jitter, mip_bias] : rows) {
        const auto viewport = glm::vec4(view.viewport);
        auto main_viewport  = viewport;
        if (resolution) {
            main_viewport.z = static_cast<float>(resolution->get().size.x);
            main_viewport.w = static_cast<float>(resolution->get().size.y);
        }
        auto projection         = view.clip_from_view;
        const bool apply_jitter =
            jitter && jitter->get().offset != glm::vec2{0.f} && main_viewport.z > 0.f && main_viewport.w > 0.f;
        if (apply_jitter) jitter->get().jitter_projection(projection, {main_viewport.z, main_viewport.w});
        const auto& world_from_view = view.world_from_view.matrix;
        const auto view_from_world  = glm::inverse(world_from_view);
        const auto view_from_clip   = glm::inverse(projection);
        const auto unjittered       = view.clip_from_world.value_or(view.clip_from_view * view_from_world);
        ViewUniform uniform{
            .clip_from_world            = apply_jitter ? projection * view_from_world : unjittered,
            .unjittered_clip_from_world = unjittered,
            .world_from_clip            = !apply_jitter && view.clip_from_world ? glm::inverse(*view.clip_from_world)
                                                                                : world_from_view * view_from_clip,
            .world_from_view            = world_from_view,
            .view_from_world            = view_from_world,
            .clip_from_view             = projection,
            .view_from_clip             = view_from_clip,
            .world_position             = glm::vec3(world_from_view[3]),
            .exposure                   = camera ? camera->get().exposure : ::epix::camera::Exposure{}.exposure(),
            .viewport                   = viewport,
            .main_pass_viewport         = main_viewport,
            .frustum                    = {},
            .mip_bias                   = mip_bias ? mip_bias->get().bias : 0.f,
            .frame_count                = frame_count,
        };
        for (std::size_t i = 0; i < uniform.frustum.size(); ++i)
            uniform.frustum[i] = frustum ? frustum->get().planes[i].normal_d() : glm::vec4(0.f);
        std::memcpy(staging->bytes.data() + offset, &uniform, sizeof(uniform));
        commands.entity(entity).insert(ViewUniformOffset{static_cast<std::uint32_t>(offset)});
        offset += stride;
    }
    queue->writeBuffer(uniforms->buffer, 0, staging->bytes.data(), byte_count);
}
}  // namespace

void install_view_uniforms(app::App& main, app::App& target) {
    auto& world    = main.world_mut();
    auto& registry = world.resource_mut<assets::EmbeddedAssetRegistry>();
    registry.insert_asset_static("epix/shaders/view.slang", std::as_bytes(std::span{view_shader}));
    world.insert_resource(ViewShaderLibrary{
        world.resource<assets::AssetServer>().load<shader::Shader>("embedded://epix/shaders/view.slang")});
    target.world_mut().init_resource<ViewUniforms>();
    target.add_systems(Render, into(prepare_view_uniforms)
                                   .after(RenderSystems::Queue)
                                   .before(RenderSystems::Prepare)
                                   .set_name("prepare view uniforms"));
}
}  // namespace epix::render::view::detail
