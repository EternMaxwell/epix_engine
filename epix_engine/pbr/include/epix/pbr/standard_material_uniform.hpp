#pragma once

#ifndef EPIX_CXX_MODULE
#include <algorithm>
#include <cstdint>
#include <epix/common.hpp>
#include <epix/render/render_resource.hpp>
#include <glm/glm.hpp>
#endif

namespace epix::pbr {

/** Exact shader bits from Bevy 0.18 pbr_material.rs / pbr_types.wgsl. */
EPIX_EXPORT struct StandardMaterialFlags {
    enum Bit : std::uint32_t {
        BASE_COLOR_TEXTURE            = 1u << 0u,
        EMISSIVE_TEXTURE              = 1u << 1u,
        METALLIC_ROUGHNESS_TEXTURE    = 1u << 2u,
        OCCLUSION_TEXTURE             = 1u << 3u,
        DOUBLE_SIDED                  = 1u << 4u,
        UNLIT                         = 1u << 5u,
        TWO_COMPONENT_NORMAL_MAP      = 1u << 6u,
        FLIP_NORMAL_MAP_Y             = 1u << 7u,
        FOG_ENABLED                   = 1u << 8u,
        DEPTH_MAP                     = 1u << 9u,
        SPECULAR_TRANSMISSION_TEXTURE = 1u << 10u,
        THICKNESS_TEXTURE             = 1u << 11u,
        DIFFUSE_TRANSMISSION_TEXTURE  = 1u << 12u,
        ATTENUATION_ENABLED           = 1u << 13u,
        CLEARCOAT_TEXTURE             = 1u << 14u,
        CLEARCOAT_ROUGHNESS_TEXTURE   = 1u << 15u,
        CLEARCOAT_NORMAL_TEXTURE      = 1u << 16u,
        ANISOTROPY_TEXTURE            = 1u << 17u,
        SPECULAR_TEXTURE              = 1u << 18u,
        SPECULAR_TINT_TEXTURE         = 1u << 19u,
        ALPHA_MODE_RESERVED_BITS      = 7u << 29u,
        ALPHA_MODE_OPAQUE             = 0u << 29u,
        ALPHA_MODE_MASK               = 1u << 29u,
        ALPHA_MODE_BLEND              = 2u << 29u,
        ALPHA_MODE_PREMULTIPLIED      = 3u << 29u,
        ALPHA_MODE_ADD                = 4u << 29u,
        ALPHA_MODE_MULTIPLY           = 5u << 29u,
        ALPHA_MODE_ALPHA_TO_COVERAGE  = 6u << 29u,
        NONE                          = 0,
        UNINITIALIZED                 = 0xffff,
    };
};

/** CPU value representation. ShaderTypeInfo, not sizeof, defines its GPU layout. */
EPIX_EXPORT struct StandardMaterialUniform {
    glm::vec4 base_color{0.0f};
    glm::vec4 emissive{0.0f};
    glm::vec4 attenuation_color{0.0f};
    glm::mat3 uv_transform{1.0f};
    glm::vec3 reflectance{0.0f};
    float roughness                      = 0.0f;
    float metallic                       = 0.0f;
    float diffuse_transmission           = 0.0f;
    float specular_transmission          = 0.0f;
    float thickness                      = 0.0f;
    float ior                            = 0.0f;
    float attenuation_distance           = 0.0f;
    float clearcoat                      = 0.0f;
    float clearcoat_perceptual_roughness = 0.0f;
    float anisotropy_strength            = 0.0f;
    glm::vec2 anisotropy_rotation{0.0f};
    std::uint32_t flags                           = 0;
    float alpha_cutoff                            = 0.0f;
    float parallax_depth_scale                    = 0.0f;
    float max_parallax_layer_count                = 0.0f;
    float lightmap_exposure                       = 0.0f;
    std::uint32_t max_relief_mapping_search_steps = 0;
    std::uint32_t deferred_lighting_pass_id       = 0;
};

}  // namespace epix::pbr

namespace epix::render::render_resource {

template <>
struct ShaderTypeInfo<epix::pbr::StandardMaterialUniform> {
    using Type                               = epix::pbr::StandardMaterialUniform;
    static constexpr std::size_t shader_size = 192;
    static constexpr std::size_t size_for(const Type&) noexcept { return shader_size; }

    static void write_into(const Type& value, std::span<std::uint8_t> destination) {
        if (destination.size() < shader_size) throw std::out_of_range("Shader destination is too small.");
        std::fill(destination.begin(), destination.begin() + shader_size, 0);
        const auto put = [&](std::size_t offset, const auto& scalar) {
            using Scalar = std::remove_cvref_t<decltype(scalar)>;
            RawShaderType<Scalar>::write_into(scalar, destination.subspan(offset, 4));
        };
        const auto vector = [&](std::size_t offset, const auto& components) {
            for (glm::length_t i = 0; i < components.length(); ++i) put(offset + i * 4, components[i]);
        };
        vector(0, value.base_color);
        vector(16, value.emissive);
        vector(32, value.attenuation_color);
        for (glm::length_t column = 0; column < 3; ++column) vector(48 + column * 16, value.uv_transform[column]);
        vector(96, value.reflectance);
        put(108, value.roughness);
        put(112, value.metallic);
        put(116, value.diffuse_transmission);
        put(120, value.specular_transmission);
        put(124, value.thickness);
        put(128, value.ior);
        put(132, value.attenuation_distance);
        put(136, value.clearcoat);
        put(140, value.clearcoat_perceptual_roughness);
        put(144, value.anisotropy_strength);
        vector(152, value.anisotropy_rotation);
        put(160, value.flags);
        put(164, value.alpha_cutoff);
        put(168, value.parallax_depth_scale);
        put(172, value.max_parallax_layer_count);
        put(176, value.lightmap_exposure);
        put(180, value.max_relief_mapping_search_steps);
        put(184, value.deferred_lighting_pass_id);
    }

    static std::expected<Type, std::string> read_from(std::span<const std::uint8_t> source) {
        if (source.size() < shader_size) return std::unexpected("Shader source is too small.");
        const auto scalar = [&](std::size_t offset) {
            return RawShaderType<float>::read_from(source.subspan(offset, 4)).value();
        };
        const auto vector = [&](std::size_t offset, auto& components) {
            for (glm::length_t i = 0; i < components.length(); ++i) components[i] = scalar(offset + i * 4);
        };
        Type value;
        vector(0, value.base_color);
        vector(16, value.emissive);
        vector(32, value.attenuation_color);
        for (glm::length_t column = 0; column < 3; ++column) vector(48 + column * 16, value.uv_transform[column]);
        vector(96, value.reflectance);
        value.roughness                      = scalar(108);
        value.metallic                       = scalar(112);
        value.diffuse_transmission           = scalar(116);
        value.specular_transmission          = scalar(120);
        value.thickness                      = scalar(124);
        value.ior                            = scalar(128);
        value.attenuation_distance           = scalar(132);
        value.clearcoat                      = scalar(136);
        value.clearcoat_perceptual_roughness = scalar(140);
        value.anisotropy_strength            = scalar(144);
        vector(152, value.anisotropy_rotation);
        value.flags                           = RawShaderType<std::uint32_t>::read_from(source.subspan(160, 4)).value();
        value.alpha_cutoff                    = scalar(164);
        value.parallax_depth_scale            = scalar(168);
        value.max_parallax_layer_count        = scalar(172);
        value.lightmap_exposure               = scalar(176);
        value.max_relief_mapping_search_steps = RawShaderType<std::uint32_t>::read_from(source.subspan(180, 4)).value();
        value.deferred_lighting_pass_id       = RawShaderType<std::uint32_t>::read_from(source.subspan(184, 4)).value();
        return value;
    }
};

}  // namespace epix::render::render_resource
