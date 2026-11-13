#include "shadow_shader_fixture.hpp"

namespace {
using namespace pbr_shadow_test;
std::string fetch_geometry_driver(unsigned operation,bool native) {
    const std::array<std::string,3> expressions{
        "V4(float(L@get_cascade_index(id,view_z)),0.0,0.0,1.0)",
        "L@world_to_directional_light_local(id,i%4u,samples.values[i])",
        "V4(L@cascade_debug_visualization(V3(0.2,0.4,0.6),id,view_z),1.0)"};
    auto expression=replace(expressions[operation],"L@",native?"":"epix::shadows::");
    expression=replace(std::move(expression),"V3",native?"vec3<f32>":"float3");
    expression=replace(std::move(expression),"V4",native?"vec4<f32>":"float4");
    if(native) expression=replace(std::move(expression),"float(","f32(");
    if(native) return std::string{R"wgsl(
@vertex fn vertex(@builtin(vertex_index) i:u32)->@builtin(position) vec4<f32> {
    let positions=array(vec2(-1.0,-1.0),vec2(3.0,-1.0),vec2(-1.0,3.0));return vec4(positions[i],0.0,1.0);
}
@fragment fn fragment(@builtin(position) position:vec4<f32>)->@location(0) vec4<f32> {
    let i=u32(position.x);let id=i%2u;let view_z=samples.directions[i].z;
    return )wgsl"}+expression+";\n}\n";
    return std::string{R"slang(
import epix.shadows;
struct Samples {float4 values[32];float4 directions[32];};
[[vk::binding(31,0)]] ConstantBuffer<Samples> samples;
[shader("vertex")] float4 vertex(uint id:SV_VulkanVertexID):SV_Position {
    return float4(id==1u?3.0:-1.0,id==2u?3.0:-1.0,0.0,1.0);
}
[shader("fragment")] float4 fragment(float4 position:SV_Position):SV_Target {
    uint i=uint(position.x);uint id=i%2u;float view_z=samples.directions[i].z;
    return )slang"}+expression+";\n}\n";
}
class ShadowFetchGeometry : public ShadowTextureGraphics {};
TEST_P(ShadowFetchGeometry, CascadeSelectionProjectionAndDebugMatchNative) {
    setup_device();ASSERT_TRUE(device);
    pbr::GpuLights lights{};
    for(unsigned id=0;id<2;++id) for(unsigned cascade=0;cascade<4;++cascade) {
        auto& data=lights.directional_lights[id].cascades[cascade];
        data.far_bound=std::array{1.0f,3.0f,10.0f,30.0f}[cascade];
        data.texel_size=.02f;
        // Column-major CPU data: off-diagonal and homogeneous terms expose
        // accidental matrix transposition and perspective-divide shortcuts.
        data.clip_from_world=glm::mat4{
            glm::vec4(1.0f,.2f,.1f,.1f),glm::vec4(-.3f,.8f,.05f,-.15f),
            glm::vec4(.1f,-.2f,.7f,.05f),glm::vec4(.1f*float(id),-.05f*float(cascade),.2f,1.0f)};
    }
    struct Inputs {std::array<glm::vec4,32> values,directions;} inputs{};
    constexpr std::array depths{0.0f,.99f,1.0f,1.01f,2.99f,3.0f,3.01f,9.99f,10.0f,10.01f,29.99f,30.0f,30.01f,100.0f,-1.0f,.5f};
    for(unsigned i=0;i<32;++i) {
        inputs.values[i]={float(int(i%8)-3)*.5f,float(int(i/8)-1)*.7f,float(int(i%5)-1)*.4f,i<24?1.0f:-1.0f};
        inputs.directions[i]={0,0,-depths[i%depths.size()],0};
    }
    const auto buffer=[&](const void* data,std::size_t size) {
        auto value=device.createBuffer(wgpu::BufferDescriptor{}.setSize(size)
            .setUsage(wgpu::BufferUsage::eUniform|wgpu::BufferUsage::eCopyDst));
        queue.writeBuffer(value,0,data,size);return value;
    };
    const auto lights_buffer=buffer(&lights,sizeof(lights)),inputs_buffer=buffer(&inputs,sizeof(inputs));
    const std::array entries{
        wgpu::BindGroupLayoutEntry{}.setBinding(1).setVisibility(wgpu::ShaderStage::eFragment)
            .setBuffer(wgpu::BufferBindingLayout{}.setType(wgpu::BufferBindingType::eUniform).setMinBindingSize(sizeof(lights))),
        wgpu::BindGroupLayoutEntry{}.setBinding(31).setVisibility(wgpu::ShaderStage::eFragment)
            .setBuffer(wgpu::BufferBindingLayout{}.setType(wgpu::BufferBindingType::eUniform).setMinBindingSize(sizeof(inputs)))};
    const auto layout=render::BindGroupLayoutDescriptor::create("actual shadow geometry uniforms",entries);
    const auto group=device.createBindGroup(wgpu::BindGroupDescriptor{}
        .setLayout(app.resource<render::PipelineServer>().get_bind_group_layout(layout)).setEntries(std::array{
            wgpu::BindGroupEntry{}.setBinding(1).setBuffer(lights_buffer).setSize(sizeof(lights)),
            wgpu::BindGroupEntry{}.setBinding(31).setBuffer(inputs_buffer).setSize(sizeof(inputs))}));
    const std::array groups{group};
    const auto native=native_fetch();
    std::vector<shader::ShaderDefVal> defs{shader::ShaderDefVal::from_uint("MAX_DIRECTIONAL_LIGHTS",10),
        shader::ShaderDefVal::from_uint("MAX_CASCADES_PER_LIGHT",4),shader::ShaderDefVal{"SHADOW_FILTER_METHOD_HARDWARE_2X2"}};
    if(std::get<1>(GetParam())) {defs.emplace_back("NO_ARRAY_TEXTURES_SUPPORT");defs.emplace_back("NO_CUBE_ARRAY_TEXTURES_SUPPORT");}
    for(unsigned count=0;count<=4;++count) for(unsigned operation=0;operation<3;++operation) {
        SCOPED_TRACE(count);
        SCOPED_TRACE(operation);
        lights.directional_lights[0].num_cascades=count;
        lights.directional_lights[1].num_cascades=4-count;
        queue.writeBuffer(lights_buffer,0,&lights,sizeof(lights));
        draw(shader::Shader::from_wgsl(native+fetch_geometry_driver(operation,true),"shadow-geometry-reference.wgsl"),{layout},groups,32,1,defs);
        ASSERT_EQ(pixels.size(),32u);const auto expected=pixels;
        draw(shader::Shader::from_slang(fetch_geometry_driver(operation,false),"shadow-geometry-consumer.slang"),{layout},groups,32,1,defs);
        ASSERT_EQ(pixels.size(),expected.size());
        if(operation==0) for(unsigned pixel=0;pixel<32;++pixel) {
            const auto& light=lights.directional_lights[pixel%2];
            unsigned index=light.num_cascades;
            for(unsigned cascade=0;cascade<light.num_cascades;++cascade) {
                if(depths[pixel%depths.size()]<light.cascades[cascade].far_bound) {index=cascade;break;}
            }
            EXPECT_EQ(pixels[pixel][0],float(index));
        }
        if(operation==1) {
            unsigned valid=0;
            for(unsigned pixel=0;pixel<32;++pixel) {
                const auto& cascade=lights.directional_lights[pixel%2].cascades[pixel%4];
                const auto clip=cascade.clip_from_world*inputs.values[pixel];
                glm::vec4 cpu{};
                if(clip.w>0) {
                    const auto ndc=glm::vec3(clip)/clip.w;
                    if(ndc.x>=-1 && ndc.y>=-1 && ndc.z>=0 && ndc.x<=1 && ndc.y<=1 && ndc.z<=1)
                        cpu={ndc.x*.5f+.5f,ndc.y*-.5f+.5f,ndc.z,1};
                }
                if(cpu.w>0) ++valid;
                for(unsigned channel=0;channel<4;++channel) EXPECT_NEAR(pixels[pixel][channel],cpu[channel],3e-5f);
            }
            EXPECT_GT(valid,0u);
            EXPECT_LT(valid,32u);
        }
        for(unsigned pixel=0;pixel<32;++pixel) for(unsigned channel=0;channel<4;++channel) {
            SCOPED_TRACE(pixel);
            SCOPED_TRACE(channel);
            EXPECT_NEAR(pixels[pixel][channel],expected[pixel][channel],3e-5f);
        }
    }
}
INSTANTIATE_TEST_SUITE_P(Backends,ShadowFetchGeometry,
    testing::Values(std::tuple{render::Backends::Vulkan,false},std::tuple{render::Backends::Dx12,false}));
}
