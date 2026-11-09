#include "../../render/header/shared_shader_libraries_fixture.hpp"
#include "shared_shader_libraries_reference.hpp"
#include <epix/core_graph.hpp>
#include <epix/pbr/gpu_lights.hpp>
#include <epix/pbr/light_probe.hpp>
#include <epix/pbr/light_meta.hpp>
#include <epix/pbr/pbr_plugin.hpp>
#include <cmath>

namespace {
using namespace shared_shader_test;
namespace pbr=epix::pbr;
class PbrGraphics : public Graphics {
protected:
    void initialize_pbr(render::Backends backend,bool uniform=false) {
        epix::task::IoTaskPool::get_or_init(epix::task::TaskPoolBuilder{}.num_threads(4).build());
        app.add_events<epix::window::WindowClosed>();
        app.add_plugins(epix::time::TimePlugin{},epix::transform::TransformPlugin{},
            epix::camera::CameraPlugin{},assets::AssetPlugin{},epix::image::ImagePlugin{},
            epix::mesh::MeshPlugin{},shader::ShaderPlugin{},render::FrameCountPlugin{});
        render::WgpuSettings settings;settings.backends=backend;
        if(uniform) {
            auto limits=settings.limits;limits.maxStorageBuffersPerShaderStage=0;
            settings.constrained_limits=limits;
        }
        app.add_plugins(render::RenderPlugin{.render_creation=render::RenderCreation::automatic(std::move(settings)),
            .synchronous_pipeline_compilation=true});
        device=app.resource<wgpu::Device>();queue=app.resource<wgpu::Queue>();
        device.pushErrorScope(wgpu::ErrorFilter::eValidation);
        wgpu::Limits limits{};ASSERT_EQ(device.getLimits(&limits),wgpu::Status::eSuccess);
        ASSERT_EQ(limits.maxStorageBuffersPerShaderStage==0,uniform);
        app.add_plugins(epix::core_graph::CoreGraphPlugin{},pbr::PbrPlugin{.supports_storage_buffers=!uniform});
        app.resource_scope([&](epix::app::internal::Plugins& plugins){plugins.ready_all(app);});
    }
};
constexpr std::string_view utils_native_driver=R"wgsl(
@vertex fn vertex(@builtin(vertex_index) id:u32)->@builtin(position) vec4<f32> {
    let positions=array(vec2(-1.0,-1.0),vec2(3.0,-1.0),vec2(-1.0,3.0));
    return vec4(positions[id],0.0,1.0);
}
@fragment fn fragment(@builtin(position) position:vec4<f32>)->@location(0) vec4<f32> {
    let i=u32(position.x);
    var rng=i*1777u+1234567u;
    let uv=vec2(f32(i)/23.0,1.0-f32(i)/23.0);
    let normal=normalize(vec3(0.3+f32(i%3u)*0.2,0.2-f32(i%5u)*0.11,select(1.0,-1.0,(i&1u)!=0u)));
#if OP==0
    let word=rand_u(&rng);
    return vec4(f32(word&65535u),f32(word>>16u),f32(rng&65535u),f32(rng>>16u));
#else if OP==1
    let a=rand_f(&rng);let b=rand_f(&rng);
    return vec4(a,b,f32(rng&65535u),f32(rng>>16u));
#else if OP==2
    let value=rand_vec2f(&rng);
    return vec4(value,f32(rng&65535u),f32(rng>>16u));
#else if OP==3
    let a=rand_range_u(17u,&rng);let b=rand_range_u(31u,&rng);
    return vec4(f32(a),f32(b),f32(rng&65535u),f32(rng>>16u));
#else if OP==4
    return vec4(coords_to_viewport_uv(uv*100.0,vec4(5.0,9.0,80.0,70.0)),0.0,1.0);
#else if OP==5
    return vec4(octahedral_encode(normal),0.0,1.0);
#else if OP==6
    return vec4(octahedral_decode(uv*1.2-0.1),1.0);
#else if OP==7
    return vec4(octahedral_decode_signed(uv*2.4-1.2),1.0);
#else if OP==8
    return vec4(interleaved_gradient_noise(uv*120.0,i),0.0,0.0,1.0);
#else if OP==9
    return vec4(hammersley_2d(i,24u),0.0,1.0);
#else if OP==10
    return vec4(sample_cosine_hemisphere(normal,&rng),1.0);
#else if OP==11
    return vec4(sample_uniform_hemisphere(normal,&rng),1.0);
#else if OP==12
    return vec4(uniform_hemisphere_inverse_pdf(),0.0,0.0,1.0);
#else if OP==13
    return vec4(sample_disk(2.3,&rng),0.0,1.0);
#else if OP==14
    return vec4(sample_cube_dir(uv,i%6u),1.0);
#else if OP==15
    let value=dir_to_cube_uv(normal);return vec4(value.uv,f32(value.face),1.0);
#else
    return porter_duff_over(vec4(uv,0.3,0.6),vec4(0.2,uv,0.4));
#endif
}
)wgsl";
constexpr std::string_view utils_slang_driver=R"slang(
import epix.utils;
#define U epix::utils
[shader("vertex")] float4 vertex(uint id:SV_VulkanVertexID):SV_Position {
    return float4(id==1u?3.0:-1.0,id==2u?3.0:-1.0,0.0,1.0);
}
[shader("fragment")] float4 fragment(float4 position:SV_Position):SV_Target {
    uint i=uint(position.x);
    uint rng=i*1777u+1234567u;
    float2 uv=float2(float(i)/23.0,1.0-float(i)/23.0);
    float3 normal=normalize(float3(0.3+float(i%3u)*0.2,0.2-float(i%5u)*0.11,(i&1u)!=0u?-1.0:1.0));
#if OP==0
    uint word=U::rand_u(rng);
    return float4(float(word&65535u),float(word>>16u),float(rng&65535u),float(rng>>16u));
#elif OP==1
    float a=U::rand_f(rng);float b=U::rand_f(rng);
    return float4(a,b,float(rng&65535u),float(rng>>16u));
#elif OP==2
    float2 value=U::rand_vec2f(rng);
    return float4(value,float(rng&65535u),float(rng>>16u));
#elif OP==3
    uint a=U::rand_range_u(17u,rng);uint b=U::rand_range_u(31u,rng);
    return float4(float(a),float(b),float(rng&65535u),float(rng>>16u));
#elif OP==4
    return float4(U::coords_to_viewport_uv(uv*100.0,float4(5.0,9.0,80.0,70.0)),0.0,1.0);
#elif OP==5
    return float4(U::octahedral_encode(normal),0.0,1.0);
#elif OP==6
    return float4(U::octahedral_decode(uv*1.2-0.1),1.0);
#elif OP==7
    return float4(U::octahedral_decode_signed(uv*2.4-1.2),1.0);
#elif OP==8
    return float4(U::interleaved_gradient_noise(uv*120.0,i),0.0,0.0,1.0);
#elif OP==9
    return float4(U::hammersley_2d(i,24u),0.0,1.0);
#elif OP==10
    return float4(U::sample_cosine_hemisphere(normal,rng),1.0);
#elif OP==11
    return float4(U::sample_uniform_hemisphere(normal,rng),1.0);
#elif OP==12
    return float4(U::uniform_hemisphere_inverse_pdf(),0.0,0.0,1.0);
#elif OP==13
    return float4(U::sample_disk(2.3,rng),0.0,1.0);
#elif OP==14
    return float4(U::sample_cube_dir(uv,i%6u),1.0);
#elif OP==15
    U::CubeUV value=U::dir_to_cube_uv(normal);return float4(value.uv,float(value.face),1.0);
#else
    return U::porter_duff_over(float4(uv,0.3,0.6),float4(0.2,uv,0.4));
#endif
}
)slang";
class UtilsGraphics : public PbrGraphics,public testing::WithParamInterface<render::Backends> {};
TEST_P(UtilsGraphics, ImportedHelpersMatchNativeFunctions) {
    initialize_pbr(GetParam());ASSERT_TRUE(device);
    const auto native=std::string(pbr_shader_reference::maths)+std::string(pbr_shader_reference::utils)+std::string(utils_native_driver);
    for(int operation=0;operation<17;++operation) {
        SCOPED_TRACE(operation);
        const std::vector defs{shader::ShaderDefVal::from_int("OP",operation)};
        draw(shader::Shader::from_wgsl(native,"utils-reference.wgsl"),{}, {},24,1,defs);
        ASSERT_EQ(pixels.size(),24u);const auto expected=pixels;
        draw(shader::Shader::from_slang(std::string(utils_slang_driver),"utils-consumer.slang"),{}, {},24,1,defs);
        ASSERT_EQ(pixels.size(),expected.size());
        for(std::size_t pixel=0;pixel<pixels.size();++pixel) for(unsigned channel=0;channel<4;++channel) {
            SCOPED_TRACE(pixel);
            SCOPED_TRACE(channel);
            const auto actual=pixels[pixel][channel],reference=expected[pixel][channel];
            if(operation==0||operation==3||(operation<=2&&channel>=2)) EXPECT_EQ(actual,reference);
            else if(std::isnan(reference)) EXPECT_TRUE(std::isnan(actual));
            else if(std::isinf(reference)) EXPECT_EQ(actual,reference);
            else EXPECT_NEAR(actual,reference,3e-4f*std::max(1.0f,std::abs(reference)));
        }
    }
}
INSTANTIATE_TEST_SUITE_P(Backends,UtilsGraphics,testing::Values(render::Backends::Vulkan,render::Backends::Dx12));


constexpr std::string_view cluster_native_bindings=R"wgsl(
@group(0) @binding(0) var<uniform> view:View;
@group(0) @binding(1) var<uniform> lights:Lights;
struct Samples { values:array<vec4<f32>,32> }
@group(0) @binding(2) var<uniform> samples:Samples;
#if AVAILABLE_STORAGE_BUFFER_BINDINGS>=3
@group(0) @binding(9) var<storage,read> clusterable_object_index_lists:ClusterLightIndexLists;
@group(0) @binding(10) var<storage,read> cluster_offsets_and_counts:ClusterOffsetsAndCounts;
#else
@group(0) @binding(9) var<uniform> clusterable_object_index_lists:ClusterLightIndexLists;
@group(0) @binding(10) var<uniform> cluster_offsets_and_counts:ClusterOffsetsAndCounts;
#endif
@group(0) @binding(13) var<uniform> light_probes:LightProbes;
)wgsl";
constexpr std::string_view cluster_native_driver=R"wgsl(
@vertex fn vertex(@builtin(vertex_index) id:u32)->@builtin(position) vec4<f32> {
    let positions=array(vec2(-1.0,-1.0),vec2(3.0,-1.0),vec2(-1.0,3.0));return vec4(positions[id],0.0,1.0);
}
@fragment fn fragment(@builtin(position) pos:vec4<f32>)->@location(0) vec4<f32> {
    let i=u32(pos.x);let value=samples.values[i];
    let cluster=fragment_cluster_index(value.xy,value.z,value.w!=0.0);
    var ranges=unpack_clusterable_object_index_ranges(cluster);
#if OP==0
    return vec4(f32(cluster),f32(view_z_to_z_slice(value.z,value.w!=0.0)),0.0,1.0);
#else if OP==1
    return vec4(f32(ranges.first_point_light_index_offset),f32(ranges.first_spot_light_index_offset),
        f32(ranges.first_reflection_probe_index_offset),f32(ranges.first_irradiance_volume_index_offset));
#else if OP==2
    return vec4(f32(ranges.first_decal_offset),f32(ranges.last_clusterable_object_index_offset),
        f32(get_clusterable_object_id(i)),f32(get_clusterable_object_id(i+31u)));
#else
    let query=query_light_probe(value.xyz,#{IRRADIANCE}!=0,&ranges);
#if OP==3
    return vec4(f32(query.texture_index),query.intensity,f32(query.affects_lightmapped_mesh_diffuse),1.0);
#else
    return query.light_from_world*vec4(value.xyz,1.0);
#endif
#endif
}
)wgsl";
constexpr std::string_view cluster_slang_driver=R"slang(
import epix.clustered_forward;
import epix.light_probe;
struct Samples {float4 values[32];};
[[vk::binding(2,0)]] ConstantBuffer<Samples> samples;
[shader("vertex")] float4 vertex(uint id:SV_VulkanVertexID):SV_Position {
    return float4(id==1u?3.0:-1.0,id==2u?3.0:-1.0,0.0,1.0);
}
[shader("fragment")] float4 fragment(float4 pos:SV_Position):SV_Target {
    uint i=uint(pos.x);float4 value=samples.values[i];
    uint cluster=epix::clustered_forward::fragment_cluster_index(value.xy,value.z,value.w!=0.0);
    epix::clustered_forward::ClusterableObjectIndexRanges ranges=epix::clustered_forward::unpack_clusterable_object_index_ranges(cluster);
#if OP==0
    return float4(float(cluster),float(epix::clustered_forward::view_z_to_z_slice(value.z,value.w!=0.0)),0.0,1.0);
#elif OP==1
    return float4(float(ranges.first_point_light_index_offset),float(ranges.first_spot_light_index_offset),
        float(ranges.first_reflection_probe_index_offset),float(ranges.first_irradiance_volume_index_offset));
#elif OP==2
    return float4(float(ranges.first_decal_offset),float(ranges.last_clusterable_object_index_offset),
        float(epix::clustered_forward::get_clusterable_object_id(i)),float(epix::clustered_forward::get_clusterable_object_id(i+31u)));
#else
    epix::light_probe::LightProbeQueryResult query=epix::light_probe::query_light_probe(value.xyz,IRRADIANCE!=0,ranges);
#if OP==3
    return float4(float(query.texture_index),query.intensity,float(query.affects_lightmapped_mesh_diffuse),1.0);
#else
    return mul(query.light_from_world,float4(value.xyz,1.0));
#endif
#endif
}
)slang";

class ClusterProbeGraphics : public PbrGraphics,
    public testing::WithParamInterface<std::tuple<render::Backends,bool>> {};

TEST_P(ClusterProbeGraphics, ClusterBuffersAndProbeQueriesMatchNative) {
    initialize_pbr(std::get<0>(GetParam()),std::get<1>(GetParam()));ASSERT_TRUE(device);
    const bool uniform=std::get<1>(GetParam());
    render::view::ViewUniform view{};view.viewport={32,16,128,64};
    pbr::GpuLights lights{};lights.cluster_dimensions={4,2,3,24};
    pbr::LightProbesUniform probes{};probes.reflection_probe_count=2;probes.irradiance_volume_count=2;
    for(unsigned index=0;index<2;++index) {
        auto& reflection=probes.reflection_probes[index];
        reflection.light_from_world_transposed={glm::vec4(1.2f,.3f,0,-.1f),glm::vec4(0,.8f,.2f,.05f),glm::vec4(.15f,0,1.1f,-.2f)};
        reflection.texture_index=index==0?-1:7;reflection.intensity=3+2*index;
        reflection.affects_lightmapped_mesh_diffuse=index;
        auto& irradiance=probes.irradiance_volumes[index];
        irradiance.light_from_world_transposed={glm::vec4(1,.2f,.1f,-.8f*index),glm::vec4(.3f,.7f,0,.1f),glm::vec4(.1f,.2f,.9f,-.1f)};
        irradiance.texture_index=4+index;irradiance.intensity=2+index;
        irradiance.affects_lightmapped_mesh_diffuse=1-index;
    }
    std::array<std::uint32_t,4096> indices{},offsets{};
    constexpr std::array<std::uint32_t,8> ids{7,3,4,0,1,0,1,99};
    for(unsigned cluster=0;cluster<24;++cluster) {
        for(unsigned slot=0;slot<8;++slot) {
            const unsigned index=cluster*8+slot;
            if(uniform) indices[index/4]|=ids[slot]<<(8*(index%4));
            else indices[index]=ids[slot];
        }
        if(uniform) offsets[cluster]=(cluster*8u<<18u)|(2u<<9u)|1u;
        else {
            const std::array<std::uint32_t,8> record{cluster*8,2,1,2,2,1,0,0};
            std::copy(record.begin(),record.end(),offsets.begin()+cluster*8);
        }
    }
    std::array<glm::vec4,32> samples{};
    auto buffer=[&](const void* data,std::size_t size) {
        auto result=device.createBuffer(wgpu::BufferDescriptor{}.setSize(size)
            .setUsage(wgpu::BufferUsage::eUniform|wgpu::BufferUsage::eStorage|wgpu::BufferUsage::eCopyDst));
        queue.writeBuffer(result,0,data,size);return result;
    };
    const auto view_buffer=buffer(&view,sizeof(view)),light_buffer=buffer(&lights,sizeof(lights)),
        sample_buffer=buffer(samples.data(),sizeof(samples)),index_buffer=buffer(indices.data(),sizeof(indices)),
        offset_buffer=buffer(offsets.data(),sizeof(offsets)),probe_buffer=buffer(&probes,sizeof(probes));
    const std::array buffers{view_buffer,light_buffer,sample_buffer,index_buffer,offset_buffer,probe_buffer};
    constexpr std::array<std::uint32_t,6> bindings{0,1,2,9,10,13};
    const std::array<std::uint64_t,6> sizes{sizeof(view),sizeof(lights),sizeof(samples),sizeof(indices),sizeof(offsets),sizeof(probes)};
    std::vector<wgpu::BindGroupLayoutEntry> layout_entries;
    std::vector<wgpu::BindGroupEntry> entries;
    for(unsigned i=0;i<bindings.size();++i) {
        const bool storage=!uniform&&(i==3||i==4);
        layout_entries.push_back(wgpu::BindGroupLayoutEntry{}.setBinding(bindings[i]).setVisibility(wgpu::ShaderStage::eFragment)
            .setBuffer(wgpu::BufferBindingLayout{}.setType(storage?wgpu::BufferBindingType::eReadOnlyStorage:wgpu::BufferBindingType::eUniform)
                .setMinBindingSize(sizes[i])));
        entries.push_back(wgpu::BindGroupEntry{}.setBinding(bindings[i]).setBuffer(buffers[i]).setSize(sizes[i]));
    }
    const auto layout=render::BindGroupLayoutDescriptor::create("actual cluster/probe buffers",layout_entries);
    const auto group=device.createBindGroup(wgpu::BindGroupDescriptor{}
        .setLayout(app.resource<render::PipelineServer>().get_bind_group_layout(layout)).setEntries(entries));
    const std::array groups{group};
    const auto native=std::string(pbr_shader_reference::mesh_view_types)+std::string(pbr_shader_reference::view)+
        std::string(cluster_native_bindings)+std::string(pbr_shader_reference::clustered_forward)+
        std::string(pbr_shader_reference::light_probe)+std::string(cluster_native_driver);
    for(int projection=0;projection<2;++projection) for(int operation=0;operation<5;++operation)
        for(int irradiance=0;irradiance<(operation>=3?2:1);++irradiance) {
        SCOPED_TRACE(projection);
        SCOPED_TRACE(operation);
        SCOPED_TRACE(irradiance);
        const bool ortho=projection!=0;
        lights.cluster_factors=pbr::pack_cluster_factors({4,2,3},{128,64},
            pbr::calculate_cluster_factors(.1f,50.0f,3,ortho));
        queue.writeBuffer(light_buffer,0,&lights,sizeof(lights));
        constexpr std::array depths{.05f,.1f,.2f,.5f,1.0f,10.0f,50.0f,1000.0f};
        for(unsigned i=0;i<samples.size();++i) {
            if(operation<3) samples[i]={32.0f+float(i%8)*20.0f,16.0f+float(i/8)*30.0f,-depths[i%8],float(ortho)};
            else samples[i]={float(int(i%8)-3)*.2f,float(int(i/8)-1)*.3f,-.2f,float(ortho)};
        }
        if(operation>=3) samples[0]={0,0,0,float(ortho)};
        queue.writeBuffer(sample_buffer,0,samples.data(),sizeof(samples));
        const std::vector defs{shader::ShaderDefVal::from_int("OP",operation),shader::ShaderDefVal::from_int("IRRADIANCE",irradiance),
            shader::ShaderDefVal::from_uint("MAX_DIRECTIONAL_LIGHTS",10),shader::ShaderDefVal::from_uint("MAX_CASCADES_PER_LIGHT",4)};
        draw(shader::Shader::from_wgsl(native,"cluster-probe-reference.wgsl"),{layout},groups,32,1,defs);
        ASSERT_EQ(pixels.size(),32u);const auto expected=pixels;
        draw(shader::Shader::from_slang(std::string(cluster_slang_driver),"cluster-probe-consumer.slang"),{layout},groups,32,1,defs);
        ASSERT_EQ(pixels.size(),expected.size());
        for(unsigned pixel=0;pixel<32;++pixel) for(unsigned channel=0;channel<4;++channel) {
            SCOPED_TRACE(pixel);
            SCOPED_TRACE(channel);
            if(operation<4) EXPECT_EQ(pixels[pixel][channel],expected[pixel][channel]);
            else EXPECT_NEAR(pixels[pixel][channel],expected[pixel][channel],3e-5f);
        }
        if(operation==3&&irradiance==0) EXPECT_EQ(pixels[0][0],uniform?7.0f:-1.0f);
    }
}
INSTANTIATE_TEST_SUITE_P(BackendsAndBuffers,ClusterProbeGraphics,
    testing::Combine(testing::Values(render::Backends::Vulkan,render::Backends::Dx12),testing::Bool()));

}
