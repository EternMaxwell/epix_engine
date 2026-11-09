#include "shared_shader_libraries.hpp"

#include <epix/assets.hpp>
#include <epix/shader.hpp>
#include <span>
#include <string>

namespace epix::render::detail {
namespace {
struct SharedShaderLibraryHandles {
    assets::Handle<shader::Shader> color_operations;
    assets::Handle<shader::Shader> bindless;
};

constexpr std::string_view color_operations_path = "epix/shaders/color_operations.slang";
constexpr std::string_view bindless_path = "epix/shaders/bindless.slang";

// Bevy 0.18 bevy_render/src/color_operations.wgsl.
constexpr std::string_view color_operations_source = R"slang(
module epix.color_operations;
import epix.maths;
namespace epix::color_operations {
public float3 hsv_to_rgb(float3 hsv) {
    float3 n = float3(5.0, 3.0, 1.0);
    float3 k = (n + hsv.x / epix::maths::FRAC_PI_3) % 6.0;
    return hsv.z - hsv.z * hsv.y * max(float3(0.0), min(k, min(4.0 - k, float3(1.0))));
}
public float3 rgb_to_hsv(float3 rgb) {
    float x_max = max(rgb.r, max(rgb.g, rgb.b));
    float x_min = min(rgb.r, min(rgb.g, rgb.b));
    float c = x_max - x_min;
    float3 swizzle = float3(0.0);
    if (x_max == rgb.r) swizzle = float3(rgb.gb, 0.0);
    else if (x_max == rgb.g) swizzle = float3(rgb.br, 2.0);
    else swizzle = float3(rgb.rg, 4.0);
    float h = epix::maths::FRAC_PI_3 * (((swizzle.x - swizzle.y) / c + swizzle.z) % 6.0);
    float s = 0.0;
    if (x_max > 0.0) s = c / x_max;
    return float3(h, s, x_max);
}
}
)slang";

// Bevy 0.18 bevy_render/src/bindless.wgsl. Binding numbers also match
// render_resource::BINDING_NUMBERS. Binding 0 belongs to the consumer's table.
constexpr std::string_view bindless_source = R"slang(
module epix.bindless;
namespace epix::bindless {
#ifdef BINDLESS
public [[vk::binding(1, MATERIAL_BIND_GROUP)]] SamplerState bindless_samplers_filtering[];
public [[vk::binding(2, MATERIAL_BIND_GROUP)]] SamplerState bindless_samplers_non_filtering[];
public [[vk::binding(3, MATERIAL_BIND_GROUP)]] SamplerState bindless_samplers_comparison[];
public [[vk::binding(4, MATERIAL_BIND_GROUP)]] Texture1D<float4> bindless_textures_1d[];
public [[vk::binding(5, MATERIAL_BIND_GROUP)]] Texture2D<float4> bindless_textures_2d[];
public [[vk::binding(6, MATERIAL_BIND_GROUP)]] Texture2DArray<float4> bindless_textures_2d_array[];
public [[vk::binding(7, MATERIAL_BIND_GROUP)]] Texture3D<float4> bindless_textures_3d[];
public [[vk::binding(8, MATERIAL_BIND_GROUP)]] TextureCube<float4> bindless_textures_cube[];
public [[vk::binding(9, MATERIAL_BIND_GROUP)]] TextureCubeArray<float4> bindless_textures_cube_array[];
#endif
}
)slang";

std::span<const std::byte> bytes(std::string_view source) {
    return {reinterpret_cast<const std::byte*>(source.data()), source.size()};
}
}  // namespace

void register_color_and_bindless_shaders(ecs::World& world) {
    auto registry = world.get_resource_mut<assets::EmbeddedAssetRegistry>();
    auto server = world.get_resource<assets::AssetServer>();
    if (!registry || !server) return;
    registry->get().insert_asset_static(color_operations_path, bytes(color_operations_source));
    registry->get().insert_asset_static(bindless_path, bytes(bindless_source));
    const auto load = [&](std::string_view path) {
        return server->get().load<shader::Shader>(std::string("embedded://") + std::string(path));
    };
    world.insert_resource(SharedShaderLibraryHandles{load(color_operations_path), load(bindless_path)});
}
}  // namespace epix::render::detail
