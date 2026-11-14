#pragma once

#include <epix/pbr/clustered_decal.hpp>
#include <epix/pbr/light_probe.hpp>
#include <epix/render.hpp>

namespace epix::pbr::detail {

// Match RenderDevice::get_supported_read_only_binding_type using enabled device
// limits, not the adapter maximum or a caller-supplied approximation.
inline wgpu::BufferBindingType supported_read_only_binding_type(
    const wgpu::Limits& limits, std::uint32_t buffers_per_shader_stage) {
    return limits.maxStorageBuffersPerShaderStage >= buffers_per_shader_stage
        ? wgpu::BufferBindingType::eReadOnlyStorage : wgpu::BufferBindingType::eUniform;
}

inline bool binding_arrays_are_usable(const wgpu::Device& device, const wgpu::Adapter& adapter,
                                     const wgpu::Limits& limits) {
    const auto info = render::RenderAdapterInfo::from_adapter(adapter);
    const auto adreno_model = render::get_adreno_model(info);
    constexpr auto minimum = static_cast<std::uint32_t>(
        STANDARD_MATERIAL_FRAGMENT_SHADER_MIN_TEXTURE_BINDINGS + MAX_VIEW_LIGHT_PROBES);
    // This port has no GLSL target. Preserve the pinned native storage-texture
    // threshold and both array-feature requirements; sampled-texture limits are
    // not a substitute for this policy.
    return (!adreno_model || *adreno_model > 610) &&
        limits.maxStorageTexturesPerShaderStage >= minimum &&
        device.hasFeature(wgpu::FeatureName::eTextureBindingArray) &&
        device.hasFeature(wgpu::FeatureName::eSampledTextureAndStorageBufferArrayNonUniformIndexing);
}

// The clustered-decal rendering feature remains unported and disabled.
inline constexpr bool clustered_decals_feature_enabled = false;

}  // namespace epix::pbr::detail
