#include "shadow_shader_fixture.hpp"

namespace {
using namespace pbr_shadow_test;
const std::vector<std::string> shadow_operations{
    "V4(L@sample_shadow_map_hardware(uv,depth,layer),0.0,0.0,1.0)",
    "P2(L@search_for_blockers_in_shadow_map_hardware(uv,depth,layer))",
    "V4(L@sample_shadow_map_castano_thirteen(uv,depth,layer),0.0,0.0,1.0)",
    "P2(L@calculate_uv_offset_scale_jimenez_fourteen(0.01,1.2))",
    "V4(L@sample_shadow_map_jimenez_fourteen(uv,depth,layer,0.01,1.2,false),0.0,0.0,1.0)",
    "V4(L@sample_shadow_map_jimenez_fourteen(uv,depth,layer,0.01,1.2,true),0.0,0.0,1.0)",
    "V4(L@search_for_blockers_in_shadow_map(uv,depth,layer,0.01,0.2),0.0,0.0,1.0)",
    "V4(L@sample_shadow_map(uv,depth,layer,0.01),0.0,0.0,1.0)",
    "V4(L@sample_shadow_map_pcss(uv,depth,layer,0.01,2.0),0.0,0.0,1.0)",
    "V4(L@sample_shadow_cubemap_hardware(direction,depth,U32(layer)),0.0,0.0,1.0)",
    "P2(L@search_for_blockers_in_shadow_cubemap_hardware(direction,depth,U32(layer)))",
    "V4(L@sample_shadow_cubemap_gaussian(direction,depth,0.2,1.0,U32(layer)),0.0,0.0,1.0)",
    "V4(L@sample_shadow_cubemap_jittered(direction,depth,0.2,1.0,U32(layer),false),0.0,0.0,1.0)",
    "V4(L@sample_shadow_cubemap_jittered(direction,depth,0.2,1.0,U32(layer),true),0.0,0.0,1.0)",
    "V4(L@sample_shadow_cubemap(direction,1.0,depth,U32(layer)),0.0,0.0,1.0)",
    "V4(L@search_for_blockers_in_shadow_cubemap(direction,depth,0.2,1.0,U32(layer)),0.0,0.0,1.0)",
    "V4(L@sample_shadow_cubemap_pcss(direction,1.0,depth,U32(layer),2.0),0.0,0.0,1.0)"
};
std::string shadow_consumer(std::string expression,bool native) {
    expression=replace(std::move(expression),"L@",native?"":"epix::shadow_sampling::");
    expression=replace(std::move(expression),"P2","pack_probe");
    expression=replace(std::move(expression),"U32",native?"u32":"uint");
    expression=replace(std::move(expression),"V4",native?"vec4<f32>":"float4");
    if(native) return std::string{R"wgsl(
// Explicit scalar packing avoids Naga's separately preserved nested-constant
// emission bug. It changes only test readback packing, not sampled arithmetic.
fn pack_probe(value:vec2<f32>)->vec4<f32>{return vec4(value.x,value.y,0.0,1.0);}
@vertex fn vertex(@builtin(vertex_index) id:u32)->@builtin(position) vec4<f32> {
    let positions=array(vec2(-1.0,-1.0),vec2(3.0,-1.0),vec2(-1.0,3.0));return vec4(positions[id],0.0,1.0);
}
@fragment fn fragment(@builtin(position) position:vec4<f32>)->@location(0) vec4<f32> {
    let i=u32(position.x);let data=samples.values[i];
    let uv=data.xy;let depth=data.z;let layer=i32(data.w);let direction=samples.directions[i].xyz;
    return )wgsl"}+expression+";\n}\n";
    return std::string{R"slang(
import epix.shadow_sampling;
float4 pack_probe(float2 value){return float4(value.x,value.y,0.0,1.0);}
struct Samples {float4 values[32];float4 directions[32];};
[[vk::binding(31,0)]] ConstantBuffer<Samples> samples;
[shader("vertex")] float4 vertex(uint id:SV_VulkanVertexID):SV_Position {
    return float4(id==1u?3.0:-1.0,id==2u?3.0:-1.0,0.0,1.0);
}
[shader("fragment")] float4 fragment(float4 position:SV_Position):SV_Target {
    uint i=uint(position.x);float4 data=samples.values[i];
    float2 uv=data.xy;float depth=data.z;int layer=int(data.w);float3 direction=samples.directions[i].xyz;
    return )slang"}+expression+";\n}\n";
}
class ShadowSamplingGraphics : public ShadowTextureGraphics {};
TEST_P(ShadowSamplingGraphics, ImportedFiltersMatchNativeDepthSampling) {
    setup_device();ASSERT_TRUE(device);
    const bool no_arrays=std::get<1>(GetParam());
    const auto point=depth_pattern(no_arrays?6:12),directional=depth_pattern(no_arrays?1:2);
    const auto point_view=point.createView(wgpu::TextureViewDescriptor{}.setDimension(
        no_arrays?wgpu::TextureViewDimension::eCube:wgpu::TextureViewDimension::eCubeArray));
    const auto directional_view=directional.createView(wgpu::TextureViewDescriptor{}.setDimension(
        no_arrays?wgpu::TextureViewDimension::e2D:wgpu::TextureViewDimension::e2DArray));
    const auto comparison=device.createSampler(wgpu::SamplerDescriptor{}.setCompare(wgpu::CompareFunction::eGreaterEqual)
        .setMinFilter(wgpu::FilterMode::eLinear).setMagFilter(wgpu::FilterMode::eLinear));
    const auto linear=device.createSampler(wgpu::SamplerDescriptor{}.setMinFilter(wgpu::FilterMode::eLinear).setMagFilter(wgpu::FilterMode::eLinear));
    const std::array<std::uint32_t,4> globals_data{0,0,19,0};
    const auto globals_buffer=device.createBuffer(wgpu::BufferDescriptor{}.setSize(16)
        .setUsage(wgpu::BufferUsage::eUniform|wgpu::BufferUsage::eCopyDst));
    queue.writeBuffer(globals_buffer,0,globals_data.data(),16);
    struct Inputs {std::array<glm::vec4,32> values,directions;} inputs{};
    for(unsigned i=0;i<32;++i) {
        const float u=.03f+.13f*float(i%8),v=.1f+.23f*float(i/8);
        inputs.values[i]={u,v,.22f+.2f*float(i/8),float(i%2)};
        const auto coordinate=glm::vec2(u,v)*2.0f-1.0f;glm::vec3 direction;
        switch(i%6) {
            case 0:direction={1,-coordinate.y,-coordinate.x};break;
            case 1:direction={-1,-coordinate.y,coordinate.x};break;
            case 2:direction={coordinate.x,1,coordinate.y};break;
            case 3:direction={coordinate.x,-1,-coordinate.y};break;
            case 4:direction={coordinate.x,-coordinate.y,1};break;
            default:direction={-coordinate.x,-coordinate.y,-1};break;
        }
        inputs.directions[i]=glm::vec4(glm::normalize(direction),1);
    }
    // A fixed pair distinguishes the two array elements in both texture kinds.
    inputs.values[0]={.25f,.25f,.1125f,0};inputs.values[1]={.25f,.25f,.1125f,1};
    inputs.directions[0]=inputs.directions[1]=glm::vec4(glm::normalize(glm::vec3(1,.5f,.5f)),1);
    const auto input_buffer=device.createBuffer(wgpu::BufferDescriptor{}.setSize(sizeof(inputs))
        .setUsage(wgpu::BufferUsage::eUniform|wgpu::BufferUsage::eCopyDst));
    queue.writeBuffer(input_buffer,0,&inputs,sizeof(inputs));
    std::vector<wgpu::BindGroupLayoutEntry> layout_entries{
        wgpu::BindGroupLayoutEntry{}.setBinding(2).setVisibility(wgpu::ShaderStage::eFragment).setTexture(
            wgpu::TextureBindingLayout{}.setSampleType(wgpu::TextureSampleType::eDepth).setViewDimension(no_arrays?wgpu::TextureViewDimension::eCube:wgpu::TextureViewDimension::eCubeArray)),
        wgpu::BindGroupLayoutEntry{}.setBinding(5).setVisibility(wgpu::ShaderStage::eFragment).setTexture(
            wgpu::TextureBindingLayout{}.setSampleType(wgpu::TextureSampleType::eDepth).setViewDimension(no_arrays?wgpu::TextureViewDimension::e2D:wgpu::TextureViewDimension::e2DArray))};
    for(const unsigned binding:{3u,4u,6u,7u}) layout_entries.push_back(wgpu::BindGroupLayoutEntry{}
        .setBinding(binding).setVisibility(wgpu::ShaderStage::eFragment).setSampler(wgpu::SamplerBindingLayout{}
            .setType(binding==3||binding==6?wgpu::SamplerBindingType::eComparison:wgpu::SamplerBindingType::eFiltering)));
    for(const auto [binding,size]:std::array{std::pair{11u,std::uint64_t{16}},std::pair{31u,std::uint64_t{sizeof(inputs)}}})
        layout_entries.push_back(wgpu::BindGroupLayoutEntry{}.setBinding(binding).setVisibility(wgpu::ShaderStage::eFragment)
            .setBuffer(wgpu::BufferBindingLayout{}.setType(wgpu::BufferBindingType::eUniform).setMinBindingSize(size)));
    const auto layout=render::BindGroupLayoutDescriptor::create("real shadow sampler resources",layout_entries);
    const std::array entries{
        wgpu::BindGroupEntry{}.setBinding(2).setTextureView(point_view),wgpu::BindGroupEntry{}.setBinding(3).setSampler(comparison),
        wgpu::BindGroupEntry{}.setBinding(4).setSampler(linear),wgpu::BindGroupEntry{}.setBinding(5).setTextureView(directional_view),
        wgpu::BindGroupEntry{}.setBinding(6).setSampler(comparison),wgpu::BindGroupEntry{}.setBinding(7).setSampler(linear),
        wgpu::BindGroupEntry{}.setBinding(11).setBuffer(globals_buffer).setSize(16),
        wgpu::BindGroupEntry{}.setBinding(31).setBuffer(input_buffer).setSize(sizeof(inputs))};
    const auto group=device.createBindGroup(wgpu::BindGroupDescriptor{}
        .setLayout(app.resource<render::PipelineServer>().get_bind_group_layout(layout)).setEntries(entries));
    const std::array groups{group};
    const auto native=native_sampling();
    const std::array<const char*,4> filters{nullptr,"SHADOW_FILTER_METHOD_GAUSSIAN","SHADOW_FILTER_METHOD_TEMPORAL","SHADOW_FILTER_METHOD_HARDWARE_2X2"};
    for(bool pcss:{false,true}) for(unsigned filter=0;filter<filters.size();++filter)
        for(unsigned operation=0;operation<shadow_operations.size();++operation) {
        SCOPED_TRACE(pcss);
        SCOPED_TRACE(filter);
        SCOPED_TRACE(operation);
        std::vector<shader::ShaderDefVal> defs{
            shader::ShaderDefVal::from_uint("MAX_DIRECTIONAL_LIGHTS",10),shader::ShaderDefVal::from_uint("MAX_CASCADES_PER_LIGHT",4)};
        if(pcss) defs.emplace_back("PCSS_SAMPLERS_AVAILABLE");
        if(filters[filter]) defs.emplace_back(filters[filter]);
        if(no_arrays) {defs.emplace_back("NO_ARRAY_TEXTURES_SUPPORT");defs.emplace_back("NO_CUBE_ARRAY_TEXTURES_SUPPORT");}
        draw(shader::Shader::from_wgsl(native+shadow_consumer(shadow_operations[operation],true),"shadow-sampling-reference.wgsl"),{layout},groups,32,1,defs);
        ASSERT_EQ(pixels.size(),32u);const auto expected=pixels;
        draw(shader::Shader::from_slang(shadow_consumer(shadow_operations[operation],false),"shadow-sampling-consumer.slang"),{layout},groups,32,1,defs);
        ASSERT_EQ(pixels.size(),expected.size());
        for(unsigned pixel=0;pixel<32;++pixel) for(unsigned channel=0;channel<4;++channel) {
            SCOPED_TRACE(pixel);
            SCOPED_TRACE(channel);
            const auto actual=pixels[pixel][channel],reference=expected[pixel][channel];
            EXPECT_NEAR(actual,reference,3e-4f*std::max(1.0f,std::abs(reference)));
        }
        if(operation==0||operation==9) {
            if(no_arrays) EXPECT_EQ(pixels[0][0],pixels[1][0]);
            else {EXPECT_EQ(pixels[0][0],1.0f);EXPECT_EQ(pixels[1][0],0.0f);}
        }
    }
}
INSTANTIATE_TEST_SUITE_P(BackendsAndTextureKinds,ShadowSamplingGraphics,
    testing::Combine(testing::Values(render::Backends::Vulkan,render::Backends::Dx12),testing::Bool()));
}
