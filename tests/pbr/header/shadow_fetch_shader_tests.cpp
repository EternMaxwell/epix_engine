#include "shadow_shader_fixture.hpp"
#include <bit>

namespace {
using namespace pbr_shadow_test;
std::string fetch_actual_driver(unsigned operation,bool native) {
    const std::array<std::string,4> expressions{
        "L@fetch_point_shadow(id,samples.values[i],normal)",
        "L@fetch_spot_shadow(id,samples.values[i],normal,0.1)",
        "L@sample_directional_cascade(id,i%4u,samples.values[i],normal)",
        "L@fetch_directional_shadow(id,samples.values[i],normal,view_z)"};
    std::string body;
    if(operation<4) body="return V4("+expressions[operation]+",0.0,0.0,1.0);";
    else if(native) body=R"wgsl(
    let cascade=L@get_cascade_index(id,view_z);
    if(cascade>=lights.directional_lights[id].num_cascades) {return vec4(1.0,1.0,-1.0,1.0);}
    let a=L@sample_directional_cascade(id,cascade,samples.values[i],normal);
    var b=a;
    if(cascade+1u<lights.directional_lights[id].num_cascades) {
        b=L@sample_directional_cascade(id,cascade+1u,samples.values[i],normal);
    }
    return vec4(a,b,f32(cascade),1.0);
)wgsl";
    else body=R"slang(
    uint cascade=L@get_cascade_index(id,view_z);
    if(cascade>=lights.directional_lights[id].num_cascades) {return float4(1.0,1.0,-1.0,1.0);}
    float a=L@sample_directional_cascade(id,cascade,samples.values[i],normal);
    float b=a;
    if(cascade+1u<lights.directional_lights[id].num_cascades) {
        b=L@sample_directional_cascade(id,cascade+1u,samples.values[i],normal);
    }
    return float4(a,b,float(cascade),1.0);
)slang";
    body=replace(std::move(body),"L@",native?"":"epix::shadows::");
    body=replace(std::move(body),"V4",native?"vec4<f32>":"float4");
    if(native) return std::string{R"wgsl(
@vertex fn vertex(@builtin(vertex_index) i:u32)->@builtin(position) vec4<f32> {
    let positions=array(vec2(-1.0,-1.0),vec2(3.0,-1.0),vec2(-1.0,3.0));return vec4(positions[i],0.0,1.0);
}
@fragment fn fragment(@builtin(position) position:vec4<f32>)->@location(0) vec4<f32> {
    let i=u32(position.x);let id=i%2u;let normal=samples.directions[i].xyz;
    let view_z=-samples.directions[i].w;
)wgsl"}+body+"\n}\n";
    return std::string{R"slang(
import epix.shadows;
import epix.mesh_view_bindings;
import epix.mesh_view_types;
import epix.maths;
import epix.shadow_sampling;
import epix.utils;
struct Samples {float4 values[32];float4 directions[32];};
[[vk::binding(31,0)]] ConstantBuffer<Samples> samples;
)slang"}+R"slang(
[shader("vertex")] float4 vertex(uint id:SV_VulkanVertexID):SV_Position {
    return float4(id==1u?3.0:-1.0,id==2u?3.0:-1.0,0.0,1.0);
}
[shader("fragment")] float4 fragment(float4 position:SV_Position):SV_Target {
    uint i=uint(position.x);uint id=i%2u;float3 normal=samples.directions[i].xyz;
    float view_z=-samples.directions[i].w;
)slang"+body+"\n}\n";
}
class ShadowFetchActual : public ShadowShaderGraphics,
    public testing::WithParamInterface<std::tuple<render::Backends,bool,bool>> {
protected:
    void setup_device() { initialize_shadow(std::get<0>(GetParam()),std::get<1>(GetParam())); }
};
TEST_P(ShadowFetchActual, BiasSamplingAndCascadeBlendMatchNative) {
    setup_device();ASSERT_TRUE(device);
    const bool uniform=std::get<1>(GetParam()),no_arrays=std::get<2>(GetParam());
    const auto point=depth_pattern(no_arrays?6:12),directional=depth_pattern(no_arrays?1:8);
    const auto point_view=point.createView(wgpu::TextureViewDescriptor{}.setDimension(
        no_arrays?wgpu::TextureViewDimension::eCube:wgpu::TextureViewDimension::eCubeArray));
    const auto directional_view=directional.createView(wgpu::TextureViewDescriptor{}.setDimension(
        no_arrays?wgpu::TextureViewDimension::e2D:wgpu::TextureViewDimension::e2DArray));
    const auto comparison=device.createSampler(wgpu::SamplerDescriptor{}.setCompare(wgpu::CompareFunction::eGreaterEqual)
        .setMinFilter(wgpu::FilterMode::eLinear).setMagFilter(wgpu::FilterMode::eLinear));
    const auto linear=device.createSampler(wgpu::SamplerDescriptor{}.setMinFilter(wgpu::FilterMode::eLinear).setMagFilter(wgpu::FilterMode::eLinear));
    const auto make_buffer=[&](const void* data,std::size_t size) {
        auto result=device.createBuffer(wgpu::BufferDescriptor{}.setSize(size)
            .setUsage(wgpu::BufferUsage::eUniform|wgpu::BufferUsage::eStorage|wgpu::BufferUsage::eCopyDst));
        queue.writeBuffer(result,0,data,size);return result;
    };
    pbr::GpuLights lights{};lights.n_directional_lights=2;lights.spot_light_shadowmap_offset=2;
    for(unsigned id=0;id<2;++id) {
        auto& light=lights.directional_lights[id];light.num_cascades=4;
        light.cascades_overlap_proportion=.25f;light.depth_texture_base_index=id*4;
        light.dir_to_light=glm::normalize(glm::vec3(.3f,.4f,1));
        for(unsigned cascade=0;cascade<4;++cascade) {
            auto& data=light.cascades[cascade];data.far_bound=std::array{1.0f,3.0f,6.0f,12.0f}[cascade];
            data.texel_size=1.0f/64.0f;
            data.clip_from_world=glm::mat4{
                glm::vec4(.75f,.12f,.1f,0),glm::vec4(-.18f,.7f,-.1f,0),
                glm::vec4(.08f,.04f,.4f,0),glm::vec4(.13f*float(id),.1f*float(cascade)-.15f,.38f,1)};
        }
    }
    pbr::GpuClusterableObjectsUniform objects{};
    for(unsigned id=0;id<2;++id) {
        auto& object=objects.data[id];object.position_radius=glm::vec4(0,0,0,.05f);
        object.spot_light_tan_angle=1.2f;object.shadow_map_near_z=.1f;
        object.flags=id?2u:0u;
    }
    const std::array<std::uint32_t,4> globals{0,0,19,0};
    struct Inputs {std::array<glm::vec4,32> values,directions;} inputs{};
    constexpr std::array depths{0.0f,.74f,.75f,.875f,1.0f,2.3f,2.5f,3.0f,4.5f,5.9f,6.0f,8.9f,9.0f,11.9f,12.0f,14.0f};
    for(unsigned i=0;i<32;++i) {
        inputs.values[i]={float(i%8)*.35f-1.2f,float(i/8)*.45f-.7f,float(int(i%5)-2)*.3f,1};
        inputs.directions[i]=glm::vec4(glm::normalize(glm::vec3(.2f+float(i%3)*.1f,.4f,.8f)),depths[i%depths.size()]);
    }
    // Same position/light data, different cube index: exact hard-shadow control.
    inputs.values[0]=inputs.values[1]={1.7777778f,.8888889f,-.8888889f,1};
    inputs.directions[0]=inputs.directions[1]=glm::vec4(0,0,1,.875f);
    // Constant receiver depth .1125 in adjacent cascades: depth layers .1/.125
    // yield different shadow values and a genuine interior blend at view depth .875.
    inputs.values[2]={-.6f,.5f,-.39375f,1};inputs.directions[2].w=.875f;
    const auto lights_buffer=make_buffer(&lights,sizeof(lights)),objects_buffer=make_buffer(&objects,sizeof(objects)),
        globals_buffer=make_buffer(globals.data(),sizeof(globals)),inputs_buffer=make_buffer(&inputs,sizeof(inputs));
    std::vector<wgpu::BindGroupLayoutEntry> layout_entries{
        wgpu::BindGroupLayoutEntry{}.setBinding(2).setVisibility(wgpu::ShaderStage::eFragment).setTexture(
            wgpu::TextureBindingLayout{}.setSampleType(wgpu::TextureSampleType::eDepth).setViewDimension(no_arrays?wgpu::TextureViewDimension::eCube:wgpu::TextureViewDimension::eCubeArray)),
        wgpu::BindGroupLayoutEntry{}.setBinding(5).setVisibility(wgpu::ShaderStage::eFragment).setTexture(
            wgpu::TextureBindingLayout{}.setSampleType(wgpu::TextureSampleType::eDepth).setViewDimension(no_arrays?wgpu::TextureViewDimension::e2D:wgpu::TextureViewDimension::e2DArray))};
    for(unsigned binding:{3u,4u,6u,7u}) layout_entries.push_back(wgpu::BindGroupLayoutEntry{}
        .setBinding(binding).setVisibility(wgpu::ShaderStage::eFragment).setSampler(wgpu::SamplerBindingLayout{}
            .setType(binding==3||binding==6?wgpu::SamplerBindingType::eComparison:wgpu::SamplerBindingType::eFiltering)));
    for(const auto [binding,size]:std::array{std::pair{1u,std::uint64_t{sizeof(lights)}},std::pair{8u,std::uint64_t{sizeof(objects)}},
        std::pair{11u,std::uint64_t{16}},std::pair{31u,std::uint64_t{sizeof(inputs)}}})
        layout_entries.push_back(wgpu::BindGroupLayoutEntry{}.setBinding(binding).setVisibility(wgpu::ShaderStage::eFragment)
            .setBuffer(wgpu::BufferBindingLayout{}.setType(binding==8&&!uniform?wgpu::BufferBindingType::eReadOnlyStorage:wgpu::BufferBindingType::eUniform)
                .setMinBindingSize(size)));
    const auto layout=render::BindGroupLayoutDescriptor::create("actual shadow fetch resources",layout_entries);
    const std::array entries{
        wgpu::BindGroupEntry{}.setBinding(1).setBuffer(lights_buffer).setSize(sizeof(lights)),
        wgpu::BindGroupEntry{}.setBinding(2).setTextureView(point_view),wgpu::BindGroupEntry{}.setBinding(3).setSampler(comparison),
        wgpu::BindGroupEntry{}.setBinding(4).setSampler(linear),wgpu::BindGroupEntry{}.setBinding(5).setTextureView(directional_view),
        wgpu::BindGroupEntry{}.setBinding(6).setSampler(comparison),wgpu::BindGroupEntry{}.setBinding(7).setSampler(linear),
        wgpu::BindGroupEntry{}.setBinding(8).setBuffer(objects_buffer).setSize(sizeof(objects)),
        wgpu::BindGroupEntry{}.setBinding(11).setBuffer(globals_buffer).setSize(16),
        wgpu::BindGroupEntry{}.setBinding(31).setBuffer(inputs_buffer).setSize(sizeof(inputs))};
    const auto group=device.createBindGroup(wgpu::BindGroupDescriptor{}
        .setLayout(app.resource<render::PipelineServer>().get_bind_group_layout(layout)).setEntries(entries));
    const std::array groups{group};
    const auto native=native_fetch();
    const std::array filters{"SHADOW_FILTER_METHOD_HARDWARE_2X2","SHADOW_FILTER_METHOD_GAUSSIAN","SHADOW_FILTER_METHOD_TEMPORAL"};
    unsigned genuine_blends=0;
    float maximum_native_difference=0;
    unsigned differences_above_arithmetic_bound=0;
    std::array<float,32> fetch_result{};
    // Profile0=hard,1=soft without optional blocker samplers,2=soft with them.
    for(unsigned profile=0;profile<3;++profile) for(bool bias:{false,true})
        for(const auto* filter:filters) for(unsigned operation=0;operation<5;++operation) {
        SCOPED_TRACE(profile);
        SCOPED_TRACE(bias);
        SCOPED_TRACE(filter);
        SCOPED_TRACE(operation);
        for(unsigned id=0;id<2;++id) {
            auto& light=lights.directional_lights[id];light.soft_shadow_size=profile?.3f:0;
            light.shadow_depth_bias=bias?.02f:0;light.shadow_normal_bias=bias?1.2f:0;
            auto& object=objects.data[id];object.soft_shadow_size=profile?.3f:0;
            object.shadow_depth_bias=bias?.03f:0;object.shadow_normal_bias=bias?.015f:0;
            object.light_custom_data=operation==0?glm::vec4(0,-1,.2f,0):glm::vec4(.3f,.4f,0,0);
        }
        queue.writeBuffer(lights_buffer,0,&lights,sizeof(lights));queue.writeBuffer(objects_buffer,0,&objects,sizeof(objects));
        std::vector<shader::ShaderDefVal> defs{shader::ShaderDefVal::from_uint("MAX_DIRECTIONAL_LIGHTS",10),
            shader::ShaderDefVal::from_uint("MAX_CASCADES_PER_LIGHT",4),shader::ShaderDefVal{filter}};
        if(profile==2) defs.emplace_back("PCSS_SAMPLERS_AVAILABLE");
        if(no_arrays) {defs.emplace_back("NO_ARRAY_TEXTURES_SUPPORT");defs.emplace_back("NO_CUBE_ARRAY_TEXTURES_SUPPORT");}
        draw(shader::Shader::from_wgsl(native+fetch_actual_driver(operation,true),"shadow-fetch-reference.wgsl"),{layout},groups,32,1,defs);
        ASSERT_EQ(pixels.size(),32u);const auto expected=pixels;
        draw(shader::Shader::from_slang(fetch_actual_driver(operation,false),"shadow-fetch-consumer.slang"),{layout},groups,32,1,defs);
        ASSERT_EQ(pixels.size(),expected.size());
        for(unsigned pixel=0;pixel<32;++pixel) for(unsigned channel=0;channel<4;++channel) {
            SCOPED_TRACE(pixel);
            SCOPED_TRACE(channel);
            const auto actual=pixels[pixel][channel],reference=expected[pixel][channel];
            if(std::isnan(reference)) EXPECT_TRUE(std::isnan(actual));
            else if(std::isinf(reference)) EXPECT_EQ(actual,reference);
            else {
                const float difference=std::abs(actual-reference);
                maximum_native_difference=std::max(maximum_native_difference,difference);
                if(difference>3e-4f) ++differences_above_arithmetic_bound;
                // Geometry plus temporal jitter can cross a comparison-filter
                // weight boundary. This composed fixture uses a 1/256 regression
                // budget, not a universal WGSL accuracy bound. Separate geometry,
                // fixed-coordinate sampler and CPU blend oracles stay stricter.
                if(operation==4&&channel>=2) EXPECT_EQ(actual,reference);
                else EXPECT_NEAR(actual,reference,1.0f/256.0f);
            }
        }
        if(operation==0&&profile==0&&!bias&&std::string_view(filter)=="SHADOW_FILTER_METHOD_HARDWARE_2X2") {
            EXPECT_EQ(pixels[0][0],1.0f);EXPECT_EQ(pixels[1][0],no_arrays?1.0f:0.0f);
        }
        if(operation==3) for(unsigned pixel=0;pixel<32;++pixel) fetch_result[pixel]=pixels[pixel][0];
        if(operation==4) for(unsigned pixel=0;pixel<32;++pixel) {
            const auto& sample=pixels[pixel];float cpu=1;
            if(sample[2]>=0) {
                const auto cascade=unsigned(sample[2]);const auto& light=lights.directional_lights[pixel%2];
                const auto far_bound=light.cascades[cascade].far_bound;
                const auto overlap_start=(1-light.cascades_overlap_proportion)*far_bound;
                const auto depth=inputs.directions[pixel].w;cpu=sample[0];
                if(cascade+1<light.num_cascades&&depth>=overlap_start) {
                    const auto t=(depth-overlap_start)/(far_bound-overlap_start);cpu=sample[0]*(1-t)+sample[1]*t;
                    if(t>0&&t<1&&std::abs(sample[0]-sample[1])>1e-4f) ++genuine_blends;
                }
            }
            EXPECT_NEAR(fetch_result[pixel],cpu,3e-4f);
        }
    }
    if(!no_arrays) EXPECT_GT(genuine_blends,0u);
    RecordProperty("maximum_native_difference",std::to_string(maximum_native_difference));
    RecordProperty("maximum_native_difference_bits",int(std::bit_cast<std::uint32_t>(maximum_native_difference)));
    RecordProperty("differences_above_arithmetic_bound",int(differences_above_arithmetic_bound));
    RecordProperty("genuine_blends",int(genuine_blends));
}
INSTANTIATE_TEST_SUITE_P(BackendsBuffersAndTextures,ShadowFetchActual,
    testing::Combine(testing::Values(render::Backends::Vulkan,render::Backends::Dx12),testing::Bool(),testing::Bool()));
}
