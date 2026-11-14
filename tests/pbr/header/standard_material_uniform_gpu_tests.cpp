#include <gtest/gtest.h>

#include <bit>
#include <cstring>
#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/camera.hpp>
#include <epix/image.hpp>
#include <epix/mesh.hpp>
#include <epix/render.hpp>
#include <epix/shader.hpp>
#include <epix/task.hpp>
#include <epix/time.hpp>
#include <epix/transform.hpp>
#include <epix/window.hpp>
#include <memory>
#include <thread>

#include "standard_material_uniform_fixture.hpp"

namespace {
namespace render = epix::render;
namespace assets = epix::assets;
namespace shader = epix::shader;
using namespace standard_material_test;

class StandardMaterialUniformGpu : public testing::TestWithParam<bool> {};

TEST_P(StandardMaterialUniformGpu, GraphicsReadsEveryFieldAndTheNativeArrayStride) {
    epix::task::IoTaskPool::get_or_init(epix::task::TaskPoolBuilder{}.num_threads(4).build());
    auto app = epix::app::App::create();
    app.add_events<epix::window::WindowClosed>();
    app.add_plugins(epix::time::TimePlugin{}, epix::camera::CameraPlugin{}, assets::AssetPlugin{},
                    epix::image::ImagePlugin{}, epix::mesh::MeshPlugin{}, epix::transform::TransformPlugin{},
                    shader::ShaderPlugin{}, render::FrameCountPlugin{});
    ASSERT_NO_THROW(app.add_plugins(render::RenderPlugin{.synchronous_pipeline_compilation = true}));
    const auto& world = app.get_sub_app_mut(render::Render)->get().world();
    const auto device = world.resource<wgpu::Device>();
    const auto queue  = world.resource<wgpu::Queue>();
    device.pushErrorScope(wgpu::ErrorFilter::eValidation);
    std::string source = R"slang(
struct StandardMaterialUniform {
    float4 base_color; float4 emissive; float4 attenuation_color;
    column_major float3x3 uv_transform;
    float3 reflectance; float roughness;
    float metallic; float diffuse_transmission; float specular_transmission; float thickness;
    float ior; float attenuation_distance; float clearcoat; float clearcoat_perceptual_roughness;
    float anisotropy_strength; float2 anisotropy_rotation;
    uint flags; float alpha_cutoff; float parallax_depth_scale; float max_parallax_layer_count;
    float lightmap_exposure; uint max_relief_mapping_search_steps; uint deferred_lighting_pass_id;
};
)slang";
    if (GetParam())
        source += "[[vk::binding(0,0)]] StructuredBuffer<StandardMaterialUniform> materials;\n";
    else
        source +=
            "struct Materials { StandardMaterialUniform materials[2]; };\n"
            "[[vk::binding(0,0)]] ConstantBuffer<Materials> inputs;\n"
            "#define materials inputs.materials\n";
    source += R"slang(
[shader("vertex")]
float4 vertex(uint id: SV_VulkanVertexID): SV_Position {
    return float4(id == 1u ? 3.0 : -1.0, id == 2u ? 3.0 : -1.0, 0, 1);
}
[shader("fragment")]
float4 fragment(float4 position: SV_Position): SV_Target0 {
    uint i=uint(position.y);
    switch(uint(position.x)) {
    case 0: return materials[i].base_color;
    case 1: return materials[i].emissive;
    case 2: return materials[i].attenuation_color;
    case 3: return float4(materials[i].uv_transform[0][0], materials[i].uv_transform[1][0], materials[i].uv_transform[2][0], 0);
    case 4: return float4(materials[i].uv_transform[0][1], materials[i].uv_transform[1][1], materials[i].uv_transform[2][1], 0);
    case 5: return float4(materials[i].uv_transform[0][2], materials[i].uv_transform[1][2], materials[i].uv_transform[2][2], 0);
    case 6: return float4(materials[i].reflectance, materials[i].roughness);
    case 7: return float4(materials[i].metallic, materials[i].diffuse_transmission, materials[i].specular_transmission, materials[i].thickness);
    case 8: return float4(materials[i].ior, materials[i].attenuation_distance, materials[i].clearcoat, materials[i].clearcoat_perceptual_roughness);
    case 9: return float4(materials[i].anisotropy_strength, 0, materials[i].anisotropy_rotation);
    case 10: return float4(asfloat(materials[i].flags), materials[i].alpha_cutoff, materials[i].parallax_depth_scale, materials[i].max_parallax_layer_count);
    default: return float4(materials[i].lightmap_exposure, asfloat(materials[i].max_relief_mapping_search_steps), asfloat(materials[i].deferred_lighting_pass_id), 0);
    }
}
)slang";
    const auto handle = app.resource_mut<assets::Assets<shader::Shader>>().emplace(
        shader::Shader::from_slang(source, "standard_material/uniform_layout.slang"));
    const auto layout = render::BindGroupLayoutDescriptor::create(
        "standard material layout oracle",
        std::array{wgpu::BindGroupLayoutEntry()
                       .setBinding(0)
                       .setVisibility(wgpu::ShaderStage::eFragment)
                       .setBuffer(wgpu::BufferBindingLayout()
                                      .setType(GetParam() ? wgpu::BufferBindingType::eReadOnlyStorage
                                                          : wgpu::BufferBindingType::eUniform)
                                      .setMinBindingSize(384))});
    auto& server        = app.resource<render::PipelineServer>();
    const auto pipeline = server.queue_render_pipeline(render::RenderPipelineDescriptor{
        .label     = "standard material uniform graphics oracle",
        .layouts   = {layout},
        .vertex    = render::VertexState{.shader = handle, .entry_point = std::string("vertex")},
        .primitive = wgpu::PrimitiveState().setTopology(wgpu::PrimitiveTopology::eTriangleList),
        .fragment =
            render::FragmentState{.shader      = handle,
                                  .entry_point = std::string("fragment"),
                                  .targets = {wgpu::ColorTargetState().setFormat(wgpu::TextureFormat::eRGBA32Float)}}});
    for (unsigned attempt = 0; attempt < 10000 && !server.get_render_pipeline(pipeline); ++attempt) {
        app.run_schedule(epix::app::PreUpdate);
        app.run_schedule(epix::app::PostUpdate);
        app.run_schedule(epix::app::Last);
        std::this_thread::yield();
    }
    ASSERT_TRUE(server.get_render_pipeline(pipeline));
    std::array<Uniform, 2> values{fixture(), fixture()};
    values[1].base_color.x = 99;
    const auto bytes       = rr::encode_shader_values<Uniform>(values);
    const auto buffer      = rr::create_buffer_with_data(device, std::as_bytes(std::span{bytes}),
                                                         wgpu::BufferUsage::eUniform | wgpu::BufferUsage::eStorage);
    const auto group       = device.createBindGroup(
        wgpu::BindGroupDescriptor()
            .setLayout(server.get_bind_group_layout(layout))
            .setEntries(std::array{wgpu::BindGroupEntry().setBinding(0).setBuffer(buffer).setSize(384)}));
    const auto texture =
        device.createTexture(wgpu::TextureDescriptor()
                                 .setDimension(wgpu::TextureDimension::e2D)
                                 .setSize({12, 2, 1})
                                 .setMipLevelCount(1)
                                 .setSampleCount(1)
                                 .setFormat(wgpu::TextureFormat::eRGBA32Float)
                                 .setUsage(wgpu::TextureUsage::eRenderAttachment | wgpu::TextureUsage::eCopySrc));
    const auto view     = texture.createView();
    const auto readback = device.createBuffer(
        wgpu::BufferDescriptor().setSize(512).setUsage(wgpu::BufferUsage::eCopyDst | wgpu::BufferUsage::eMapRead));
    const auto encoder = device.createCommandEncoder();
    const auto pass    = encoder.beginRenderPass(
        wgpu::RenderPassDescriptor().setColorAttachments(std::array{wgpu::RenderPassColorAttachment()
                                                                        .setView(view)
                                                                        .setLoadOp(wgpu::LoadOp::eClear)
                                                                        .setStoreOp(wgpu::StoreOp::eStore)
                                                                        .setClearValue(wgpu::Color(0, 0, 0, 0))}));
    pass.setPipeline(server.get_render_pipeline(pipeline)->get().pipeline());
    pass.setBindGroup(0, group, std::span<const std::uint32_t>{});
    pass.draw(3, 1, 0, 0);
    pass.end();
    encoder.copyTextureToBuffer(wgpu::TexelCopyTextureInfo().setTexture(texture),
                                wgpu::TexelCopyBufferInfo().setBuffer(readback).setLayout(
                                    wgpu::TexelCopyBufferLayout().setBytesPerRow(256).setRowsPerImage(2)),
                                {12, 2, 1});
    queue.submit(encoder.finish());
    struct Pixels {
        bool done  = false;
        bool valid = false;
        std::array<std::array<std::uint32_t, 48>, 2> words{};
    };
    const auto pixels = std::make_shared<Pixels>();
    readback.mapAsync(
        wgpu::MapMode::eRead, 0, 512,
        wgpu::BufferMapCallbackInfo()
            .setMode(wgpu::CallbackMode::eAllowProcessEvents)
            .setCallback(wgpu::BufferMapCallback([pixels, readback](wgpu::MapAsyncStatus status, wgpu::StringView) {
                pixels->done = true;
                if (status != wgpu::MapAsyncStatus::eSuccess) return;
                const auto* mapped = static_cast<const std::uint8_t*>(readback.getConstMappedRange(0, 512));
                for (unsigned row = 0; row < 2; ++row) std::memcpy(pixels->words[row].data(), mapped + row * 256, 192);
                readback.unmap();
                pixels->valid = true;
            })));
    for (unsigned attempt = 0; attempt < 1000 && !pixels->done; ++attempt) device.poll(wgpu::Bool(true));
    ASSERT_TRUE(pixels->valid);
    for (unsigned row = 0; row < 2; ++row) {
        auto expected = native_words;
        if (row == 1) expected[0] = std::bit_cast<std::uint32_t>(99.0f);
        for (unsigned word = 0; word < 48; ++word)
            EXPECT_EQ(pixels->words[row][word], expected[word]) << "record " << row << " word " << word;
    }
    struct Validation {
        bool done = false;
        wgpu::ErrorType type{};
        std::string message;
    };
    const auto validation = std::make_shared<Validation>();
    device.popErrorScope(
        wgpu::PopErrorScopeCallbackInfo()
            .setMode(wgpu::CallbackMode::eAllowProcessEvents)
            .setCallback(wgpu::PopErrorScopeCallback(
                [validation](wgpu::PopErrorScopeStatus status, wgpu::ErrorType type, wgpu::StringView message) {
                    EXPECT_EQ(status, wgpu::PopErrorScopeStatus::eSuccess);
                    validation->type    = type;
                    validation->message = std::string(std::string_view(message));
                    validation->done    = true;
                })));
    for (unsigned attempt = 0; attempt < 1000 && !validation->done; ++attempt) device.poll(wgpu::Bool(true));
    ASSERT_TRUE(validation->done);
    EXPECT_EQ(validation->type, wgpu::ErrorType::eNoError) << validation->message;
}

INSTANTIATE_TEST_SUITE_P(UniformAndStorage,
                         StandardMaterialUniformGpu,
                         testing::Bool(),
                         [](const testing::TestParamInfo<bool>& info) { return info.param ? "Storage" : "Uniform"; });
}  // namespace
