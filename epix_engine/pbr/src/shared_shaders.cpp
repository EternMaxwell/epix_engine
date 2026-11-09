#include "shared_shaders.hpp"

#include <epix/assets.hpp>
#include <epix/shader.hpp>
#include <array>
#include <span>
#include <string>
#include <string_view>

namespace epix::pbr::detail {
namespace {
struct SharedPbrShaderHandles {
    assets::Handle<shader::Shader> utils;
    assets::Handle<shader::Shader> clustered_forward;
    assets::Handle<shader::Shader> light_probe;
};

// Bevy 0.18 PbrPlugin's shared utility, clustering and probe query libraries.
constexpr std::string_view utils_source = R"slang(
module epix.utils;
import epix.maths;
namespace epix::utils {
public uint rand_u(inout uint state) {
    state = state * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}
public float rand_f(inout uint state) {
    state = state * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return float((word >> 22u) ^ word) * asfloat(0x2f800004u);
}
public float2 rand_vec2f(inout uint state) {
    float x = rand_f(state);
    float y = rand_f(state);
    return float2(x, y);
}
public uint rand_range_u(uint n, inout uint state) { return rand_u(state) % n; }
public float2 coords_to_viewport_uv(float2 position, float4 viewport) {
    return (position - viewport.xy) / viewport.zw;
}
public float2 octahedral_encode(float3 v) {
    float3 n = v / (abs(v.x) + abs(v.y) + abs(v.z));
    float2 wrap = (1.0 - abs(n.yx)) * select(n.xy > float2(0.0), float2(1.0), float2(-1.0));
    float2 xy = n.z >= 0.0 ? n.xy : wrap;
    return xy * 0.5 + 0.5;
}
public float3 octahedral_decode_signed(float2 v) {
    float3 n = float3(v, 1.0 - abs(v.x) - abs(v.y));
    float t = saturate(-n.z);
    float2 w = select(n.xy >= float2(0.0), float2(-t), float2(t));
    n = float3(n.xy + w, n.z);
    return normalize(n);
}
public float3 octahedral_decode(float2 v) { return octahedral_decode_signed(v * 2.0 - 1.0); }
public float interleaved_gradient_noise(float2 pixel_coordinates, uint frame) {
    float2 xy = pixel_coordinates + 5.588238 * float(frame % 64u);
    return frac(52.9829189 * frac(0.06711056 * xy.x + 0.00583715 * xy.y));
}
public float2 hammersley_2d(uint i, uint n) {
    float inv_n = 1.0 / float(n);
    float vdc = float(reversebits(i)) * 2.3283064365386963e-10;
    return float2(float(i) * inv_n, vdc);
}
public static const float2 SPIRAL_OFFSET_0_ = float2(-0.7071,  0.7071);
public static const float2 SPIRAL_OFFSET_1_ = float2(-0.0000, -0.8750);
public static const float2 SPIRAL_OFFSET_2_ = float2( 0.5303,  0.5303);
public static const float2 SPIRAL_OFFSET_3_ = float2(-0.6250, -0.0000);
public static const float2 SPIRAL_OFFSET_4_ = float2( 0.3536, -0.3536);
public static const float2 SPIRAL_OFFSET_5_ = float2(-0.0000,  0.3750);
public static const float2 SPIRAL_OFFSET_6_ = float2(-0.1768, -0.1768);
public static const float2 SPIRAL_OFFSET_7_ = float2( 0.1250,  0.0000);
public float3 sample_cosine_hemisphere(float3 normal, inout uint rng) {
    float cos_theta = 1.0 - 2.0 * rand_f(rng);
    float phi = epix::maths::PI_2 * rand_f(rng);
    float sin_theta = sqrt(max(1.0 - cos_theta * cos_theta, 0.0));
    return float3(normal.x + sin_theta * cos(phi), normal.y + sin_theta * sin(phi), normal.z + cos_theta);
}
public float3 sample_uniform_hemisphere(float3 normal, inout uint rng) {
    float cos_theta = rand_f(rng);
    float phi = epix::maths::PI_2 * rand_f(rng);
    float sin_theta = sqrt(max(1.0 - cos_theta * cos_theta, 0.0));
    return mul(epix::maths::orthonormalize(normal), float3(sin_theta * cos(phi), sin_theta * sin(phi), cos_theta));
}
public float uniform_hemisphere_inverse_pdf() { return epix::maths::PI_2; }
public float2 sample_disk(float disk_radius, inout uint rng) {
    float2 ab = 2.0 * rand_vec2f(rng) - 1.0;
    float a = ab.x;
    float b = ab.y;
    if (b == 0.0) b = 1.0;
    float phi;
    float r;
    if (a * a > b * b) {
        r = disk_radius * a;
        phi = (epix::maths::PI / 4.0) * (b / a);
    } else {
        r = disk_radius * b;
        phi = epix::maths::PI / 2.0 - (epix::maths::PI / 4.0) * (a / b);
    }
    return float2(r * cos(phi), r * sin(phi));
}
public float3 sample_cube_dir(float2 uv, uint face) {
    float2 uvc = 2.0 * uv - 1.0;
    float3 dir;
    switch (face) {
        case 0u: dir = float3(1.0, -uvc.y, -uvc.x); break;
        case 1u: dir = float3(-1.0, -uvc.y, uvc.x); break;
        case 2u: dir = float3(uvc.x, 1.0, uvc.y); break;
        case 3u: dir = float3(uvc.x, -1.0, -uvc.y); break;
        case 4u: dir = float3(uvc.x, -uvc.y, 1.0); break;
        case 5u: dir = float3(-uvc.x, -uvc.y, -1.0); break;
        default: dir = float3(0.0); break;
    }
    return normalize(dir);
}
public struct CubeUV {
    public float2 uv;
    public uint face;
};
public CubeUV dir_to_cube_uv(float3 dir) {
    float3 abs_dir = abs(dir);
    uint face = 0u;
    float2 uv = float2(0.0);
    if (abs_dir.x >= abs_dir.y && abs_dir.x >= abs_dir.z) {
        if (dir.x > 0.0) { face = 0u; uv = float2(-dir.z, -dir.y) / dir.x; }
        else { face = 1u; uv = float2(dir.z, -dir.y) / abs_dir.x; }
    } else if (abs_dir.y >= abs_dir.x && abs_dir.y >= abs_dir.z) {
        if (dir.y > 0.0) { face = 2u; uv = float2(dir.x, dir.z) / dir.y; }
        else { face = 3u; uv = float2(dir.x, -dir.z) / abs_dir.y; }
    } else {
        if (dir.z > 0.0) { face = 4u; uv = float2(dir.x, -dir.y) / dir.z; }
        else { face = 5u; uv = float2(-dir.x, -dir.y) / abs_dir.z; }
    }
    return {uv * 0.5 + 0.5, face};
}
public float4 porter_duff_over(float4 bg, float4 fg) {
    return float4(lerp(bg.rgb * bg.a, fg.rgb, fg.a), bg.a + fg.a * (1.0 - bg.a));
}
}
)slang";
constexpr std::string_view clustered_forward_source = R"slang(
module epix.clustered_forward;
import epix.mesh_view_bindings;
import epix.utils;
import epix.maths;
import epix.color_operations;
namespace epix::clustered_forward {
public struct ClusterableObjectIndexRanges {
    public uint first_point_light_index_offset;
    public uint first_spot_light_index_offset;
    public uint first_reflection_probe_index_offset;
    public uint first_irradiance_volume_index_offset;
    public uint first_decal_offset;
    public uint last_clusterable_object_index_offset;
};
public static const uint CLUSTER_COUNT_SIZE = 9u;
public uint view_z_to_z_slice(float view_z, bool is_orthographic) {
    uint z_slice = 0u;
    if (is_orthographic) {
        z_slice = uint(floor((view_z - lights.cluster_factors.z) *
                            lights.cluster_factors.w));
    } else {
        z_slice = uint(log(-view_z) * lights.cluster_factors.z -
                       lights.cluster_factors.w + 1.0);
    }
    return min(z_slice, lights.cluster_dimensions.z - 1u);
}
public uint fragment_cluster_index(float2 frag_coord, float view_z, bool is_orthographic) {
    uint2 xy = uint2(floor((frag_coord - view.viewport.xy) *
                          lights.cluster_factors.xy));
    uint z_slice = view_z_to_z_slice(view_z, is_orthographic);
    return min((xy.y * lights.cluster_dimensions.x + xy.x) *
                   lights.cluster_dimensions.z + z_slice,
               lights.cluster_dimensions.w - 1u);
}
public ClusterableObjectIndexRanges unpack_clusterable_object_index_ranges(uint cluster_index) {
#if AVAILABLE_STORAGE_BUFFER_BINDINGS >= 3
    uint4 a = cluster_offsets_and_counts[cluster_index * 2u];
    uint4 b = cluster_offsets_and_counts[cluster_index * 2u + 1u];
    uint point_offset = a.x;
    uint spot_offset = point_offset + a.y;
    uint reflection_offset = spot_offset + a.z;
    uint irradiance_offset = reflection_offset + a.w;
    uint decal_offset = irradiance_offset + b.x;
    uint last_offset = decal_offset + b.y;
    return {point_offset, spot_offset, reflection_offset, irradiance_offset, decal_offset, last_offset};
#else
    uint raw = cluster_offsets_and_counts.data[cluster_index >> 2u][cluster_index & 3u];
    uint3 offsets = uint3((raw >> (CLUSTER_COUNT_SIZE * 2u)) & ((1u << (32u - CLUSTER_COUNT_SIZE * 2u)) - 1u),
                         (raw >> CLUSTER_COUNT_SIZE) & ((1u << CLUSTER_COUNT_SIZE) - 1u),
                         raw & ((1u << CLUSTER_COUNT_SIZE) - 1u));
    uint a = offsets.x;
    uint b = a + offsets.y;
    uint c = b + offsets.z;
    return {a, b, c, c, c, c};
#endif
}
public uint get_clusterable_object_id(uint index) {
#if AVAILABLE_STORAGE_BUFFER_BINDINGS >= 3
    return clusterable_object_index_lists[index];
#else
    uint indices = clusterable_object_index_lists.data[index >> 4u][(index >> 2u) & 3u];
    return (indices >> (8u * (index & 3u))) & 255u;
#endif
}
public float4 cluster_debug_visualization(float4 input_color, float view_z, bool is_orthographic,
                                          ClusterableObjectIndexRanges ranges, uint cluster_index) {
    float4 output_color = input_color;
#ifdef CLUSTERED_FORWARD_DEBUG_Z_SLICES
    {
        float alpha = 0.1;
        uint z_slice = view_z_to_z_slice(view_z, is_orthographic);
        if ((z_slice & 1u) == 1u) z_slice += lights.cluster_dimensions.z / 2u;
        float3 hsv = float3(float(z_slice) / float(lights.cluster_dimensions.z + 1u) *
                                epix::maths::PI_2, 1.0, 0.5);
        float3 color = epix::color_operations::hsv_to_rgb(hsv);
        output_color = float4((1.0 - alpha) * output_color.rgb + alpha * color, output_color.a);
    }
#endif
#ifdef CLUSTERED_FORWARD_DEBUG_CLUSTER_COMPLEXITY
    {
        float alpha = 0.1;
        uint count = ranges.first_reflection_probe_index_offset - ranges.first_point_light_index_offset;
        output_color.r = (1.0 - alpha) * output_color.r + alpha * smoothstep(0.0, 64.0, float(count));
        output_color.g = (1.0 - alpha) * output_color.g + alpha * (1.0 - smoothstep(0.0, 64.0, float(count)));
    }
#endif
#ifdef CLUSTERED_FORWARD_DEBUG_CLUSTER_COHERENCY
    {
        float alpha = 0.1;
        uint rng = cluster_index;
        float3 hsv = float3(epix::utils::rand_f(rng) * epix::maths::PI_2, 1.0, 0.5);
        float3 color = epix::color_operations::hsv_to_rgb(hsv);
        output_color = float4((1.0 - alpha) * output_color.rgb + alpha * color, output_color.a);
    }
#endif
    return output_color;
}
}
)slang";
constexpr std::string_view light_probe_source = R"slang(
module epix.light_probe;
import epix.clustered_forward;
import epix.mesh_view_bindings;
import epix.mesh_view_types;
namespace epix::light_probe {
public struct LightProbeQueryResult {
    public int texture_index;
    public float intensity;
    public float4x4 light_from_world;
    public bool affects_lightmapped_mesh_diffuse;
};
public float4x4 transpose_affine_matrix(float4 matrix[3]) {
    // Native constructs four columns and transposes them. Slang takes rows.
    return float4x4(matrix[0], matrix[1], matrix[2], float4(0.0, 0.0, 0.0, 1.0));
}
public LightProbeQueryResult query_light_probe(float3 world_position, bool is_irradiance_volume,
    inout epix::clustered_forward::ClusterableObjectIndexRanges ranges) {
    LightProbeQueryResult result = (LightProbeQueryResult)0;
    result.texture_index = -1;
#if AVAILABLE_STORAGE_BUFFER_BINDINGS >= 3
    uint start_offset;
    uint end_offset;
    if (is_irradiance_volume) {
        start_offset = ranges.first_irradiance_volume_index_offset;
        end_offset = ranges.first_decal_offset;
    } else {
        start_offset = ranges.first_reflection_probe_index_offset;
        end_offset = ranges.first_irradiance_volume_index_offset;
    }
    for (uint offset = start_offset; offset < end_offset && result.texture_index < 0; ++offset) {
        int index = int(epix::clustered_forward::get_clusterable_object_id(offset));
#else
    int count = is_irradiance_volume ? light_probes.irradiance_volume_count :
                                     light_probes.reflection_probe_count;
    for (int index = 0; index < count && result.texture_index < 0; ++index) {
#endif
        epix::mesh_view_types::LightProbe probe;
        if (is_irradiance_volume) probe = light_probes.irradiance_volumes[index];
        else probe = light_probes.reflection_probes[index];
        float4x4 light_from_world = transpose_affine_matrix(probe.light_from_world_transposed);
        float3 position = mul(light_from_world, float4(world_position, 1.0)).xyz;
        if (all(abs(position) <= float3(0.5))) {
            result.texture_index = probe.cubemap_index;
            result.intensity = probe.intensity;
            result.light_from_world = light_from_world;
            result.affects_lightmapped_mesh_diffuse = probe.affects_lightmapped_mesh_diffuse != 0u;
#if AVAILABLE_STORAGE_BUFFER_BINDINGS >= 3
            break;
#endif
        }
    }
    return result;
}
}
)slang";

std::span<const std::byte> bytes(std::string_view source) {
    return {reinterpret_cast<const std::byte*>(source.data()), source.size()};
}
}  // namespace

void register_shared_pbr_shaders(ecs::World& world) {
    auto registry = world.get_resource_mut<assets::EmbeddedAssetRegistry>();
    auto server = world.get_resource<assets::AssetServer>();
    if (!registry || !server) return;
    registry->get().insert_asset_static("pbr/utils.slang", bytes(utils_source));
    registry->get().insert_asset_static("pbr/clustered_forward.slang", bytes(clustered_forward_source));
    registry->get().insert_asset_static("pbr/light_probe.slang", bytes(light_probe_source));
    const auto load = [&](std::string_view path) {
        return server->get().load<shader::Shader>(std::string("embedded://") + std::string(path));
    };
    world.insert_resource(SharedPbrShaderHandles{
        load("pbr/utils.slang"), load("pbr/clustered_forward.slang"), load("pbr/light_probe.slang")});
}
}  // namespace epix::pbr::detail
