#include "shared_shader_libraries_fixture.hpp"
#include <epix/render/bindless.hpp>
#include <cmath>
#include <string>

namespace {
using namespace shared_shader_test;
class SharedLibrariesGpu : public Graphics, public testing::WithParamInterface<render::Backends> {};

constexpr std::string_view color_consumer = R"slang(
import epix.color_operations;
struct Inputs { float4 hsv[16]; float4 rgb[16]; };
[[vk::binding(0,0)]] ConstantBuffer<Inputs> inputs;
[shader("vertex")]
float4 vertex(uint id:SV_VulkanVertexID):SV_Position {
    return float4(id==1u?3.0:-1.0,id==2u?3.0:-1.0,0.0,1.0);
}
[shader("fragment")]
float4 fragment(float4 pos:SV_Position):SV_Target {
    uint i=uint(pos.x), row=uint(pos.y);
    float3 rgb=inputs.rgb[i].xyz;
    if(row==0u) return float4(epix::color_operations::hsv_to_rgb(inputs.hsv[i].xyz),1.0);
    if(row==1u) return float4(epix::color_operations::rgb_to_hsv(rgb),1.0);
    float3 hsv=epix::color_operations::rgb_to_hsv(rgb);
    // Hue is undefined for achromatic inputs; round trips use chromatic inputs.
    if(hsv.y==0.0) return float4(rgb,1.0);
    return float4(epix::color_operations::hsv_to_rgb(hsv),1.0);
}
)slang";

// Pinned Bevy 0.18 color_operations.wgsl with only import directives removed.
// Its maths constant is included verbatim; WGSL is the independent GPU oracle.
constexpr std::string_view native_color_functions = R"wgsl(
const FRAC_PI_3:f32=1.0471975512;
// Converts HSV to RGB.
//
// Input: H ∈ [0, 2π), S ∈ [0, 1], V ∈ [0, 1].
// Output: R ∈ [0, 1], G ∈ [0, 1], B ∈ [0, 1].
//
// <https://en.wikipedia.org/wiki/HSL_and_HSV#HSV_to_RGB_alternative>
fn hsv_to_rgb(hsv: vec3<f32>) -> vec3<f32> {
    let n = vec3(5.0, 3.0, 1.0);
    let k = (n + hsv.x / FRAC_PI_3) % 6.0;
    return hsv.z - hsv.z * hsv.y * max(vec3(0.0), min(k, min(4.0 - k, vec3(1.0))));
}

// Converts RGB to HSV.
//
// Input: R ∈ [0, 1], G ∈ [0, 1], B ∈ [0, 1].
// Output: H ∈ [0, 2π), S ∈ [0, 1], V ∈ [0, 1].
//
// <https://en.wikipedia.org/wiki/HSL_and_HSV#From_RGB>
fn rgb_to_hsv(rgb: vec3<f32>) -> vec3<f32> {
    let x_max = max(rgb.r, max(rgb.g, rgb.b));  // i.e. V
    let x_min = min(rgb.r, min(rgb.g, rgb.b));
    let c = x_max - x_min;  // chroma

    var swizzle = vec3<f32>(0.0);
    if (x_max == rgb.r) {
        swizzle = vec3(rgb.gb, 0.0);
    } else if (x_max == rgb.g) {
        swizzle = vec3(rgb.br, 2.0);
    } else {
        swizzle = vec3(rgb.rg, 4.0);
    }

    let h = FRAC_PI_3 * (((swizzle.x - swizzle.y) / c + swizzle.z) % 6.0);

    // Avoid division by zero.
    var s = 0.0;
    if (x_max > 0.0) {
        s = c / x_max;
    }

    return vec3(h, s, x_max);
}
)wgsl";
constexpr std::string_view native_color_consumer = R"wgsl(
struct Inputs { hsv:array<vec4<f32>,16>, rgb:array<vec4<f32>,16>, }
@group(0) @binding(0) var<uniform> inputs:Inputs;
@vertex fn vertex(@builtin(vertex_index) id:u32)->@builtin(position) vec4<f32> {
    let p=array(vec2(-1.0,-1.0),vec2(3.0,-1.0),vec2(-1.0,3.0));
    return vec4(p[id],0.0,1.0);
}
@fragment fn fragment(@builtin(position) pos:vec4<f32>)->@location(0) vec4<f32> {
    let i=u32(pos.x);let row=u32(pos.y);let rgb=inputs.rgb[i].xyz;
    if row==0u {return vec4(hsv_to_rgb(inputs.hsv[i].xyz),1.0);}
    if row==1u {return vec4(rgb_to_hsv(rgb),1.0);}
    let hsv=rgb_to_hsv(rgb);
    if hsv.y==0.0 {return vec4(rgb,1.0);}
    return vec4(hsv_to_rgb(hsv),1.0);
}
)wgsl";

TEST_P(SharedLibrariesGpu, ColorOperationsMatchNativeWgslThroughImports) {
    initialize(GetParam());
    ASSERT_TRUE(device);
    std::array<std::array<float,4>,32> inputs{};
    for(unsigned i=0;i<16;++i) inputs[i]={
        float(i)*(6.283185307179586f/16.0f),0.2f+float(i%4)*(0.8f/3.0f),
        0.15f+float(i%5)*(0.85f/4.0f),1.0f};
    const std::array<std::array<float,4>,16> rgb{{
        {1,0,0,1},{0,1,0,1},{0,0,1,1},{1,1,0,1},{0,1,1,1},{1,0,1,1},
        {1,0,0.5f,1},{0.9f,0.2f,0.4f,1},{0.2f,0.7f,0.4f,1},{0.3f,0.2f,0.8f,1},
        {0.9f,0.8f,0.7f,1},{0.1f,0.2f,0.3f,1},{0.3f,0.1f,0.2f,1},
        {0.25f,0.8f,0.125f,1},{0.5f,0.5f,0.5f,1},{0,0,0,1}
    }};
    std::copy(rgb.begin(),rgb.end(),inputs.begin()+16);
    const auto buffer=device.createBuffer(wgpu::BufferDescriptor{}.setSize(sizeof(inputs))
        .setUsage(wgpu::BufferUsage::eUniform|wgpu::BufferUsage::eCopyDst));
    queue.writeBuffer(buffer,0,inputs.data(),sizeof(inputs));
    const auto layout=render::BindGroupLayoutDescriptor::create("shared color input",
        std::array{render::render_resource::binding_types::uniform_buffer(false,sizeof(inputs))
            .build(0,wgpu::ShaderStage::eFragment)});
    const auto group=device.createBindGroup(wgpu::BindGroupDescriptor{}.setLayout(
        app.resource<render::PipelineServer>().get_bind_group_layout(layout)).setEntries(
            std::array{wgpu::BindGroupEntry{}.setBinding(0).setBuffer(buffer).setSize(sizeof(inputs))}));
    draw(shader::Shader::from_wgsl(std::string(native_color_functions)+std::string(native_color_consumer),
        "shared_libraries/native_colors.wgsl"),{layout},std::array{group},16,3);
    ASSERT_EQ(pixels.size(),48u);
    const auto reference=pixels;
    draw(shader::Shader::from_slang(std::string(color_consumer),"shared_libraries/imported_colors.slang"),
        {layout},std::array{group},16,3);
    ASSERT_EQ(pixels.size(),reference.size());
    for(unsigned i=0;i<48;++i) for(unsigned c=0;c<4;++c) {
        if(i/16==1 && i%16>=14 && c==0) continue; // undefined achromatic hue
        ASSERT_TRUE(std::isfinite(reference[i][c]))<<i<<':'<<c;
        ASSERT_TRUE(std::isfinite(pixels[i][c]))<<i<<':'<<c;
        EXPECT_NEAR(pixels[i][c],reference[i][c],2.0e-5f)<<i<<':'<<c;
    }
    EXPECT_LT(pixels[16+6][0],0.0f); // Native remainder preserves this negative hue.
}

TEST_P(SharedLibrariesGpu, BindlessModuleImportsWithTheFeatureDisabled) {
    initialize(GetParam());
    ASSERT_TRUE(device);
    const std::string source=R"slang(
import epix.bindless;
import epix.color_operations;
[shader("vertex")] float4 vertex(uint id:SV_VulkanVertexID):SV_Position {
    return float4(id==1u?3.0:-1.0,id==2u?3.0:-1.0,0.0,1.0);
}
[shader("fragment")] float4 fragment():SV_Target {
    return float4(epix::color_operations::hsv_to_rgb(float3(0.0,1.0,1.0)),1.0);
}
)slang";
    draw(shader::Shader::from_slang(source,"shared_libraries/no_arrays.slang"),{},
        std::span<const wgpu::BindGroup>{},1,1);
    ASSERT_EQ(pixels.size(),1u);
    EXPECT_EQ(pixels[0],(std::array<float,4>{1,0,0,1}));
}

class SharedBindlessArrays : public Graphics, public testing::WithParamInterface<bool> {};

TEST_P(SharedBindlessArrays, SamplesAllSixTextureDimensionsThroughTheSharedModule) {
    namespace rr = render::render_resource;
    initialize(render::Backends::Vulkan, GetParam());
    ASSERT_TRUE(device);
    ASSERT_TRUE(device.hasFeature(wgpu::FeatureName::eTextureBindingArray));
    EXPECT_EQ(bool(device.hasFeature(wgpu::FeatureName::ePartiallyBoundBindingArray)), GetParam());
    // One populated element with partial binding, two distinct elements otherwise.
    const unsigned populated = GetParam() ? 1u : 2u;
    const auto layout = render::BindGroupLayoutDescriptor::create("shared bindless dimensions",
        rr::create_bindless_bind_group_layout_entries(1, 2, rr::BindingNumber{0}));
    const auto table = device.createBuffer(wgpu::BufferDescriptor{}.setSize(4)
        .setUsage(wgpu::BufferUsage::eStorage));
    std::vector<wgpu::BindGroupEntry> entries{
        wgpu::BindGroupEntry{}.setBinding(0).setBuffer(table).setSize(4)};
    std::array<wgpu::BindGroupEntryExtras, 9> extras;
    std::array<std::vector<wgpu::Sampler>, 3> sampler_resources;
    std::array<std::vector<wgpu::TextureView>, 6> texture_views;
    std::vector<wgpu::Texture> textures;
    std::array<std::array<std::array<std::uint8_t,4>,2>,6> expected{};
    const std::array<std::uint8_t,4> second_texel{112,208,80,255};
    for (unsigned kind = 0; kind < 3; ++kind) {
        auto& samplers = sampler_resources[kind];
        for (unsigned slot = 0; slot < populated; ++slot) {
            wgpu::SamplerDescriptor descriptor;
            if (kind == 0) descriptor.setMinFilter(wgpu::FilterMode::eLinear).setMagFilter(wgpu::FilterMode::eLinear);
            if (kind == 2) descriptor.setCompare(wgpu::CompareFunction::eLessEqual);
            samplers.push_back(device.createSampler(descriptor));
        }
        extras[kind].setSamplers(samplers);
        entries.push_back(wgpu::BindGroupEntry{}.setBinding(kind + 1).setNextInChain(extras[kind]));
    }
    constexpr std::array dimensions{wgpu::TextureViewDimension::e1D, wgpu::TextureViewDimension::e2D,
        wgpu::TextureViewDimension::e2DArray, wgpu::TextureViewDimension::e3D,
        wgpu::TextureViewDimension::eCube, wgpu::TextureViewDimension::eCubeArray};
    for (unsigned kind = 0; kind < 6; ++kind) {
        auto& views = texture_views[kind];
        const unsigned layers = kind >= 4 ? 6u : 1u;
        for (unsigned slot = 0; slot < populated; ++slot) {
            const auto value = std::array<std::uint8_t,4>{std::uint8_t(24 + kind * 23),
                std::uint8_t(40 + slot * 120), std::uint8_t(220 - kind * 17 - slot * 30), 255};
            expected[kind][slot] = value;
            const auto dimension = kind == 0 ? wgpu::TextureDimension::e1D :
                kind == 3 ? wgpu::TextureDimension::e3D : wgpu::TextureDimension::e2D;
            const unsigned width = kind == 0 ? 2u : 1u;
            auto texture = device.createTexture(wgpu::TextureDescriptor{}.setDimension(dimension)
                .setSize({width, 1, layers}).setFormat(wgpu::TextureFormat::eRGBA8Unorm)
                .setUsage(wgpu::TextureUsage::eTextureBinding | wgpu::TextureUsage::eCopyDst));
            std::vector<std::array<std::uint8_t,4>> texels(width * layers, value);
            if (kind == 0) texels[1] = second_texel;
            queue.writeTexture(wgpu::TexelCopyTextureInfo{}.setTexture(texture), texels.data(), texels.size() * 4u,
                wgpu::TexelCopyBufferLayout{}.setBytesPerRow(width * 4u).setRowsPerImage(1), {width, 1, layers});
            views.push_back(texture.createView(wgpu::TextureViewDescriptor{}.setDimension(dimensions[kind])));
            textures.push_back(std::move(texture));
        }
        extras[kind + 3].setTextureViews(views);
        entries.push_back(wgpu::BindGroupEntry{}.setBinding(kind + 4).setNextInChain(extras[kind + 3]));
    }
    const auto group = device.createBindGroup(wgpu::BindGroupDescriptor{}
        .setLayout(app.resource<render::PipelineServer>().get_bind_group_layout(layout)).setEntries(entries));
    const std::string source = R"slang(
import epix.bindless;
using namespace epix::bindless;
[shader("vertex")] float4 vertex(uint id:SV_VulkanVertexID):SV_Position {
    return float4(id==1u?3.0:-1.0,id==2u?3.0:-1.0,0.0,1.0);
}
[shader("fragment")] float4 fragment(float4 pos:SV_Position):SV_Target {
    uint kind=uint(pos.x)%6u;
    // A constant descriptor index keeps this library test independent of the
    // native SPIR-V reader's separate ShaderNonUniform capability limitation.
    uint slot=TEST_RESOURCE_SLOT;
#if TEST_FILTERING_SAMPLER
#define s bindless_samplers_filtering[slot]
#else
#define s bindless_samplers_non_filtering[slot]
#endif
    if(kind==0u) return bindless_textures_1d[slot].SampleLevel(s,0.5,0.0);
    if(kind==1u) return bindless_textures_2d[slot].SampleLevel(s,float2(0.5),0.0);
    if(kind==2u) return bindless_textures_2d_array[slot].SampleLevel(s,float3(0.5,0.5,0.0),0.0);
    if(kind==3u) return bindless_textures_3d[slot].SampleLevel(s,float3(0.5),0.0);
    if(kind==4u) return bindless_textures_cube[slot].SampleLevel(s,float3(1.0,0.0,0.0),0.0);
    return bindless_textures_cube_array[slot].SampleLevel(s,float4(1.0,0.0,0.0,0.0),0.0);
}
)slang";
    for (unsigned slot = 0; slot < populated; ++slot) for (unsigned filtering = 0; filtering < 2; ++filtering) {
        draw(shader::Shader::from_slang(source, "shared_libraries/array_dimensions.slang"), {layout},
            std::array{group}, 6, 1,
            {shader::ShaderDefVal{"BINDLESS"}, shader::ShaderDefVal::from_uint("MATERIAL_BIND_GROUP",0),
                shader::ShaderDefVal::from_uint("TEST_RESOURCE_SLOT",slot),
                shader::ShaderDefVal::from_uint("TEST_FILTERING_SAMPLER",filtering)});
        ASSERT_EQ(pixels.size(), 6u);
        for (unsigned kind = 0; kind < 6; ++kind) for (unsigned channel = 0; channel < 4; ++channel) {
            float reference = float(expected[kind][slot][channel])/255.0f;
            // Sampling between two texel centres distinguishes the shared
            // filtering/non-filtering sampler bindings, not only their types.
            if (kind == 0) reference = filtering ?
                (reference + float(second_texel[channel])/255.0f) * 0.5f : float(second_texel[channel])/255.0f;
            EXPECT_NEAR(pixels[kind][channel], reference, 1.0e-5f)
                << "filtering=" << filtering << " slot=" << slot << " dimension=" << kind << " channel=" << channel;
        }
    }
}

INSTANTIATE_TEST_SUITE_P(PartialAndFull,SharedBindlessArrays,testing::Bool());
INSTANTIATE_TEST_SUITE_P(Backends,SharedLibrariesGpu,testing::Values(
    render::Backends::Vulkan,render::Backends::Dx12));
} // namespace
