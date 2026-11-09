// Cluster colours come from the actual PBR view buffers. Magenta marks an
// unexpected probe hit; this scene deliberately has no reflection probes.
#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/camera.hpp>
#include <epix/core_graph.hpp>
#include <epix/image.hpp>
#include <epix/input.hpp>
#include <epix/mesh.hpp>
#include <epix/pbr/material_plugin.hpp>
#include <epix/pbr/pbr_plugin.hpp>
#include <epix/pbr/point_light.hpp>
#include <epix/render.hpp>
#include <epix/sdl3/core.hpp>
#include <epix/sdl3/render.hpp>
#include <epix/time.hpp>
#include <epix/transform.hpp>
#include <epix/window.hpp>
#include <expected>
#include <span>
#include <string_view>
#include <tuple>
#include <variant>
#include <vector>

using namespace epix;
struct ClusterMaterial : pbr::Material<ClusterMaterial> {
    static shader::ShaderRef fragment_shader() {
        return shader::ShaderRef::from_str("embedded://examples/pbr_shared_helpers.slang");
    }
};
template <>
struct render::render_resource::AsBindGroup<ClusterMaterial> : render::render_resource::AsBindGroupBase {
    using Data = std::monostate;
    using Param = std::tuple<>;
    static constexpr std::string_view label() { return "PBR shared shader helpers"; }
    static Data bind_group_data(const ClusterMaterial&) { return {}; }
    static std::vector<wgpu::BindGroupLayoutEntry> layout_entries(const wgpu::Device&, bool) { return {}; }
    static std::expected<render::render_resource::UnpreparedBindGroup, render::render_resource::AsBindGroupError>
    unprepared_bind_group(const wgpu::Device&, const wgpu::BindGroupLayout&, const ClusterMaterial&, Param&, bool) {
        return render::render_resource::UnpreparedBindGroup{};
    }
};

namespace {
constexpr std::string_view fragment = R"slang(
import epix.utils;
import epix.clustered_forward;
import epix.light_probe;
import epix.forward_io;
import epix.mesh_view_bindings;
[shader("fragment")]
float4 fragment(epix::forward_io::VertexOutput input) : SV_Target {
    float view_z = mul(view.view_from_world,input.world_position).z;
    bool orthographic = view.clip_from_view[3][3] == 1.0;
    uint cluster = epix::clustered_forward::fragment_cluster_index(input.position.xy,view_z,orthographic);
    epix::clustered_forward::ClusterableObjectIndexRanges ranges =
        epix::clustered_forward::unpack_clusterable_object_index_ranges(cluster);
    epix::light_probe::LightProbeQueryResult probe =
        epix::light_probe::query_light_probe(input.world_position.xyz,false,ranges);
    if (probe.texture_index >= 0) return float4(1.0,0.0,1.0,1.0);
    uint seed = cluster;
    float r = epix::utils::rand_f(seed);
    float g = epix::utils::rand_f(seed);
    float b = epix::utils::rand_f(seed);
    return float4(float3(0.15) + 0.7 * float3(r,g,b),1.0);
}
)slang";
void setup(ecs::Commands commands, ecs::ResMut<assets::Assets<mesh::Mesh>> meshes,
           ecs::ResMut<assets::Assets<ClusterMaterial>> materials) {
    const auto panel = meshes->emplace(mesh::Cuboid(7.2f,3.6f,0.01f).mesh().build());
    commands.spawn(mesh::Mesh3d{panel}, pbr::MeshMaterial3d<ClusterMaterial>{materials->emplace(ClusterMaterial{})},
                   transform::Transform{});
    commands.spawn(camera::Camera3d{},
                   camera::Projection::orthographic(camera::OrthographicProjection{
                       .scaling_mode = camera::ScalingMode::FixedVertical{4.5f}}),
                   transform::Transform::from_xyz(0,0,6), core_graph::Tonemapping::None,
                   core_graph::DebandDither::Disabled);
    commands.spawn(pbr::PointLight{}, transform::Transform::from_xyz(0,2,3));
}
}
int main() {
    auto app = app::App::create();
    window::Window primary;
    primary.title = "PBR shared helpers: cluster colours and empty-probe fallback";
    primary.size = {1280,720};
    app.add_plugins(app::TaskPoolPlugin{},
        window::WindowPlugin{.primary_window = primary, .exit_condition = window::ExitCondition::OnPrimaryClosed},
        input::InputPlugin{}, time::TimePlugin{}, sdl3::SDL3Plugin{}, sdl3::SDL3RenderPlugin{},
        transform::TransformPlugin{}, camera::CameraPlugin{}, assets::AssetPlugin{}, image::ImagePlugin{},
        mesh::MeshPlugin{}, render::FrameCountPlugin{}, render::RenderPlugin{}, core_graph::CoreGraphPlugin{},
        pbr::MaterialPlugin<ClusterMaterial>{}, pbr::PbrPlugin{});
    app.resource_mut<assets::EmbeddedAssetRegistry>().insert_asset_static(
        "examples/pbr_shared_helpers.slang",std::as_bytes(std::span{fragment}));
    app.add_systems(app::Startup,ecs::into(setup));
    app.run();
}
