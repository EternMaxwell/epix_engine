#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/image.hpp>
#include <epix/pbr/material_bind_groups.hpp>
#include <epix/render.hpp>
#include <epix/shader.hpp>
#include <epix/task.hpp>
#include <epix/time.hpp>
#include <epix/window.hpp>
#include <gtest/gtest.h>
#include <array>
#include <cstring>
#include <memory>

namespace {
namespace render=epix::render;
namespace rr=render::render_resource;
namespace pbr=epix::pbr;

class MaterialBindingArrays : public testing::TestWithParam<bool> {};

TEST_P(MaterialBindingArrays, SamplesEachAllocatedTextureSamplerAndBuffer) {
    epix::task::IoTaskPool::get_or_init(epix::task::TaskPoolBuilder{}.num_threads(4).build());
    auto app=epix::app::App::create();
    app.add_events<epix::window::WindowClosed>();
    app.add_plugins(epix::time::TimePlugin{},epix::assets::AssetPlugin{},
                    epix::image::ImagePlugin{},epix::shader::ShaderPlugin{});
    render::WgpuSettings settings;settings.backends=render::Backends::Vulkan;
    if(!GetParam()) settings.disabled_features.emplace(
        std::initializer_list<wgpu::FeatureName>{wgpu::FeatureName::ePartiallyBoundBindingArray});
    ASSERT_NO_THROW(app.add_plugins(render::RenderPlugin{
        .render_creation=render::RenderCreation::automatic(std::move(settings)),
        .synchronous_pipeline_compilation=true}));
    auto& world=app.get_sub_app_mut(render::Render)->get().world_mut();
    const auto device=world.resource<wgpu::Device>();
    const auto queue=world.resource<wgpu::Queue>();
    EXPECT_EQ(bool(device.hasFeature(wgpu::FeatureName::ePartiallyBoundBindingArray)),GetParam());
    device.pushErrorScope(wgpu::ErrorFilter::eValidation);
    const auto no_validation_error=[&] {
        struct Error {bool done=false;wgpu::ErrorType type{};std::string message;};
        const auto error=std::make_shared<Error>();
        device.popErrorScope(wgpu::PopErrorScopeCallbackInfo().setMode(wgpu::CallbackMode::eAllowProcessEvents)
            .setCallback(wgpu::PopErrorScopeCallback([error](wgpu::PopErrorScopeStatus status,wgpu::ErrorType type,wgpu::StringView text) {
                EXPECT_EQ(status,wgpu::PopErrorScopeStatus::eSuccess);
                error->done=true;error->type=type;error->message=std::string(std::string_view(text));
            })));
        for(unsigned i=0;i<1000 && !error->done;++i)device.poll(wgpu::Bool(true));
        EXPECT_TRUE(error->done);EXPECT_EQ(error->type,wgpu::ErrorType::eNoError)<<error->message;
        return error->done && error->type==wgpu::ErrorType::eNoError;
    };

    // Capacity counts resources across all arrays, not materials or one array.
    constexpr std::uint32_t capacity=8;
    rr::BindlessDescriptor descriptor;
    descriptor.resources={rr::BindlessResourceType::Texture2d,rr::BindlessResourceType::SamplerFiltering,
                          rr::BindlessResourceType::Buffer};
    descriptor.buffers.push_back({.binding_number=rr::BindingNumber{10},.bindless_index=rr::BindlessIndex{2}});
    descriptor.index_tables.push_back({.indices={.start=rr::BindlessIndex{0},.end=rr::BindlessIndex{3}},
                                      .binding_number=rr::BindingNumber{0}});
    auto entries=rr::create_bindless_bind_group_layout_entries(3,capacity,rr::BindingNumber{0});
    entries.push_back(rr::binding_types::storage_buffer_read_only(false,16).count(capacity)
                         .build(10,wgpu::ShaderStage::eCompute));
    const auto layout=render::BindGroupLayoutDescriptor::create("material array sampling",entries);
    auto allocator=pbr::MaterialBindGroupAllocator::make(device,"material arrays",descriptor,layout,
                                                         rr::BindlessSlabResourceLimit{capacity});
    const std::array<std::array<std::uint8_t,8>,2> texels{{
        {32,64,128,255,64,128,32,255},{192,32,64,255,128,64,192,255}}};
    std::array<wgpu::Texture,2> textures;
    for(unsigned i=0;i<2;++i) {
        textures[i]=device.createTexture(wgpu::TextureDescriptor().setSize({2,1,1})
            .setDimension(wgpu::TextureDimension::e2D).setFormat(wgpu::TextureFormat::eRGBA8Unorm)
            .setUsage(wgpu::TextureUsage::eCopyDst|wgpu::TextureUsage::eTextureBinding));
        queue.writeTexture(wgpu::TexelCopyTextureInfo().setTexture(textures[i]),texels[i].data(),texels[i].size(),
            wgpu::TexelCopyBufferLayout().setBytesPerRow(8).setRowsPerImage(1),{2,1,1});
        const auto sampler=device.createSampler(wgpu::SamplerDescriptor().setAddressModeU(
            i==0?wgpu::AddressMode::eClampToEdge:wgpu::AddressMode::eRepeat));
        const auto buffer=device.createBuffer(wgpu::BufferDescriptor().setSize(16)
            .setUsage(wgpu::BufferUsage::eStorage|wgpu::BufferUsage::eCopyDst));
        const std::array<float,4> values{float(i+7),0,0,0};
        queue.writeBuffer(buffer,0,values.data(),sizeof(values));
        rr::BindingResources resources;
        resources.push_back(0,rr::BindingResources::texture_view(wgpu::TextureViewDimension::e2D,textures[i].createView()));
        resources.push_back(1,rr::BindingResources::sampler(wgpu::SamplerBindingType::eFiltering,sampler));
        resources.push_back(2,rr::BindingResources::buffer(buffer));
        const auto id=allocator.allocate_unprepared(rr::UnpreparedBindGroup{.bindings=std::move(resources)},layout);
        ASSERT_EQ(id.group.index,0u);ASSERT_EQ(id.slot.slot,i);
    }
    wgpu::SamplerDescriptor comparison;comparison.setCompare(wgpu::CompareFunction::eAlways);
    const pbr::FallbackBindlessResources fallback{device.createSampler(),device.createSampler(),device.createSampler(comparison)};
    auto& server=world.resource<render::PipelineServer>();
    allocator.prepare_bind_groups(device,queue,server,fallback,world.resource<render::texture::FallbackImage>());
    allocator.write_buffers(device,queue);
    const auto output=device.createBuffer(wgpu::BufferDescriptor().setSize(32)
        .setUsage(wgpu::BufferUsage::eStorage|wgpu::BufferUsage::eCopySrc));
    const auto readback=device.createBuffer(wgpu::BufferDescriptor().setSize(32)
        .setUsage(wgpu::BufferUsage::eCopyDst|wgpu::BufferUsage::eMapRead));
    const auto output_layout=device.createBindGroupLayout(wgpu::BindGroupLayoutDescriptor().setEntries(
        std::array{rr::binding_types::storage_buffer(false,32).build(0,wgpu::ShaderStage::eCompute)}));
    const auto output_group=device.createBindGroup(wgpu::BindGroupDescriptor().setLayout(output_layout).setEntries(
        std::array{wgpu::BindGroupEntry().setBinding(0).setBuffer(output).setSize(32)}));
    const auto module=device.createShaderModule(wgpu::ShaderModuleDescriptor().setNextInChain(
        wgpu::ShaderSourceWGSL().setCode(R"wgsl(
struct Values { value:vec4<f32>, };
@group(0) @binding(0) var<storage,read> indices:array<u32>;
@group(0) @binding(1) var samplers:binding_array<sampler>;
@group(0) @binding(5) var textures:binding_array<texture_2d<f32>>;
@group(0) @binding(10) var<storage,read> buffers:binding_array<Values>;
@group(1) @binding(0) var<storage,read_write> output:array<vec4<f32>>;
@compute @workgroup_size(1) fn main(@builtin(global_invocation_id) id:vec3<u32>) {
    let slot=id.x*3u;
    let color=textureSampleLevel(textures[indices[slot]],samplers[indices[slot+1u]],vec2<f32>(1.25,0.5),0.0);
    output[id.x]=vec4<f32>(color.rgb,buffers[indices[slot+2u]].value.x);
}
)wgsl")));
    ASSERT_TRUE(no_validation_error());
    device.pushErrorScope(wgpu::ErrorFilter::eValidation);
    const auto pipeline=device.createComputePipeline(wgpu::ComputePipelineDescriptor().setLayout(
        device.createPipelineLayout(wgpu::PipelineLayoutDescriptor().setBindGroupLayouts(
            std::array{server.get_bind_group_layout(layout),output_layout})))
        .setCompute(wgpu::ComputeState().setModule(module).setEntryPoint("main")));
    const auto encoder=device.createCommandEncoder();
    const auto pass=encoder.beginComputePass();
    pass.setPipeline(pipeline);
    const auto slab=allocator.get(pbr::MaterialBindGroupIndex{0});ASSERT_TRUE(slab);
    ASSERT_NE(slab->bind_group(),nullptr);
    pass.setBindGroup(0,*slab->bind_group(),std::span<const std::uint32_t>{});
    pass.setBindGroup(1,output_group,std::span<const std::uint32_t>{});
    pass.dispatchWorkgroups(2,1,1);pass.end();
    encoder.copyBufferToBuffer(output,0,readback,0,32);queue.submit(encoder.finish());
    struct Result {bool done=false;bool valid=false;std::array<float,8> values{};};
    const auto result=std::make_shared<Result>();
    readback.mapAsync(wgpu::MapMode::eRead,0,32,wgpu::BufferMapCallbackInfo()
        .setMode(wgpu::CallbackMode::eAllowProcessEvents).setCallback(wgpu::BufferMapCallback(
            [result,readback](wgpu::MapAsyncStatus status,wgpu::StringView) {
                result->done=true;if(status!=wgpu::MapAsyncStatus::eSuccess)return;
                std::memcpy(result->values.data(),readback.getConstMappedRange(0,32),32);
                readback.unmap();result->valid=true;
            })));
    for(unsigned i=0;i<1000 && !result->done;++i)device.poll(wgpu::Bool(true));
    ASSERT_TRUE(result->valid);
    const std::array<float,8> expected{64.0f/255,128.0f/255,32.0f/255,7,192.0f/255,32.0f/255,64.0f/255,8};
    for(unsigned i=0;i<8;++i) EXPECT_NEAR(result->values[i],expected[i],0.0001f)<<"channel="<<i;
    ASSERT_TRUE(no_validation_error());
}

INSTANTIATE_TEST_SUITE_P(PartialAndPadded,MaterialBindingArrays,testing::Bool());
}  // namespace
