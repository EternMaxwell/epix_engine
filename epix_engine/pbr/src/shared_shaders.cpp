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
    assets::Handle<shader::Shader> shadow_sampling;
    assets::Handle<shader::Shader> shadows;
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


// Bevy 0.18 shared shadow filters and point/spot/directional fetch helpers.
constexpr std::string_view shadow_sampling_source = R"slang(
module epix.shadow_sampling;
import epix.mesh_view_bindings;
import epix.maths;
import epix.utils;
namespace epix::shadow_sampling {
public static const float SPOT_SHADOW_TEXEL_SIZE = 0.0134277345;
public static const float POINT_SHADOW_SCALE = 0.003;
public static const float POINT_SHADOW_TEMPORAL_OFFSET_SCALE = 0.5;
public static const float2 D3D_SAMPLE_POINT_POSITIONS[8] = {
    float2(0.125,-0.375),float2(-0.125,0.375),float2(0.625,0.125),float2(-0.375,-0.625),
    float2(-0.625,0.625),float2(-0.875,-0.125),float2(0.375,0.875),float2(0.875,-0.875)};
public static const float D3D_SAMPLE_POINT_COEFFS[8] = {
    0.157112,0.157112,0.138651,0.130251,0.114946,0.114946,0.107982,0.079001};
float2 directional_shadow_dimensions() {
    uint width,height;
#ifdef NO_ARRAY_TEXTURES_SUPPORT
    directional_shadow_textures.GetDimensions(width,height);
#else
    uint layers;
    directional_shadow_textures.GetDimensions(width,height,layers);
#endif
    return float2(width,height);
}
public float sample_shadow_map_hardware(float2 local,float depth,int array_index) {
#ifdef NO_ARRAY_TEXTURES_SUPPORT
    return directional_shadow_textures.SampleCmp(directional_shadow_textures_comparison_sampler,local,depth);
#else
    return directional_shadow_textures.SampleCmpLevelZero(directional_shadow_textures_comparison_sampler,float3(local,float(array_index)),depth);
#endif
}
public float2 search_for_blockers_in_shadow_map_hardware(float2 local,float depth,int array_index) {
#ifdef WEBGL2
    return float2(0.0);
#else
#ifdef PCSS_SAMPLERS_AVAILABLE
#ifdef NO_ARRAY_TEXTURES_SUPPORT
    float sampled_depth = directional_shadow_textures.SampleLevel(directional_shadow_textures_linear_sampler,local,0.0);
#else
    float sampled_depth = directional_shadow_textures.SampleLevel(directional_shadow_textures_linear_sampler,float3(local,float(array_index)),0.0);
#endif
    return sampled_depth >= depth ? float2(sampled_depth,1.0) : float2(0.0);
#else
    return float2(0.0);
#endif
#endif
}
public float sample_shadow_map_castano_thirteen(float2 local,float depth,int array_index) {
    float2 size = directional_shadow_dimensions();
    float2 inverse_size = 1.0 / size;
    float2 uv = local * size;
    float2 base_uv = floor(uv + 0.5);
    float s = uv.x + 0.5 - base_uv.x;
    float t = uv.y + 0.5 - base_uv.y;
    base_uv -= 0.5;
    base_uv *= inverse_size;
    float uw0 = 4.0 - 3.0 * s;
    float uw1 = 7.0;
    float uw2 = 1.0 + 3.0 * s;
    float u0 = (3.0 - 2.0 * s) / uw0 - 2.0;
    float u1 = (3.0 + s) / uw1;
    float u2 = s / uw2 + 2.0;
    float vw0 = 4.0 - 3.0 * t;
    float vw1 = 7.0;
    float vw2 = 1.0 + 3.0 * t;
    float v0 = (3.0 - 2.0 * t) / vw0 - 2.0;
    float v1 = (3.0 + t) / vw1;
    float v2 = t / vw2 + 2.0;
    float sum = 0.0;
    sum += uw0 * vw0 * sample_shadow_map_hardware(base_uv + float2(u0,v0) * inverse_size,depth,array_index);
    sum += uw1 * vw0 * sample_shadow_map_hardware(base_uv + float2(u1,v0) * inverse_size,depth,array_index);
    sum += uw2 * vw0 * sample_shadow_map_hardware(base_uv + float2(u2,v0) * inverse_size,depth,array_index);
    sum += uw0 * vw1 * sample_shadow_map_hardware(base_uv + float2(u0,v1) * inverse_size,depth,array_index);
    sum += uw1 * vw1 * sample_shadow_map_hardware(base_uv + float2(u1,v1) * inverse_size,depth,array_index);
    sum += uw2 * vw1 * sample_shadow_map_hardware(base_uv + float2(u2,v1) * inverse_size,depth,array_index);
    sum += uw0 * vw2 * sample_shadow_map_hardware(base_uv + float2(u0,v2) * inverse_size,depth,array_index);
    sum += uw1 * vw2 * sample_shadow_map_hardware(base_uv + float2(u1,v2) * inverse_size,depth,array_index);
    sum += uw2 * vw2 * sample_shadow_map_hardware(base_uv + float2(u2,v2) * inverse_size,depth,array_index);
    return sum * (1.0 / 144.0);
}
public float map(float min1,float max1,float min2,float max2,float value) {
    return min2 + (value - min1) * (max2 - min2) / (max1 - min1);
}
public float2x2 random_rotation_matrix(float2 scale,bool temporal) {
    float angle = 2.0 * epix::maths::PI * epix::utils::interleaved_gradient_noise(scale,temporal?globals.frame_count:1u);
    float2 m = float2(sin(angle),cos(angle));
    return float2x2(m.y,m.x,-m.x,m.y);
}
public float2 calculate_uv_offset_scale_jimenez_fourteen(float texel_size,float blur_size) {
    float2 size = directional_shadow_dimensions();
    float f = map(0.00390625,0.022949219,0.015,0.035,texel_size);
    return f * blur_size / (texel_size * size);
}
public float sample_shadow_map_jimenez_fourteen(float2 local,float depth,int array_index,
    float texel_size,float blur_size,bool temporal) {
    float2 size = directional_shadow_dimensions();
    float2x2 rotation = random_rotation_matrix(local * size,temporal);
    float2 scale = calculate_uv_offset_scale_jimenez_fourteen(texel_size,blur_size);
    float2 offset0 = mul(rotation,epix::utils::SPIRAL_OFFSET_0_) * scale;
    float2 offset1 = mul(rotation,epix::utils::SPIRAL_OFFSET_1_) * scale;
    float2 offset2 = mul(rotation,epix::utils::SPIRAL_OFFSET_2_) * scale;
    float2 offset3 = mul(rotation,epix::utils::SPIRAL_OFFSET_3_) * scale;
    float2 offset4 = mul(rotation,epix::utils::SPIRAL_OFFSET_4_) * scale;
    float2 offset5 = mul(rotation,epix::utils::SPIRAL_OFFSET_5_) * scale;
    float2 offset6 = mul(rotation,epix::utils::SPIRAL_OFFSET_6_) * scale;
    float2 offset7 = mul(rotation,epix::utils::SPIRAL_OFFSET_7_) * scale;
    float sum = 0.0;
    sum += sample_shadow_map_hardware(local + offset0,depth,array_index);
    sum += sample_shadow_map_hardware(local + offset1,depth,array_index);
    sum += sample_shadow_map_hardware(local + offset2,depth,array_index);
    sum += sample_shadow_map_hardware(local + offset3,depth,array_index);
    sum += sample_shadow_map_hardware(local + offset4,depth,array_index);
    sum += sample_shadow_map_hardware(local + offset5,depth,array_index);
    sum += sample_shadow_map_hardware(local + offset6,depth,array_index);
    sum += sample_shadow_map_hardware(local + offset7,depth,array_index);
    return sum / 8.0;
}
public float search_for_blockers_in_shadow_map(float2 local,float depth,int array_index,float texel_size,float search_size) {
    float2 scale = search_size / (texel_size * directional_shadow_dimensions());
    float2 sum = float2(0.0);
    sum += search_for_blockers_in_shadow_map_hardware(local + D3D_SAMPLE_POINT_POSITIONS[0] * scale,depth,array_index);
    sum += search_for_blockers_in_shadow_map_hardware(local + D3D_SAMPLE_POINT_POSITIONS[1] * scale,depth,array_index);
    sum += search_for_blockers_in_shadow_map_hardware(local + D3D_SAMPLE_POINT_POSITIONS[2] * scale,depth,array_index);
    sum += search_for_blockers_in_shadow_map_hardware(local + D3D_SAMPLE_POINT_POSITIONS[3] * scale,depth,array_index);
    sum += search_for_blockers_in_shadow_map_hardware(local + D3D_SAMPLE_POINT_POSITIONS[4] * scale,depth,array_index);
    sum += search_for_blockers_in_shadow_map_hardware(local + D3D_SAMPLE_POINT_POSITIONS[5] * scale,depth,array_index);
    sum += search_for_blockers_in_shadow_map_hardware(local + D3D_SAMPLE_POINT_POSITIONS[6] * scale,depth,array_index);
    sum += search_for_blockers_in_shadow_map_hardware(local + D3D_SAMPLE_POINT_POSITIONS[7] * scale,depth,array_index);
    if (sum.y == 0.0) return 0.0;
    return sum.x / sum.y;
}
public float sample_shadow_map(float2 local,float depth,int array_index,float texel_size) {
#ifdef SHADOW_FILTER_METHOD_GAUSSIAN
    return sample_shadow_map_castano_thirteen(local,depth,array_index);
#elif defined(SHADOW_FILTER_METHOD_TEMPORAL)
    return sample_shadow_map_jimenez_fourteen(local,depth,array_index,texel_size,1.0,true);
#elif defined(SHADOW_FILTER_METHOD_HARDWARE_2X2)
    return sample_shadow_map_hardware(local,depth,array_index);
#else
    // Preserve native's diagnostic default when no filter method is selected.
    return 0.0;
#endif
}
public float sample_shadow_map_pcss(float2 local,float depth,int array_index,float texel_size,float light_size) {
    float blocker = search_for_blockers_in_shadow_map(local,depth,array_index,texel_size,light_size);
    float blur_size = max((blocker - depth) * light_size / depth,0.5);
#ifdef SHADOW_FILTER_METHOD_TEMPORAL
    return sample_shadow_map_jimenez_fourteen(local,depth,array_index,texel_size,blur_size,true);
#else
    return sample_shadow_map_jimenez_fourteen(local,depth,array_index,texel_size,blur_size,false);
#endif
}
public float sample_shadow_cubemap_hardware(float3 local,float depth,uint light_id) {
#ifdef NO_CUBE_ARRAY_TEXTURES_SUPPORT
    return point_shadow_textures.SampleCmp(point_shadow_textures_comparison_sampler,local,depth);
#else
    return point_shadow_textures.SampleCmpLevelZero(point_shadow_textures_comparison_sampler,float4(local,float(light_id)),depth);
#endif
}
public float2 search_for_blockers_in_shadow_cubemap_hardware(float3 local,float depth,uint light_id) {
#ifdef WEBGL2
    return float2(0.0);
#else
#ifdef PCSS_SAMPLERS_AVAILABLE
#ifdef NO_CUBE_ARRAY_TEXTURES_SUPPORT
    float sampled_depth = point_shadow_textures.Sample(point_shadow_textures_linear_sampler,local);
#else
    float sampled_depth = point_shadow_textures.Sample(point_shadow_textures_linear_sampler,float4(local,float(light_id)));
#endif
    return sampled_depth >= depth ? float2(sampled_depth,1.0) : float2(0.0);
#else
    return float2(0.0);
#endif
#endif
}
public float sample_shadow_cubemap_at_offset(float2 position,float coeff,float3 x_basis,float3 y_basis,
    float3 local,float depth,uint light_id) {
    return sample_shadow_cubemap_hardware(local + position.x * x_basis + position.y * y_basis,depth,light_id) * coeff;
}
public float2 search_for_blockers_in_shadow_cubemap_at_offset(float2 position,float3 x_basis,float3 y_basis,
    float3 local,float depth,uint light_id) {
    return search_for_blockers_in_shadow_cubemap_hardware(local + position.x * x_basis + position.y * y_basis,depth,light_id);
}
void cubemap_basis(float3 local,float scale,float distance_to_light,out float3 x_basis,out float3 y_basis) {
    float3x3 basis = epix::maths::orthonormalize(normalize(local)) * scale * distance_to_light;
    // WGSL basis[0]/basis[1] select columns; Slang indexes rows first.
    x_basis = float3(basis[0][0],basis[1][0],basis[2][0]);
    y_basis = float3(basis[0][1],basis[1][1],basis[2][1]);
}
public float sample_shadow_cubemap_gaussian(float3 local,float depth,float scale,float distance_to_light,uint light_id) {
    float3 x_basis,y_basis;
    cubemap_basis(local,scale,distance_to_light,x_basis,y_basis);
    float sum = 0.0;
    sum += sample_shadow_cubemap_at_offset(D3D_SAMPLE_POINT_POSITIONS[0],D3D_SAMPLE_POINT_COEFFS[0],x_basis,y_basis,local,depth,light_id);
    sum += sample_shadow_cubemap_at_offset(D3D_SAMPLE_POINT_POSITIONS[1],D3D_SAMPLE_POINT_COEFFS[1],x_basis,y_basis,local,depth,light_id);
    sum += sample_shadow_cubemap_at_offset(D3D_SAMPLE_POINT_POSITIONS[2],D3D_SAMPLE_POINT_COEFFS[2],x_basis,y_basis,local,depth,light_id);
    sum += sample_shadow_cubemap_at_offset(D3D_SAMPLE_POINT_POSITIONS[3],D3D_SAMPLE_POINT_COEFFS[3],x_basis,y_basis,local,depth,light_id);
    sum += sample_shadow_cubemap_at_offset(D3D_SAMPLE_POINT_POSITIONS[4],D3D_SAMPLE_POINT_COEFFS[4],x_basis,y_basis,local,depth,light_id);
    sum += sample_shadow_cubemap_at_offset(D3D_SAMPLE_POINT_POSITIONS[5],D3D_SAMPLE_POINT_COEFFS[5],x_basis,y_basis,local,depth,light_id);
    sum += sample_shadow_cubemap_at_offset(D3D_SAMPLE_POINT_POSITIONS[6],D3D_SAMPLE_POINT_COEFFS[6],x_basis,y_basis,local,depth,light_id);
    sum += sample_shadow_cubemap_at_offset(D3D_SAMPLE_POINT_POSITIONS[7],D3D_SAMPLE_POINT_COEFFS[7],x_basis,y_basis,local,depth,light_id);
    return sum;
}
public float sample_shadow_cubemap_jittered(float3 local,float depth,float scale,float distance_to_light,uint light_id,bool temporal) {
    float3 x_basis,y_basis;
    cubemap_basis(local,scale,distance_to_light,x_basis,y_basis);
    float2x2 rotation = random_rotation_matrix(float2(1.0),temporal);
    float2 offset0 = mul(rotation,epix::utils::SPIRAL_OFFSET_0_) * POINT_SHADOW_TEMPORAL_OFFSET_SCALE;
    float2 offset1 = mul(rotation,epix::utils::SPIRAL_OFFSET_1_) * POINT_SHADOW_TEMPORAL_OFFSET_SCALE;
    float2 offset2 = mul(rotation,epix::utils::SPIRAL_OFFSET_2_) * POINT_SHADOW_TEMPORAL_OFFSET_SCALE;
    float2 offset3 = mul(rotation,epix::utils::SPIRAL_OFFSET_3_) * POINT_SHADOW_TEMPORAL_OFFSET_SCALE;
    float2 offset4 = mul(rotation,epix::utils::SPIRAL_OFFSET_4_) * POINT_SHADOW_TEMPORAL_OFFSET_SCALE;
    float2 offset5 = mul(rotation,epix::utils::SPIRAL_OFFSET_5_) * POINT_SHADOW_TEMPORAL_OFFSET_SCALE;
    float2 offset6 = mul(rotation,epix::utils::SPIRAL_OFFSET_6_) * POINT_SHADOW_TEMPORAL_OFFSET_SCALE;
    float2 offset7 = mul(rotation,epix::utils::SPIRAL_OFFSET_7_) * POINT_SHADOW_TEMPORAL_OFFSET_SCALE;
    float sum = 0.0;
    sum += sample_shadow_cubemap_at_offset(offset0,0.125,x_basis,y_basis,local,depth,light_id);
    sum += sample_shadow_cubemap_at_offset(offset1,0.125,x_basis,y_basis,local,depth,light_id);
    sum += sample_shadow_cubemap_at_offset(offset2,0.125,x_basis,y_basis,local,depth,light_id);
    sum += sample_shadow_cubemap_at_offset(offset3,0.125,x_basis,y_basis,local,depth,light_id);
    sum += sample_shadow_cubemap_at_offset(offset4,0.125,x_basis,y_basis,local,depth,light_id);
    sum += sample_shadow_cubemap_at_offset(offset5,0.125,x_basis,y_basis,local,depth,light_id);
    sum += sample_shadow_cubemap_at_offset(offset6,0.125,x_basis,y_basis,local,depth,light_id);
    sum += sample_shadow_cubemap_at_offset(offset7,0.125,x_basis,y_basis,local,depth,light_id);
    return sum;
}
public float sample_shadow_cubemap(float3 local,float distance_to_light,float depth,uint light_id) {
#ifdef SHADOW_FILTER_METHOD_GAUSSIAN
    return sample_shadow_cubemap_gaussian(local,depth,POINT_SHADOW_SCALE,distance_to_light,light_id);
#elif defined(SHADOW_FILTER_METHOD_TEMPORAL)
    return sample_shadow_cubemap_jittered(local,depth,POINT_SHADOW_SCALE,distance_to_light,light_id,true);
#elif defined(SHADOW_FILTER_METHOD_HARDWARE_2X2)
    return sample_shadow_cubemap_hardware(local,depth,light_id);
#else
    return 0.0;
#endif
}
public float search_for_blockers_in_shadow_cubemap(float3 local,float depth,float scale,float distance_to_light,uint light_id) {
    float3 x_basis,y_basis;
    cubemap_basis(local,scale,distance_to_light,x_basis,y_basis);
    float2 sum = float2(0.0);
    sum += search_for_blockers_in_shadow_cubemap_at_offset(D3D_SAMPLE_POINT_POSITIONS[0],x_basis,y_basis,local,depth,light_id);
    sum += search_for_blockers_in_shadow_cubemap_at_offset(D3D_SAMPLE_POINT_POSITIONS[1],x_basis,y_basis,local,depth,light_id);
    sum += search_for_blockers_in_shadow_cubemap_at_offset(D3D_SAMPLE_POINT_POSITIONS[2],x_basis,y_basis,local,depth,light_id);
    sum += search_for_blockers_in_shadow_cubemap_at_offset(D3D_SAMPLE_POINT_POSITIONS[3],x_basis,y_basis,local,depth,light_id);
    sum += search_for_blockers_in_shadow_cubemap_at_offset(D3D_SAMPLE_POINT_POSITIONS[4],x_basis,y_basis,local,depth,light_id);
    sum += search_for_blockers_in_shadow_cubemap_at_offset(D3D_SAMPLE_POINT_POSITIONS[5],x_basis,y_basis,local,depth,light_id);
    sum += search_for_blockers_in_shadow_cubemap_at_offset(D3D_SAMPLE_POINT_POSITIONS[6],x_basis,y_basis,local,depth,light_id);
    sum += search_for_blockers_in_shadow_cubemap_at_offset(D3D_SAMPLE_POINT_POSITIONS[7],x_basis,y_basis,local,depth,light_id);
    if (sum.y == 0.0) return 0.0;
    return sum.x / sum.y;
}
public float sample_shadow_cubemap_pcss(float3 local,float distance_to_light,float depth,uint light_id,float light_size) {
    float blocker = search_for_blockers_in_shadow_cubemap(local,depth,light_size,distance_to_light,light_id);
    float blur_size = max((blocker - depth) * light_size / depth,0.5);
#ifdef SHADOW_FILTER_METHOD_TEMPORAL
    return sample_shadow_cubemap_jittered(local,depth,POINT_SHADOW_SCALE * blur_size,distance_to_light,light_id,true);
#else
    return sample_shadow_cubemap_jittered(local,depth,POINT_SHADOW_SCALE * blur_size,distance_to_light,light_id,false);
#endif
}
}
)slang";

constexpr std::string_view shadows_source = R"slang(
module epix.shadows;
import epix.mesh_view_types;
import epix.mesh_view_bindings;
import epix.shadow_sampling;
import epix.maths;
import epix.color_operations;
namespace epix::shadows {
public static const float3 flip_z = float3(1.0, 1.0, -1.0);
epix::mesh_view_types::ClusterableObject light_object(uint light_id) {
#if AVAILABLE_STORAGE_BUFFER_BINDINGS >= 3
    return clusterable_objects[light_id];
#else
    return clusterable_objects.data[light_id];
#endif
}
public float fetch_point_shadow(uint light_id, float4 frag_position, float3 surface_normal) {
    epix::mesh_view_types::ClusterableObject light = light_object(light_id);
    float3 surface_to_light = light.position_radius.xyz - frag_position.xyz;
    float3 absolute = abs(surface_to_light);
    float distance_to_light = max(absolute.x, max(absolute.y, absolute.z));
    float3 normal_offset = light.shadow_normal_bias * distance_to_light * surface_normal.xyz;
    float3 depth_offset = light.shadow_depth_bias * normalize(surface_to_light.xyz);
    float3 offset_position = frag_position.xyz + normal_offset + depth_offset;
    float3 frag_ls = offset_position.xyz - light.position_radius.xyz;
    float3 abs_ls = abs(frag_ls);
    float major_axis = max(abs_ls.x, max(abs_ls.y, abs_ls.z));
    float2 zw = -major_axis * light.light_custom_data.xy + light.light_custom_data.zw;
    float depth = zw.x / zw.y;
    if (light.soft_shadow_size > 0.0) return epix::shadow_sampling::sample_shadow_cubemap_pcss(
        frag_ls * flip_z, distance_to_light, depth, light_id, light.soft_shadow_size);
    return epix::shadow_sampling::sample_shadow_cubemap(frag_ls * flip_z, distance_to_light, depth, light_id);
}
public float fetch_spot_shadow(uint light_id, float4 frag_position, float3 surface_normal, float near_z) {
    epix::mesh_view_types::ClusterableObject light = light_object(light_id);
    float3 surface_to_light = light.position_radius.xyz - frag_position.xyz;
    float3 spot_dir = float3(light.light_custom_data.x, 0.0, light.light_custom_data.y);
    spot_dir.y = sqrt(max(0.0, 1.0 - spot_dir.x * spot_dir.x - spot_dir.z * spot_dir.z));
    if ((light.flags & epix::mesh_view_types::POINT_LIGHT_FLAGS_SPOT_LIGHT_Y_NEGATIVE) != 0u) spot_dir.y = -spot_dir.y;
    float3 fwd = -spot_dir;
    float distance_to_light = dot(fwd, surface_to_light);
    float3 offset_position = -surface_to_light + light.shadow_depth_bias * normalize(surface_to_light) +
        surface_normal.xyz * light.shadow_normal_bias * distance_to_light;
    float3x3 light_inv_rot = epix::maths::orthonormalize(fwd);
    float3 projected = mul(offset_position, light_inv_rot);
    float f_div_minus_z = 1.0 / (light.spot_light_tan_angle * -projected.z);
    float2 shadow_uv = projected.xy * f_div_minus_z * float2(0.5, -0.5) + float2(0.5, 0.5);
    float depth = near_z / -projected.z;
    int array_index = int(light_id) + lights.spot_light_shadowmap_offset;
    if (light.soft_shadow_size > 0.0) return epix::shadow_sampling::sample_shadow_map_pcss(
        shadow_uv, depth, array_index, epix::shadow_sampling::SPOT_SHADOW_TEXEL_SIZE, light.soft_shadow_size);
    return epix::shadow_sampling::sample_shadow_map(shadow_uv, depth, array_index, epix::shadow_sampling::SPOT_SHADOW_TEXEL_SIZE);
}
public uint get_cascade_index(uint light_id, float view_z) {
    epix::mesh_view_types::DirectionalLight light = lights.directional_lights[light_id];
    for (uint i = 0u; i < light.num_cascades; ++i) if (-view_z < light.cascades[i].far_bound) return i;
    return light.num_cascades;
}
public float4 world_to_directional_light_local(uint light_id, uint cascade_index, float4 offset_position) {
    epix::mesh_view_types::DirectionalLight light = lights.directional_lights[light_id];
    epix::mesh_view_types::DirectionalCascade cascade = light.cascades[cascade_index];
    float4 clip = mul(cascade.clip_from_world, offset_position);
    if (clip.w <= 0.0) return float4(0.0);
    float3 ndc = clip.xyz / clip.w;
    if (any(ndc.xy < float2(-1.0)) || ndc.z < 0.0 || any(ndc > float3(1.0))) return float4(0.0);
    float2 uv = ndc.xy * float2(0.5, -0.5) + float2(0.5, 0.5);
    return float4(uv, ndc.z, 1.0);
}
public float sample_directional_cascade(uint light_id, uint cascade_index, float4 frag_position, float3 surface_normal) {
    epix::mesh_view_types::DirectionalLight light = lights.directional_lights[light_id];
    epix::mesh_view_types::DirectionalCascade cascade = light.cascades[cascade_index];
    float3 normal_offset = light.shadow_normal_bias * cascade.texel_size * surface_normal.xyz;
    float3 depth_offset = light.shadow_depth_bias * light.direction_to_light.xyz;
    float4 offset_position = float4(frag_position.xyz + normal_offset + depth_offset, frag_position.w);
    float4 local = world_to_directional_light_local(light_id, cascade_index, offset_position);
    if (local.w == 0.0) return 1.0;
    int array_index = int(light.depth_texture_base_index + cascade_index);
    if (light.soft_shadow_size > 0.0) return epix::shadow_sampling::sample_shadow_map_pcss(
        local.xy, local.z, array_index, cascade.texel_size, light.soft_shadow_size);
    return epix::shadow_sampling::sample_shadow_map(local.xy, local.z, array_index, cascade.texel_size);
}
public float fetch_directional_shadow(uint light_id, float4 frag_position, float3 surface_normal, float view_z) {
    epix::mesh_view_types::DirectionalLight light = lights.directional_lights[light_id];
    uint cascade_index = get_cascade_index(light_id, view_z);
    if (cascade_index >= light.num_cascades) return 1.0;
    float shadow = sample_directional_cascade(light_id, cascade_index, frag_position, surface_normal);
    uint next_index = cascade_index + 1u;
    if (next_index < light.num_cascades) {
        float far_bound = light.cascades[cascade_index].far_bound;
        float next_near_bound = (1.0 - light.cascades_overlap_proportion) * far_bound;
        if (-view_z >= next_near_bound) {
            float next_shadow = sample_directional_cascade(light_id, next_index, frag_position, surface_normal);
            shadow = lerp(shadow, next_shadow, (-view_z - next_near_bound) / (far_bound - next_near_bound));
        }
    }
    return shadow;
}
public float3 cascade_debug_visualization(float3 output_color, uint light_id, float view_z) {
    float alpha = 0.95;
    uint index = get_cascade_index(light_id, view_z);
    float3 hsv = float3(float(index) / float(MAX_CASCADES_PER_LIGHT + 1u) * epix::maths::PI_2, 1.0, 0.5);
    float3 cascade_color = epix::color_operations::hsv_to_rgb(hsv);
    return (1.0 - alpha) * output_color.rgb + alpha * cascade_color;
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
    registry->get().insert_asset_static("pbr/shadow_sampling.slang", bytes(shadow_sampling_source));
    registry->get().insert_asset_static("pbr/shadows.slang", bytes(shadows_source));
    const auto load = [&](std::string_view path) {
        return server->get().load<shader::Shader>(std::string("embedded://") + std::string(path));
    };
    world.insert_resource(SharedPbrShaderHandles{
        load("pbr/utils.slang"), load("pbr/clustered_forward.slang"), load("pbr/light_probe.slang"),
        load("pbr/shadow_sampling.slang"), load("pbr/shadows.slang")});
}
}  // namespace epix::pbr::detail
