#pragma once

#include "../../render/header/shared_shader_libraries_fixture.hpp"
#include "lightmap_shader_reference.hpp"
#include <epix/core_graph.hpp>
#include <epix/pbr/mesh_bindings.hpp>
#include <epix/pbr/pbr_plugin.hpp>
#include <algorithm>
#include <cmath>
#include <tuple>

namespace pbr_lightmap_test {
using namespace shared_shader_test;
namespace pbr = epix::pbr;

inline constexpr std::string_view slang_driver = R"slang(
import epix.lightmap;
[shader("vertex")]
float4 vertex(uint id:SV_VulkanVertexID):SV_Position {
    return float4(id==1u?3.0:-1.0,id==2u?3.0:-1.0,0.0,1.0);
}
[shader("fragment")]
float4 fragment(float4 position:SV_Position):SV_Target {
    uint instance=uint(position.x)%4u;
    float2 uv=(position.xy-0.5)/float2(32.0,11.0)*float2(1.7,1.6)-float2(0.35,0.3);
    // Four row bands fit the complete atlas in a 4-pixel strip. Implicit
    // sampling would minify into the contrasting mip; SampleLevel must not.
    if(position.y>=8.0) uv=float2(frac(position.x/4.0),frac(position.y/2.0));
    uint row=uint(position.y)/4u;
    float exposure=row==0u?0.0:(row==1u?0.35:1.7);
    return float4(lightmap(uv,exposure,instance),1.0);
}
)slang";
inline constexpr std::string_view wgsl_driver = R"wgsl(
@vertex fn vertex(@builtin(vertex_index) id:u32)->@builtin(position) vec4<f32> {
    let positions=array(vec2(-1.0,-1.0),vec2(3.0,-1.0),vec2(-1.0,3.0));
    return vec4(positions[id],0.0,1.0);
}
@fragment fn fragment(@builtin(position) position:vec4<f32>)->@location(0) vec4<f32> {
    let instance=u32(position.x)%4u;
    var uv=(position.xy-0.5)/vec2(32.0,11.0)*vec2(1.7,1.6)-vec2(0.35,0.3);
    if position.y>=8.0 {uv=vec2(fract(position.x/4.0),fract(position.y/2.0));}
    let row=u32(position.y)/4u;
    let exposure=select(select(1.7,0.35,row==1u),0.0,row==0u);
    return vec4(lightmap(uv,exposure,instance),1.0);
}
)wgsl";

class LightmapGraphics : public Graphics {
protected:
    wgpu::Limits limits{};
    void initialize_lightmap(render::Backends backend, bool uniform, bool arrays=false) {
        epix::task::IoTaskPool::get_or_init(epix::task::TaskPoolBuilder{}.num_threads(4).build());
        app.add_events<epix::window::WindowClosed>();
        app.add_plugins(epix::time::TimePlugin{}, epix::transform::TransformPlugin{},
            epix::camera::CameraPlugin{}, assets::AssetPlugin{}, epix::image::ImagePlugin{},
            epix::mesh::MeshPlugin{}, shader::ShaderPlugin{}, render::FrameCountPlugin{});
        render::WgpuSettings settings;
        settings.backends=backend;
        if (uniform) {
            auto constrained=settings.limits;
            constrained.maxStorageBuffersPerShaderStage=0;
            settings.constrained_limits=constrained;
        }
        if (!arrays) settings.disabled_features.emplace(
            std::initializer_list<wgpu::FeatureName>{wgpu::FeatureName::eTextureBindingArray});
        app.add_plugins(render::RenderPlugin{.render_creation=render::RenderCreation::automatic(std::move(settings)),
            .synchronous_pipeline_compilation=true});
        device=app.resource<wgpu::Device>();
        queue=app.resource<wgpu::Queue>();
        device.pushErrorScope(wgpu::ErrorFilter::eValidation);
        ASSERT_EQ(device.getLimits(&limits),wgpu::Status::eSuccess);
        ASSERT_EQ(limits.maxStorageBuffersPerShaderStage==0,uniform);
        ASSERT_EQ(bool(device.hasFeature(wgpu::FeatureName::eTextureBindingArray)),arrays);
        // Actual plugin publication/ownership, rather than injected copies of
        // production source or a manually assembled ShaderCache import graph.
        app.add_plugins(epix::core_graph::CoreGraphPlugin{},pbr::PbrPlugin{.supports_storage_buffers=!uniform});
        app.resource_scope([&](epix::app::internal::Plugins& plugins){plugins.ready_all(app);});
    }

    pbr::LightmapSlab texture_slab(bool arrays, bool linear) {
        pbr::LightmapSlab slab;
        const unsigned count=arrays?4u:1u;
        for (unsigned slot=0;slot<count;++slot) {
            const unsigned width=8u+slot*4u,height=8u+slot*2u;
            const auto texture=device.createTexture(wgpu::TextureDescriptor{}.setSize({width,height,1})
                .setMipLevelCount(2).setFormat(wgpu::TextureFormat::eRGBA8Unorm)
                .setUsage(wgpu::TextureUsage::eTextureBinding|wgpu::TextureUsage::eCopyDst));
            for (unsigned mip=0;mip<2;++mip) {
                const unsigned w=width>>mip,h=height>>mip;
                std::vector<std::array<std::uint8_t,4>> texels(w*h);
                for (unsigned y=0;y<h;++y) for (unsigned x=0;x<w;++x) {
                    texels[y*w+x]=mip?std::array<std::uint8_t,4>{255,0,255,255}:
                        std::array<std::uint8_t,4>{std::uint8_t((x*31+y*13+slot*41)%240),
                            std::uint8_t((x*7+y*47+slot*23)%240),
                            std::uint8_t((x*53+y*11+slot*67)%240),255};
                }
                queue.writeTexture(wgpu::TexelCopyTextureInfo{}.setTexture(texture).setMipLevel(mip),
                    texels.data(),texels.size()*4,wgpu::TexelCopyBufferLayout{}.setBytesPerRow(w*4).setRowsPerImage(h),{w,h,1});
            }
            const auto filter=linear?wgpu::FilterMode::eLinear:wgpu::FilterMode::eNearest;
            // The contrasting second mip exposes an incorrect explicit LOD;
            // both the production helper and native oracle require mip zero.
            auto sampler=device.createSampler(wgpu::SamplerDescriptor{}.setMinFilter(filter).setMagFilter(filter));
            slab.lightmaps.push_back({.gpu_image={.texture=texture,.texture_view=texture.createView(),
                .texture_format=wgpu::TextureFormat::eRGBA8Unorm,.sampler=sampler,.size={width,height,1},.mip_level_count=2}});
        }
        return slab;
    }

    // The real mesh layout has a dynamic uniform-buffer offset. Keep that
    // contract, including the actual device-dependent batch range, rather than
    // weakening the layout to fit Graphics::draw's no-offset helper.
    void draw_lightmap(shader::Shader source, const render::BindGroupLayoutDescriptor& layout,
        const wgpu::BindGroup& group, std::vector<shader::ShaderDefVal> defs, bool uniform) {
        pixels.clear();
        constexpr unsigned width=33,height=12,row_bytes=768;
        auto& server=app.resource<render::PipelineServer>();
        const auto empty=render::BindGroupLayoutDescriptor::create("lightmap empty view",std::vector<wgpu::BindGroupLayoutEntry>{});
        const auto empty_group=device.createBindGroup(wgpu::BindGroupDescriptor{}.setLayout(server.get_bind_group_layout(empty)));
        const auto handle=app.resource_mut<assets::Assets<shader::Shader>>().emplace(std::move(source));
        const auto id=server.queue_render_pipeline(render::RenderPipelineDescriptor{
            .label="actual lightmap library consumer",.layouts={empty,empty,layout},
            .vertex=render::VertexState{.shader=handle,.shader_defs=defs,.entry_point=std::string("vertex")},
            .primitive=wgpu::PrimitiveState{}.setTopology(wgpu::PrimitiveTopology::eTriangleList),
            .fragment=render::FragmentState{.shader=handle,.shader_defs=std::move(defs),.entry_point=std::string("fragment"),
                .targets={wgpu::ColorTargetState{}.setFormat(wgpu::TextureFormat::eRGBA32Float)}}});
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(15);
        while (!server.get_render_pipeline(id)&&std::chrono::steady_clock::now()<deadline) {
            tick();std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const auto pipeline=server.get_render_pipeline(id);
        ASSERT_TRUE(pipeline) << "Lightmap shader did not create a graphics pipeline";
        const auto output=device.createTexture(wgpu::TextureDescriptor{}.setSize({width,height,1})
            .setFormat(wgpu::TextureFormat::eRGBA32Float).setUsage(wgpu::TextureUsage::eRenderAttachment|wgpu::TextureUsage::eCopySrc));
        const auto readback=device.createBuffer(wgpu::BufferDescriptor{}.setSize(row_bytes*height)
            .setUsage(wgpu::BufferUsage::eCopyDst|wgpu::BufferUsage::eMapRead));
        const auto encoder=device.createCommandEncoder();
        const auto view=output.createView();
        const auto pass=encoder.beginRenderPass(wgpu::RenderPassDescriptor{}.setColorAttachments(std::array{
            wgpu::RenderPassColorAttachment{}.setView(view).setLoadOp(wgpu::LoadOp::eClear).setStoreOp(wgpu::StoreOp::eStore)}));
        pass.setPipeline(pipeline->get().pipeline());
        pass.setBindGroup(0,empty_group,std::span<const std::uint32_t>{});
        pass.setBindGroup(1,empty_group,std::span<const std::uint32_t>{});
        const std::array<std::uint32_t,1> offsets{0};
        pass.setBindGroup(2,group,uniform?std::span<const std::uint32_t>{offsets}:std::span<const std::uint32_t>{});
        pass.draw(3,1,0,0);pass.end();
        encoder.copyTextureToBuffer(wgpu::TexelCopyTextureInfo{}.setTexture(output),
            wgpu::TexelCopyBufferInfo{}.setBuffer(readback).setLayout(wgpu::TexelCopyBufferLayout{}
                .setBytesPerRow(row_bytes).setRowsPerImage(height)),{width,height,1});
        queue.submit(encoder.finish());
        struct Read {std::atomic<bool> done{false};bool mapped=false;std::vector<std::array<float,4>> values;};
        const auto result=std::make_shared<Read>();
        readback.mapAsync(wgpu::MapMode::eRead,0,row_bytes*height,wgpu::BufferMapCallbackInfo{}
            .setMode(wgpu::CallbackMode::eAllowProcessEvents)
            .setCallback([result,readback](wgpu::MapAsyncStatus status,wgpu::StringView) {
                if (status==wgpu::MapAsyncStatus::eSuccess) {
                    const auto* bytes=static_cast<const std::byte*>(readback.getConstMappedRange(0,row_bytes*height));
                    result->values.resize(width*height);
                    for (unsigned y=0;y<height;++y) std::memcpy(result->values.data()+y*width,bytes+y*row_bytes,width*16);
                    readback.unmap();result->mapped=true;
                }
                result->done.store(true);
            }));
        for (unsigned i=0;i<1000&&!result->done.load();++i) device.poll(wgpu::Bool{true});
        ASSERT_TRUE(result->done.load());ASSERT_TRUE(result->mapped);
        pixels=std::move(result->values);
    }

    void compare(bool arrays, bool linear) {
        const bool uniform=limits.maxStorageBuffersPerShaderStage==0;
        const auto batch=render::render_resource::GpuArrayBuffer<pbr::MeshUniform>::batch_size(limits);
        std::vector<pbr::MeshUniform> records(batch.value_or(4));
        const std::array<epix::image::Rect,4> rects{{{{0,0},{1,1}},{{0.1f,0.22f},{0.61f,0.91f}},
            {{0.85f,0.72f},{0.12f,0.18f}},{{0.41f,0.63f},{0.41f,0.63f}}}};
        for (unsigned i=0;i<4;++i) {
            records[i].lightmap_uv_rect=pbr::pack_lightmap_uv_rect(rects[i]);
            records[i].material_and_lightmap_bind_group_slot=((arrays?i:0u)<<16u)|(0x1234u+i);
        }
        const auto buffer=device.createBuffer(wgpu::BufferDescriptor{}.setSize(records.size()*sizeof(records[0]))
            .setUsage((uniform?wgpu::BufferUsage::eUniform:wgpu::BufferUsage::eStorage)|wgpu::BufferUsage::eCopyDst));
        queue.writeBuffer(buffer,0,records.data(),records.size()*sizeof(records[0]));
        const auto layouts=pbr::MeshLayouts::make(limits,arrays);
        const auto slab=texture_slab(arrays,linear);
        const auto group=layouts.create_lightmapped(device,app.resource<render::PipelineServer>(),
            render::render_resource::BufferBinding{buffer,0,records.size()*sizeof(records[0])},slab,arrays);
        ASSERT_TRUE(group);
        std::vector<shader::ShaderDefVal> defs;
        if (batch) defs.push_back(shader::ShaderDefVal::from_uint("PER_OBJECT_BUFFER_BATCH_SIZE",*batch));
        if (arrays) defs.emplace_back("MULTIPLE_LIGHTMAPS_IN_ARRAY");
        const auto native=std::string(pbr_lightmap_reference::mesh)+std::string(pbr_lightmap_reference::lightmap)+std::string(wgsl_driver);
        for (bool bicubic:{false,true}) {
            SCOPED_TRACE(bicubic);
            if (bicubic) defs.emplace_back("LIGHTMAP_BICUBIC_SAMPLING");
            draw_lightmap(shader::Shader::from_wgsl(native,"lightmap-native.wgsl"),layouts.lightmapped,group,defs,uniform);
            ASSERT_EQ(pixels.size(),396u);const auto expected=pixels;
            draw_lightmap(shader::Shader::from_slang(std::string(slang_driver),"lightmap-import.slang"),layouts.lightmapped,group,defs,uniform);
            ASSERT_EQ(pixels.size(),expected.size());
            bool lit=false,hdr=false,not_mip_one=false;
            for (unsigned i=0;i<pixels.size();++i) for (unsigned c=0;c<4;++c) {
                ASSERT_TRUE(std::isfinite(pixels[i][c]))<<i<<':'<<c;
                ASSERT_TRUE(std::isfinite(expected[i][c]))<<i<<':'<<c;
                EXPECT_NEAR(pixels[i][c],expected[i][c],4e-4f)<<i<<':'<<c;
                if (c<3) {
                    if (i<33*4) EXPECT_EQ(pixels[i][c],0.0f);
                    lit|=pixels[i][c]>0.1f;hdr|=pixels[i][c]>1.0f;
                    if (c==1) not_mip_one|=pixels[i][c]>0.1f;
                } else EXPECT_EQ(pixels[i][c],1.0f);
            }
            EXPECT_TRUE(lit);EXPECT_TRUE(hdr);EXPECT_TRUE(not_mip_one);
        }
    }
};
}  // namespace pbr_lightmap_test
