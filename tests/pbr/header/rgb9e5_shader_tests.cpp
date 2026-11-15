#include "../../render/header/shared_shader_libraries_fixture.hpp"
#include "rgb9e5_reference.hpp"
#include <epix/core_graph.hpp>
#include <epix/pbr/pbr_plugin.hpp>
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

namespace {
using namespace shared_shader_test;
using Sample = std::array<std::uint32_t, 4>;

std::uint32_t pack(std::array<float, 3> rgb) {
    for (auto& value : rgb) value = std::clamp(value, 0.0f, 65408.0f);
    const auto maximum = *std::ranges::max_element(rgb);
    int exponent = 0;
    if (maximum != 0) {
        int power;
        (void)std::frexp(maximum, &power);
        exponent = std::max(-15, power) + 15;
    }
    float step = std::ldexp(1.0f, exponent - 24);
    const auto mantissa = [&](float value) {
        // Model the shader's binary32 addition before floor, not an ideal
        // real-number quantizer: the predecessor of a half-step can round up.
        const float scaled = value / step;
        const float rounded = scaled + 0.5f;
        return std::uint32_t(std::floor(rounded));
    };
    if (mantissa(maximum) == 512) {
        ++exponent;
        step *= 2;
    }
    return (std::uint32_t(exponent) << 27) | (mantissa(rgb[2]) << 18) | (mantissa(rgb[1]) << 9) | mantissa(rgb[0]);
}

std::array<float, 3> unpack(std::uint32_t word) {
    const auto exponent = int(word >> 27) - 24;
    return {std::ldexp(float(word & 511), exponent), std::ldexp(float((word >> 9) & 511), exponent),
        std::ldexp(float((word >> 18) & 511), exponent)};
}

std::array<Sample, 256> samples() {
    constexpr float infinity = std::numeric_limits<float>::infinity();
    constexpr float denormal = std::numeric_limits<float>::denorm_min();
    const auto half_minimum = std::ldexp(1.0f, -25);
    std::vector<std::array<float, 3>> inputs{
        {0, 0, 0}, {-0.0f, -0.0f, -0.0f}, {-1, -100, -denormal}, {1, 0, 0}, {0, 1, 0}, {0, 0, 1},
        {1, 1, 1}, {5, 35, 65000}, {65408, 65408, 65408}, {65504, 70000, infinity},
        {denormal, denormal, denormal}, {half_minimum, half_minimum, half_minimum},
        {std::nextafter(half_minimum, 0.0f), 0, 0}, {std::nextafter(half_minimum, infinity), 0, 0},
        {-infinity, 2, infinity}, {std::numeric_limits<float>::min(), 0, 0}};
    for (int exponent = -16; exponent <= 15; ++exponent) {
        const auto power = std::ldexp(1.0f, exponent);
        const auto carry = std::ldexp(511.5f, exponent - 9);
        for (const auto value : {std::nextafter(power, 0.0f), power, std::nextafter(power, infinity),
                               std::nextafter(carry, 0.0f), carry, std::nextafter(carry, infinity)}) {
            inputs.push_back({value, value * 0.5f, value / 7.0f});
        }
    }
    for (unsigned i = 0; inputs.size() < 256; ++i) {
        inputs.push_back({float(i * 97), float(i * i * 13), float(i * 251)});
    }
    std::array<Sample, 256> result;
    for (unsigned i = 0; i < result.size(); ++i) {
        const auto word = i == 1 ? ~0u : ((i % 32) << 27) | (((i * 97) % 512) << 18) |
            (((i * 31) % 512) << 9) | ((i * 13) % 512);
        result[i] = {std::bit_cast<std::uint32_t>(inputs[i][0]), std::bit_cast<std::uint32_t>(inputs[i][1]),
            std::bit_cast<std::uint32_t>(inputs[i][2]), word};
    }
    return result;
}

constexpr std::string_view native_driver = R"wgsl(
struct Samples { values:array<vec4<u32>,256> }
@group(0) @binding(0) var<uniform> samples:Samples;
@vertex fn vertex(@builtin(vertex_index) id:u32)->@builtin(position) vec4<f32> {
    let p=array(vec2(-1.0,-1.0),vec2(3.0,-1.0),vec2(-1.0,3.0));return vec4(p[id],0.0,1.0);
}
@fragment fn fragment(@builtin(position) pos:vec4<f32>)->@location(0) vec4<f32> {
    let value=samples.values[u32(pos.x)];
#if OP==0
    let rgb=bitcast<vec3<f32>>(value.xyz);
    let packed=vec3_to_rgb9e5_(rgb);
    return vec4(f32(packed&65535u),f32(packed>>16u),f32(floor_log2_(rgb.x)),f32(extract_bits(value.w,9u,9u)));
#else
    return vec4(rgb9e5_to_vec3_(value.w),f32(extract_bits(value.w,9u,9u)));
#endif
}
)wgsl";

constexpr std::string_view slang_driver = R"slang(
import epix.rgb9e5;
struct Samples { uint4 values[256]; };
[[vk::binding(0,0)]] ConstantBuffer<Samples> samples;
[shader("vertex")] float4 vertex(uint id:SV_VulkanVertexID):SV_Position {
    return float4(id==1u?3.0:-1.0,id==2u?3.0:-1.0,0.0,1.0);
}
[shader("fragment")] float4 fragment(float4 pos:SV_Position):SV_Target {
    uint4 value=samples.values[uint(pos.x)];
#if OP==0
    float3 rgb=asfloat(value.xyz);
    uint packed=epix::rgb9e5::vec3_to_rgb9e5_(rgb);
    return float4(float(packed&65535u),float(packed>>16u),float(epix::rgb9e5::floor_log2_(rgb.x)),
        float(epix::rgb9e5::extract_bits(value.w,9u,9u)));
#else
    return float4(epix::rgb9e5::rgb9e5_to_vec3_(value.w),float(epix::rgb9e5::extract_bits(value.w,9u,9u)));
#endif
}
)slang";

class Rgb9e5Graphics : public Graphics, public testing::WithParamInterface<render::Backends> {
    void SetUp() override {
        initialize(GetParam());
        ASSERT_TRUE(device);
        app.add_plugins(epix::core_graph::CoreGraphPlugin{}, epix::pbr::PbrPlugin{});
        app.resource_scope([&](epix::app::internal::Plugins& plugins) { plugins.ready_all(app); });
    }
};

TEST_P(Rgb9e5Graphics, PackedWordsAndIndependentDecodeMatchPinnedNativeAndCpu) {
    const auto values = samples();
    const auto buffer = device.createBuffer(wgpu::BufferDescriptor{}.setSize(sizeof(values))
        .setUsage(wgpu::BufferUsage::eUniform | wgpu::BufferUsage::eCopyDst));
    queue.writeBuffer(buffer, 0, values.data(), sizeof(values));
    const std::array entries{wgpu::BindGroupLayoutEntry{}.setBinding(0).setVisibility(wgpu::ShaderStage::eFragment)
        .setBuffer(wgpu::BufferBindingLayout{}.setType(wgpu::BufferBindingType::eUniform).setMinBindingSize(sizeof(values)))};
    const auto layout = render::BindGroupLayoutDescriptor::create("RGB9E5 boundary inputs",
        std::vector<wgpu::BindGroupLayoutEntry>{entries.begin(), entries.end()});
    const auto native_layout = device.createBindGroupLayout(wgpu::BindGroupLayoutDescriptor{}.setEntries(entries));
    const std::array binding{wgpu::BindGroupEntry{}.setBinding(0).setBuffer(buffer).setSize(sizeof(values))};
    const std::array groups{device.createBindGroup(wgpu::BindGroupDescriptor{}.setLayout(native_layout).setEntries(binding))};
    for (int operation = 0; operation < 2; ++operation) {
        SCOPED_TRACE(operation);
        const std::vector defs{shader::ShaderDefVal::from_int("OP", operation)};
        draw(shader::Shader::from_wgsl(std::string(rgb9e5_reference::source) + std::string(native_driver),
            "rgb9e5-native.wgsl"), {layout}, groups, values.size(), 1, defs);
        ASSERT_EQ(pixels.size(), values.size());
        const auto native = pixels;
        draw(shader::Shader::from_slang(std::string(slang_driver), "rgb9e5-consumer.slang"),
            {layout}, groups, values.size(), 1, defs);
        ASSERT_EQ(pixels.size(), values.size());
        for (unsigned i = 0; i < values.size(); ++i) {
            SCOPED_TRACE(i);
            std::array<float, 4> expected;
            if (operation == 0) {
                const auto packed = pack({std::bit_cast<float>(values[i][0]), std::bit_cast<float>(values[i][1]),
                    std::bit_cast<float>(values[i][2])});
                expected = {float(packed & 65535u), float(packed >> 16), float(int((values[i][0] >> 23) & 255) - 127),
                    float((values[i][3] >> 9) & 511)};
            } else {
                const auto decoded = unpack(values[i][3]);
                expected = {decoded[0], decoded[1], decoded[2], float((values[i][3] >> 9) & 511)};
            }
            for (unsigned channel = 0; channel < 4; ++channel) {
                SCOPED_TRACE(channel);
                EXPECT_EQ(pixels[i][channel], native[i][channel]);
                EXPECT_EQ(native[i][channel], expected[channel]);
                EXPECT_EQ(pixels[i][channel], expected[channel]);
            }
        }
    }
}

INSTANTIATE_TEST_SUITE_P(Backends, Rgb9e5Graphics,
    testing::Values(render::Backends::Vulkan, render::Backends::Dx12));
}  // namespace
