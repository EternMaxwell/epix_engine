#pragma once

#include "../../render/header/shared_shader_libraries_fixture.hpp"
#include "shadow_shader_reference.hpp"
#include <epix/core_graph.hpp>
#include <epix/pbr/cluster.hpp>
#include <epix/pbr/gpu_lights.hpp>
#include <epix/pbr/pbr_plugin.hpp>
#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>
#include <tuple>

namespace pbr_shadow_test {
using namespace shared_shader_test;
namespace pbr=epix::pbr;

inline std::string replace(std::string text,std::string_view from,std::string_view to) {
    for(std::size_t at=0;(at=text.find(from,at))!=std::string::npos;at+=to.size())
        text.replace(at,from.size(),to);
    return text;
}
constexpr std::string_view shadow_bindings=R"wgsl(
#ifdef NO_CUBE_ARRAY_TEXTURES_SUPPORT
@group(0) @binding(2) var point_shadow_textures:texture_depth_cube;
#else
@group(0) @binding(2) var point_shadow_textures:texture_depth_cube_array;
#endif
@group(0) @binding(3) var point_shadow_textures_comparison_sampler:sampler_comparison;
#ifdef PCSS_SAMPLERS_AVAILABLE
@group(0) @binding(4) var point_shadow_textures_linear_sampler:sampler;
#endif
#ifdef NO_ARRAY_TEXTURES_SUPPORT
@group(0) @binding(5) var directional_shadow_textures:texture_depth_2d;
#else
@group(0) @binding(5) var directional_shadow_textures:texture_depth_2d_array;
#endif
@group(0) @binding(6) var directional_shadow_textures_comparison_sampler:sampler_comparison;
#ifdef PCSS_SAMPLERS_AVAILABLE
@group(0) @binding(7) var directional_shadow_textures_linear_sampler:sampler;
#endif
@group(0) @binding(11) var<uniform> globals:Globals;
struct Samples { values:array<vec4<f32>,32>,directions:array<vec4<f32>,32> }
@group(0) @binding(31) var<uniform> samples:Samples;
)wgsl";

inline std::string native_sampling() {
    return std::string(pbr_shader_reference::maths)+std::string(pbr_shader_reference::utils)+
        std::string(pbr_shadow_reference::globals)+std::string(shadow_bindings)+
        std::string(pbr_shadow_reference::shadow_sampling);
}
inline std::string native_fetch() {
    return std::string(pbr_shader_reference::maths)+std::string(pbr_shadow_reference::color_operations)+
        std::string(pbr_shader_reference::utils)+std::string(pbr_shadow_reference::globals)+
        std::string(pbr_shader_reference::mesh_view_types)+
        "\n@group(0) @binding(1) var<uniform> lights:Lights;\n"
        "#if AVAILABLE_STORAGE_BUFFER_BINDINGS>=3\n@group(0) @binding(8) var<storage,read> clusterable_objects:ClusterableObjects;\n"
        "#else\n@group(0) @binding(8) var<uniform> clusterable_objects:ClusterableObjects;\n#endif\n"+
        std::string(shadow_bindings)+std::string(pbr_shadow_reference::shadow_sampling)+
        std::string(pbr_shadow_reference::shadows);
}

class ShadowShaderGraphics : public Graphics {
protected:
    void initialize_shadow(render::Backends backend,bool uniform=false) {
        epix::task::IoTaskPool::get_or_init(epix::task::TaskPoolBuilder{}.num_threads(4).build());
        app.add_events<epix::window::WindowClosed>();
        app.add_plugins(epix::time::TimePlugin{},epix::transform::TransformPlugin{},epix::camera::CameraPlugin{},
            assets::AssetPlugin{},epix::image::ImagePlugin{},epix::mesh::MeshPlugin{},shader::ShaderPlugin{},render::FrameCountPlugin{});
        render::WgpuSettings settings;settings.backends=backend;
        if(uniform) {
            auto limits=settings.limits;
            limits.maxStorageBuffersPerShaderStage=0;
            settings.constrained_limits=limits;
        }
        app.add_plugins(render::RenderPlugin{.render_creation=render::RenderCreation::automatic(std::move(settings)),
            .synchronous_pipeline_compilation=true});
        device=app.resource<wgpu::Device>();queue=app.resource<wgpu::Queue>();
        device.pushErrorScope(wgpu::ErrorFilter::eValidation);
        wgpu::Limits limits{};ASSERT_EQ(device.getLimits(&limits),wgpu::Status::eSuccess);
        ASSERT_EQ(limits.maxStorageBuffersPerShaderStage==0,uniform);
        // Load and retain through PbrPlugin, with no test-owned library handles
        // or replacement shader source that could hide missing registration.
        app.add_plugins(epix::core_graph::CoreGraphPlugin{},pbr::PbrPlugin{.supports_storage_buffers=!uniform});
        app.resource_scope([&](epix::app::internal::Plugins& plugins){plugins.ready_all(app);});
    }
    wgpu::Texture depth_pattern(unsigned layers) {
        constexpr std::string_view code=R"wgsl(
struct Pattern { layer:f32,width:f32,padding:vec2<f32> }
@group(0) @binding(0) var<uniform> pattern:Pattern;
@vertex fn vertex(@builtin(vertex_index) id:u32)->@builtin(position) vec4<f32> {
    let positions=array(vec2(-1.0,-1.0),vec2(3.0,-1.0),vec2(-1.0,3.0));return vec4(positions[id],0.0,1.0);
}
@fragment fn depth(@builtin(position) position:vec4<f32>)->@builtin(frag_depth) f32 {
    return 0.1+0.025*pattern.layer+select(0.0,0.48,position.x>=pattern.width*0.5)+select(0.0,0.1,position.y>=pattern.width*0.5);
}
)wgsl";
        const auto module=device.createShaderModule(wgpu::ShaderModuleDescriptor{}.setNextInChain(wgpu::ShaderSourceWGSL{}.setCode(code)));
        const auto layout=device.createBindGroupLayout(wgpu::BindGroupLayoutDescriptor{}.setEntries(std::array{
            wgpu::BindGroupLayoutEntry{}.setBinding(0).setVisibility(wgpu::ShaderStage::eFragment)
                .setBuffer(wgpu::BufferBindingLayout{}.setType(wgpu::BufferBindingType::eUniform).setMinBindingSize(16))}));
        const auto pipeline_layout=device.createPipelineLayout(wgpu::PipelineLayoutDescriptor{}.setBindGroupLayouts(std::array{layout}));
        const auto pipeline=device.createRenderPipeline(wgpu::RenderPipelineDescriptor{}.setLayout(pipeline_layout)
            .setVertex(wgpu::VertexState{}.setModule(module).setEntryPoint("vertex"))
            .setFragment(wgpu::FragmentState{}.setModule(module).setEntryPoint("depth"))
            .setDepthStencil(wgpu::DepthStencilState{}.setFormat(wgpu::TextureFormat::eDepth32Float)
                .setDepthWriteEnabled(wgpu::OptionalBool::eTrue).setDepthCompare(wgpu::CompareFunction::eAlways)));
        const auto texture=device.createTexture(wgpu::TextureDescriptor{}.setSize({64,64,layers})
            .setFormat(wgpu::TextureFormat::eDepth32Float).setUsage(wgpu::TextureUsage::eRenderAttachment|wgpu::TextureUsage::eTextureBinding));
        const auto encoder=device.createCommandEncoder();
        std::vector<wgpu::Buffer> buffers;std::vector<wgpu::BindGroup> groups;std::vector<wgpu::TextureView> views;
        for(unsigned layer=0;layer<layers;++layer) {
            const std::array values{float(layer),64.0f,0.0f,0.0f};
            auto buffer=device.createBuffer(wgpu::BufferDescriptor{}.setSize(16).setUsage(wgpu::BufferUsage::eUniform|wgpu::BufferUsage::eCopyDst));
            queue.writeBuffer(buffer,0,values.data(),16);
            auto group=device.createBindGroup(wgpu::BindGroupDescriptor{}.setLayout(layout).setEntries(std::array{
                wgpu::BindGroupEntry{}.setBinding(0).setBuffer(buffer).setSize(16)}));
            auto view=texture.createView(wgpu::TextureViewDescriptor{}.setDimension(wgpu::TextureViewDimension::e2D)
                .setBaseArrayLayer(layer).setArrayLayerCount(1));
            const auto pass=encoder.beginRenderPass(wgpu::RenderPassDescriptor{}.setDepthStencilAttachment(
                render::render_resource::DepthAttachment{view,0.0f}.get_attachment(wgpu::StoreOp::eStore)));
            pass.setPipeline(pipeline);pass.setBindGroup(0,group,std::span<const std::uint32_t>{});pass.draw(3,1,0,0);pass.end();
            buffers.push_back(buffer);groups.push_back(group);views.push_back(view);
        }
        queue.submit(encoder.finish());
        device.poll(wgpu::Bool{true});
        return texture;
    }
};

class ShadowTextureGraphics : public ShadowShaderGraphics,
    public testing::WithParamInterface<std::tuple<render::Backends,bool>> {
protected:
    void setup_device() { initialize_shadow(std::get<0>(GetParam())); }
};
}  // namespace pbr_shadow_test
