#include "../../../examples/render/header/extended_material_types.hpp"
#include <epix/core_graph.hpp>
#include <epix/pbr/material_plugin.hpp>
#include <epix/pbr/pbr_plugin.hpp>
#include <epix/time.hpp>
#include <epix/window.hpp>
#include <gtest/gtest.h>
#include <thread>

namespace {
using namespace epix;
namespace demo = extended_material_demo;
namespace rr = render::render_resource;
using Material = demo::Combined;
using Group = rr::AsBindGroup<Material>;

class ExtendedMaterialGpu : public testing::TestWithParam<bool> {
   protected:
    app::App app = app::App::create();
    ecs::World* world = nullptr;
    wgpu::Device device;
    wgpu::Queue queue;
    std::vector<assets::Handle<Material>> handles;

    void SetUp() override {
        task::IoTaskPool::get_or_init(task::TaskPoolBuilder{}.num_threads(4).build());
        app.add_events<window::WindowClosed>();
        app.add_plugins(time::TimePlugin{}, camera::CameraPlugin{}, assets::AssetPlugin{}, image::ImagePlugin{},
                        mesh::MeshPlugin{}, transform::TransformPlugin{}, render::FrameCountPlugin{});
        render::WgpuSettings settings;
        if (GetParam()) {
            auto limits = settings.limits; limits.maxStorageBuffersPerShaderStage = 0;
            settings.constrained_limits = limits;
        }
        ASSERT_NO_THROW(app.add_plugins(render::RenderPlugin{
            .render_creation = render::RenderCreation::automatic(std::move(settings)),
            .synchronous_pipeline_compilation = true}));
        app.add_plugins(core_graph::CoreGraphPlugin{}, pbr::MaterialPlugin<Material>{}, pbr::PbrPlugin{});
        demo::register_shaders(app);
        app.resource_scope([&](app::internal::Plugins& plugins) { plugins.ready_all(app); });
        auto& render_app = app.get_sub_app_mut(render::Render)->get();
        world = &render_app.world_mut();
        world->insert_resource(pbr::DefaultOpaqueRendererMethod{});
        render_app.run_schedule(render::RenderStartup);
        device = world->resource<wgpu::Device>(); queue = world->resource<wgpu::Queue>();
        wgpu::Limits limits; ASSERT_EQ(device.getLimits(&limits), wgpu::Status::eSuccess);
        if (GetParam()) ASSERT_EQ(limits.maxStorageBuffersPerShaderStage, 0u);
        else ASSERT_GT(limits.maxStorageBuffersPerShaderStage, 0u);
        device.pushErrorScope(wgpu::ErrorFilter::eValidation);
    }
    void TearDown() override {
        if (!device) return;
        struct Result { bool done = false; wgpu::ErrorType type{}; std::string message; };
        const auto result = std::make_shared<Result>();
        device.popErrorScope(wgpu::PopErrorScopeCallbackInfo().setMode(wgpu::CallbackMode::eAllowProcessEvents)
            .setCallback(wgpu::PopErrorScopeCallback([result](wgpu::PopErrorScopeStatus status,
                wgpu::ErrorType type, wgpu::StringView message) {
                EXPECT_EQ(status, wgpu::PopErrorScopeStatus::eSuccess);
                result->done = true; result->type = type; result->message = std::string(std::string_view(message));
            })));
        for (unsigned n = 0; n < 1000 && !result->done; ++n) device.poll(wgpu::Bool(true));
        EXPECT_TRUE(result->done); EXPECT_EQ(result->type, wgpu::ErrorType::eNoError) << result->message;
    }
    std::optional<pbr::PreparedMaterial> prepare(Material material) {
        using Asset = render::erased_render_asset::ErasedRenderAsset<pbr::MeshMaterial3d<Material>>;
        const auto id = handles.emplace_back(app.resource_mut<assets::Assets<Material>>().emplace(material)).id();
        std::optional<pbr::PreparedMaterial> result;
        auto system = ecs::make_system_unique([&](Asset::Param params) {
            auto prepared = Asset::prepare_asset(std::move(material), id, params, nullptr);
            EXPECT_TRUE(prepared); if (prepared) result = std::move(*prepared);
        });
        system->initialize(*world); EXPECT_TRUE(system->run({}, *world)); system->apply_deferred(*world);
        return result;
    }
    void upload() {
        auto& allocator = *world->resource_mut<pbr::MaterialBindGroupAllocators>().get(meta::type_id<Material>());
        allocator.prepare_bind_groups(device, queue, world->resource<render::PipelineServer>(),
            world->resource<pbr::FallbackBindlessResources>(), world->resource<render::texture::FallbackImage>());
        allocator.write_buffers(device, queue);
    }
};

TEST_P(ExtendedMaterialGpu, TypedPreparationKeepsBothDataAndTheRealMeshSpecialization) {
    auto material = demo::materials()[1]; material.extension.swap = 0;
    const auto prepared = prepare(material); ASSERT_TRUE(prepared);
    const auto& properties = *prepared->properties;
    const auto data = properties.material_key.to_key<Group::Data>();
    EXPECT_EQ(data.base, 1); EXPECT_EQ(data.extension, 0);
    ASSERT_TRUE(properties.material_layout); ASSERT_EQ(properties.material_layout->entries.size(), 2u);
    EXPECT_EQ(properties.material_layout->entries[0].binding, 0u);
    EXPECT_EQ(properties.material_layout->entries[0].buffer.minBindingSize, 16u);
    EXPECT_EQ(properties.material_layout->entries[1].binding, 100u);
    EXPECT_EQ(properties.material_layout->entries[1].buffer.minBindingSize, 32u);
    EXPECT_FALSE(properties.bindless); EXPECT_FALSE(properties.shadows_enabled); EXPECT_TRUE(properties.prepass_enabled);
    EXPECT_EQ(properties.material_layout->label, Group::label());
    ASSERT_NE(properties.get_shader<pbr::MaterialFragmentShader>(), nullptr);
    mesh::MeshVertexBufferLayouts layouts;
    const auto layout = mesh::Rectangle{1, 1}.mesh().build().get_mesh_vertex_buffer_layout(layouts);
    const pbr::MaterialPipelineSpecializer specializer{world->resource<pbr::MaterialPipeline>(), prepared->properties};
    const pbr::ErasedMaterialPipelineKey key{.mesh_key = properties.mesh_pipeline_key_bits,
        .material_key = properties.material_key, .type_id = meta::type_id<Material>()};
    const auto descriptor = specializer.specialize(key, layout); ASSERT_TRUE(descriptor);
    EXPECT_TRUE(descriptor->label.ends_with(" base extension"));
    ASSERT_EQ(descriptor->layouts.size(), 4u); EXPECT_EQ(descriptor->layouts[3], *properties.material_layout);
    ASSERT_TRUE(descriptor->fragment);
    EXPECT_EQ(descriptor->fragment->shader, *properties.get_shader<pbr::MaterialFragmentShader>());
    const auto has = [&](std::string_view name) {
        return std::ranges::any_of(descriptor->fragment->shader_defs, [&](const auto& def) { return def.name == name; });
    };
    EXPECT_TRUE(has("BASE_SWAP")); EXPECT_FALSE(has("EXTENSION_SWAP"));
    upload();
    const auto* allocator = world->resource<pbr::MaterialBindGroupAllocators>().get(meta::type_id<Material>());
    ASSERT_NE(allocator, nullptr); const auto slab = allocator->get(prepared->binding.group); ASSERT_TRUE(slab);
    ASSERT_NE(slab->bind_group(), nullptr);
}

TEST_P(ExtendedMaterialGpu, GraphicsUsesBothAllocatedUniformsAndBothIndependentSpecializationKeys) {
    std::array<Material, 4> inputs;
    std::array<pbr::PreparedMaterial, 4> prepared;
    for (unsigned n = 0; n < inputs.size(); ++n) {
        inputs[n] = demo::materials()[n % 3]; inputs[n].base.swap = int(n & 1); inputs[n].extension.swap = int((n >> 1) & 1);
        const auto result = prepare(inputs[n]); ASSERT_TRUE(result); prepared[n] = *result;
    }
    for (unsigned a = 0; a < inputs.size(); ++a) for (unsigned b = a + 1; b < inputs.size(); ++b)
        EXPECT_NE(prepared[a].properties->material_key, prepared[b].properties->material_key);
    upload();
    const auto vertex = app.resource_mut<assets::Assets<shader::Shader>>().emplace(shader::Shader::from_slang(R"slang(
[shader("vertex")] float4 vertex(uint id : SV_VulkanVertexID) : SV_Position {
    return float4(id == 1u ? 3.0 : -1.0, id == 2u ? 3.0 : -1.0, 0.0, 1.0);
}
)slang", "extended_material/probe_vertex.slang"));
    auto& server = app.resource<render::PipelineServer>();
    const auto empty = render::BindGroupLayoutDescriptor::create("extension test empty", std::vector<wgpu::BindGroupLayoutEntry>{});
    const auto empty_group = rr::create_bind_group(device, server.get_bind_group_layout(empty),
        std::span<const wgpu::BindGroupEntry>{}, "extension test empty");
    std::array<render::CachedRenderPipelineId, 4> pipelines;
    for (unsigned n = 0; n < inputs.size(); ++n) {
        const auto& properties = *prepared[n].properties;
        const auto* fragment = properties.get_shader<pbr::MaterialFragmentShader>(); ASSERT_NE(fragment, nullptr);
        render::RenderPipelineDescriptor descriptor{
            .label = "extended material graphics",
            .layouts = {empty, empty, empty, *properties.material_layout},
            .vertex = render::VertexState{.shader = vertex, .entry_point = std::string{"vertex"}},
            .primitive = wgpu::PrimitiveState().setTopology(wgpu::PrimitiveTopology::eTriangleList),
            .fragment = render::FragmentState{.shader = *fragment, .entry_point = std::string{"fragment"},
                .targets = {wgpu::ColorTargetState().setFormat(wgpu::TextureFormat::eRGBA32Float)}}};
        const pbr::ErasedMaterialPipelineKey key{.mesh_key = properties.mesh_pipeline_key_bits,
            .material_key = properties.material_key, .type_id = meta::type_id<Material>()};
        ASSERT_TRUE(properties.specialize(world->resource<pbr::MaterialPipeline>(), descriptor, {}, key));
        pipelines[n] = server.queue_render_pipeline(std::move(descriptor));
    }
    for (unsigned attempt = 0; attempt < 10000; ++attempt) {
        const bool ready = std::ranges::all_of(pipelines, [&](auto id) { return server.get_render_pipeline(id).has_value(); });
        if (ready) break;
        app.run_schedule(app::PreUpdate); app.run_schedule(app::PostUpdate); app.run_schedule(app::Last);
        std::this_thread::yield();
    }
    for (auto id : pipelines) ASSERT_TRUE(server.get_render_pipeline(id));
    const auto target = device.createTexture(wgpu::TextureDescriptor().setDimension(wgpu::TextureDimension::e2D)
        .setSize({4, 1, 1}).setFormat(wgpu::TextureFormat::eRGBA32Float)
        .setUsage(wgpu::TextureUsage::eRenderAttachment | wgpu::TextureUsage::eCopySrc));
    const auto readback = device.createBuffer(wgpu::BufferDescriptor().setSize(256)
        .setUsage(wgpu::BufferUsage::eCopyDst | wgpu::BufferUsage::eMapRead));
    const auto encoder = device.createCommandEncoder();
    const auto pass = encoder.beginRenderPass(wgpu::RenderPassDescriptor().setColorAttachments(std::array{
        wgpu::RenderPassColorAttachment().setView(target.createView()).setLoadOp(wgpu::LoadOp::eClear)
            .setStoreOp(wgpu::StoreOp::eStore).setClearValue({0, 0, 0, 0})}));
    for (unsigned n = 0; n < inputs.size(); ++n) {
        const auto* allocator = world->resource<pbr::MaterialBindGroupAllocators>().get(meta::type_id<Material>());
        const auto slab = allocator->get(prepared[n].binding.group); ASSERT_TRUE(slab); ASSERT_NE(slab->bind_group(), nullptr);
        pass.setPipeline(server.get_render_pipeline(pipelines[n])->get().pipeline());
        for (unsigned index = 0; index < 3; ++index) pass.setBindGroup(index, empty_group, std::span<const std::uint32_t>{});
        pass.setBindGroup(3, *slab->bind_group(), std::span<const std::uint32_t>{});
        pass.setScissorRect(n, 0, 1, 1); pass.draw(3, 1, 0, 0);
    }
    pass.end();
    encoder.copyTextureToBuffer(wgpu::TexelCopyTextureInfo().setTexture(target),
        wgpu::TexelCopyBufferInfo().setBuffer(readback).setLayout(wgpu::TexelCopyBufferLayout()
            .setBytesPerRow(256).setRowsPerImage(1)), {4, 1, 1});
    queue.submit(encoder.finish());
    struct Result { bool done = false, valid = false; std::array<float, 16> pixels{}; };
    const auto result = std::make_shared<Result>();
    readback.mapAsync(wgpu::MapMode::eRead, 0, 256, wgpu::BufferMapCallbackInfo()
        .setMode(wgpu::CallbackMode::eAllowProcessEvents).setCallback(wgpu::BufferMapCallback(
            [result, readback](wgpu::MapAsyncStatus status, wgpu::StringView) {
                result->done = true; if (status != wgpu::MapAsyncStatus::eSuccess) return;
                std::memcpy(result->pixels.data(), readback.getConstMappedRange(0, 256), sizeof(result->pixels));
                readback.unmap(); result->valid = true;
            })));
    for (unsigned attempt = 0; attempt < 1000 && !result->done; ++attempt) device.poll(wgpu::Bool(true));
    ASSERT_TRUE(result->valid);
    for (unsigned n = 0; n < inputs.size(); ++n) {
        const auto& material = inputs[n];
        std::array<double, 3> tint{material.base.tint.r, material.base.tint.g, material.base.tint.b};
        if (material.base.swap) std::swap(tint[0], tint[2]);
        std::array<double, 3> expected;
        for (unsigned channel = 0; channel < 3; ++channel)
            expected[channel] = std::clamp(tint[channel] * double(material.extension.multiply[channel]) +
                double(material.extension.add[channel]), 0.0, 1.0);
        if (material.extension.swap) std::rotate(expected.begin(), expected.begin() + 1, expected.end());
        for (unsigned channel = 0; channel < 3; ++channel)
            EXPECT_NEAR(result->pixels[4 * n + channel], expected[channel], 0.000001) << n << ':' << channel;
        EXPECT_EQ(result->pixels[4 * n + 3], 1.0f);
    }
}

INSTANTIATE_TEST_SUITE_P(StorageAndUniform, ExtendedMaterialGpu, testing::Bool(),
    [](const auto& info) { return info.param ? "Uniform" : "Storage"; });
}  // namespace
