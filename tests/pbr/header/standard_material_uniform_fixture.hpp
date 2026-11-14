#pragma once

#include <array>
#include <epix/pbr/standard_material_uniform.hpp>

namespace standard_material_test {
using Uniform = epix::pbr::StandardMaterialUniform;
namespace rr  = epix::render::render_resource;
using Info    = rr::ShaderTypeInfo<Uniform>;

// Encoded by encase0.12 from the actual pinned Rust uniform declaration.
// Reproducer/evidence: tmp/standard-material-native-reference and its JSON log.
constexpr std::array<std::uint32_t, 48> native_words{
    0x3f800000u, 0x40000000u, 0x40400000u, 0x40800000u, 0x40a00000u, 0x40c00000u, 0x40e00000u, 0x41000000u,
    0x41100000u, 0x41200000u, 0x41300000u, 0x41400000u, 0x41500000u, 0x41600000u, 0x41700000u, 0x00000000u,
    0x41800000u, 0x41880000u, 0x41900000u, 0x00000000u, 0x41980000u, 0x41a00000u, 0x41a80000u, 0x00000000u,
    0x41b00000u, 0x41b80000u, 0x41c00000u, 0x41c80000u, 0x41d00000u, 0x41d80000u, 0x41e00000u, 0x41e80000u,
    0x41f00000u, 0x41f80000u, 0x42000000u, 0x42040000u, 0x42080000u, 0x00000000u, 0x420c0000u, 0x42100000u,
    0x12345678u, 0x42140000u, 0x42180000u, 0x421c0000u, 0x42200000u, 0x87654321u, 0x10203040u, 0x00000000u};

inline Uniform fixture() {
    return {
        .base_color                      = {1, 2, 3, 4},
        .emissive                        = {5, 6, 7, 8},
        .attenuation_color               = {9, 10, 11, 12},
        .uv_transform                    = {13, 14, 15, 16, 17, 18, 19, 20, 21},
        .reflectance                     = {22, 23, 24},
        .roughness                       = 25,
        .metallic                        = 26,
        .diffuse_transmission            = 27,
        .specular_transmission           = 28,
        .thickness                       = 29,
        .ior                             = 30,
        .attenuation_distance            = 31,
        .clearcoat                       = 32,
        .clearcoat_perceptual_roughness  = 33,
        .anisotropy_strength             = 34,
        .anisotropy_rotation             = {35, 36},
        .flags                           = 0x12345678u,
        .alpha_cutoff                    = 37,
        .parallax_depth_scale            = 38,
        .max_parallax_layer_count        = 39,
        .lightmap_exposure               = 40,
        .max_relief_mapping_search_steps = 0x87654321u,
        .deferred_lighting_pass_id       = 0x10203040u,
    };
}
}  // namespace standard_material_test
