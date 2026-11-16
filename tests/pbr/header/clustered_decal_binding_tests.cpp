#include <gtest/gtest.h>
#include "../../render/header/shared_shader_libraries_fixture.hpp"
#include <epix/pbr/clustered_decal_bindings.hpp>
#include <epix/pbr/mesh_pipeline_resource.hpp>
#include <epix/pbr/shadow_phase.hpp>
#include <format>
#include <tuple>

namespace {
namespace pbr = epix::pbr;
namespace ecs = epix::ecs;
namespace render = epix::render;
using Id = epix::assets::AssetId<epix::image::Image>;
using Images = render::RenderAssets<render::texture::GpuImage>;
using Entries = pbr::detail::RenderViewClusteredDecalBindGroupEntries;
using Options = std::tuple<render::Backends, bool>;

Id image_id(unsigned index) {
    return Id{uuids::uuid::from_string(std::format("00000000-0000-0000-0000-{:012x}", index)).value()};
}

class ClusteredDecalBindings : public shared_shader_test::Graphics,
                               public testing::WithParamInterface<Options> {
   protected:
    ecs::World* world = nullptr;
    render::texture::FallbackImage fallback;
    Images images;
    pbr::RenderClusteredDecals records;
    pbr::DecalsBuffer buffer;
    bool partial = false;

    void SetUp() override {
        const auto [backend, partially_bound] = GetParam();
        partial = partially_bound;
        initialize(backend, partial); ASSERT_TRUE(device);
        ASSERT_EQ(bool(device.hasFeature(wgpu::FeatureName::ePartiallyBoundBindingArray)), partial);
        ASSERT_TRUE(device.hasFeature(wgpu::FeatureName::eTextureBindingArray));
        app.resource_scope([&](epix::app::internal::Plugins& plugins) { plugins.ready_all(app); });
        world = &app.get_sub_app_mut(render::Render)->get().world_mut();
        fallback = world->resource<render::texture::FallbackImage>();
    }

    render::texture::GpuImage image(std::array<std::uint8_t, 4> left,
                                   std::array<std::uint8_t, 4> right, bool linear = false) {
        const auto texture = device.createTexture(wgpu::TextureDescriptor{}.setDimension(wgpu::TextureDimension::e2D)
            .setSize({2, 1, 1})
            .setFormat(wgpu::TextureFormat::eRGBA8Unorm)
            .setUsage(wgpu::TextureUsage::eTextureBinding | wgpu::TextureUsage::eCopyDst));
        const std::array texels{left, right};
        queue.writeTexture(wgpu::TexelCopyTextureInfo{}.setTexture(texture), texels.data(), sizeof(texels),
            wgpu::TexelCopyBufferLayout{}.setBytesPerRow(8).setRowsPerImage(1), {2, 1, 1});
        const auto filter = linear ? wgpu::FilterMode::eLinear : wgpu::FilterMode::eNearest;
        return {.texture = texture, .texture_view = texture.createView(),
            .texture_format = wgpu::TextureFormat::eRGBA8Unorm,
            .sampler = device.createSampler(wgpu::SamplerDescriptor{}.setMinFilter(filter).setMagFilter(filter)),
            .size = {2, 1, 1}, .mip_level_count = 1};
    }

    void insert(std::array<std::optional<Id>, 4> ids = {}) {
        records.insert_decal(ecs::Entity::from_index(7), ids, glm::mat4(1), 37);
    }
    void upload() {
        buffer.clear();
        // The resolver only needs the allocation; upload_decals is independently covered.
        buffer.push(pbr::RenderClusteredDecal{.tag = 37});
        buffer.write_buffer(device, queue);
    }
    auto resolve(bool usable = true) { return Entries::get(records, buffer, images, fallback, device, usable); }

    render::BindGroupLayoutDescriptor decal_layout() {
        const auto builders = pbr::clustered_decal_bind_group_layout_entries(true, true, partial).value();
        return render::BindGroupLayoutDescriptor::create("decal resolver graphics", {
            builders[0].build(5, wgpu::ShaderStage::eFragment),
            builders[1].build(6, wgpu::ShaderStage::eFragment),
            builders[2].build(7, wgpu::ShaderStage::eFragment)});
    }

    void check_draw(const wgpu::BindGroup& group, render::BindGroupLayoutDescriptor layout,
                    std::array<float, 4> expected) {
        const std::array groups{group};
        draw(epix::shader::Shader::from_wgsl(R"wgsl(
struct Record { local_from_world: mat4x4<f32>, indices: vec4<i32>, tag: u32, a:u32, b:u32, c:u32 };
@group(0) @binding(5) var<storage,read> records: array<Record>;
@group(0) @binding(6) var textures: binding_array<texture_2d<f32>>;
@group(0) @binding(7) var image_sampler: sampler;
@vertex fn vertex(@builtin(vertex_index) id:u32)->@builtin(position) vec4<f32> {
    let p=array(vec2(-1.0,-1.0),vec2(3.0,-1.0),vec2(-1.0,3.0));return vec4(p[id],0.0,1.0);
}
@fragment fn fragment()->@location(0) vec4<f32> {
    return vec4(textureSampleLevel(textures[0],image_sampler,vec2(0.5),0.0).r,
        textureSampleLevel(textures[1],image_sampler,vec2(0.5),0.0).g,
        textureSampleLevel(textures[2],image_sampler,vec2(0.5),0.0).b, f32(records[0].tag));
}
)wgsl", "decal_binding/readback.wgsl"), {std::move(layout)}, groups, 1, 1);
        ASSERT_EQ(pixels.size(), 1u);
        for (unsigned i = 0; i < 4; ++i) {
            // The observed sampler midpoint rounds within one UNORM16 step.
            const float tolerance = i == 1 && expected[i] == 0.5f ? 1.0f / 65535.0f : 1e-6f;
            EXPECT_NEAR(pixels[0][i], expected[i], tolerance);
        }
    }

    void sample_resolved(const Entries& entries, std::array<float, 4> expected) {
        const auto layout = decal_layout();
        wgpu::BindGroupEntryExtras extras; extras.setTextureViews(entries.texture_views);
        const std::array bindings{
            wgpu::BindGroupEntry{}.setBinding(5).setBuffer(entries.decals).setSize(entries.decals.getSize()),
            wgpu::BindGroupEntry{}.setBinding(6).setNextInChain(extras),
            wgpu::BindGroupEntry{}.setBinding(7).setSampler(entries.sampler)};
        const auto group = device.createBindGroup(wgpu::BindGroupDescriptor{}
            .setLayout(app.resource<render::PipelineServer>().get_bind_group_layout(layout)).setEntries(bindings));
        check_draw(group, layout, expected);
    }

    template <typename T> T& resource() {
        world->init_resource<T>(); return world->resource_mut<T>();
    }
    void write(auto& uniform, const auto& value) {
        uniform.push(value); uniform.write_buffer(device, queue);
    }
    ecs::Entity prepare_view() {
        world->insert_resource(records); world->insert_resource(buffer); world->insert_resource(std::move(images));
        world->insert_resource(pbr::MeshPipeline{
            .view_layouts = pbr::MeshPipelineViewLayouts::make(wgpu::BufferBindingType::eReadOnlyStorage,
                wgpu::BufferBindingType::eReadOnlyStorage, true, true, partial, false),
            .binding_arrays_are_usable = true, .clustered_decals_are_usable = true});
        world->insert_resource(pbr::make_shadow_samplers(device));
        world->insert_resource(pbr::GlobalClusterableObjectMeta{wgpu::BufferBindingType::eStorage});
        auto& clusterable = world->resource_mut<pbr::GlobalClusterableObjectMeta>();
        clusterable.gpu_clusterable_objects.set({pbr::GpuClusterableObject{}});
        clusterable.gpu_clusterable_objects.write_buffer(device, queue);
        write(resource<render::view::ViewUniforms>().uniforms, render::view::ViewUniform{});
        write(resource<pbr::LightMeta>().view_gpu_lights, pbr::GpuLights{});
        write(resource<pbr::FogMeta>().gpu_fogs, pbr::GpuFog{});
        write(resource<pbr::LightProbesBuffer>().uniforms, pbr::LightProbesUniform{});
        write(resource<pbr::ScreenSpaceReflectionsBuffer>().uniforms, pbr::ScreenSpaceReflectionsUniform{});
        write(resource<pbr::EnvironmentMapUniformBuffer>().uniforms, pbr::EnvironmentMapUniform{});
        resource<render::GlobalsBuffer>().buffer.write_buffer(device, queue);
        auto& visibility = resource<render::view::RenderVisibilityRanges>();
        visibility.buffer.push(glm::vec4(0)); visibility.buffer.write_buffer(device, queue);
        resource<epix::core_graph::TonemappingLuts>();
        const auto point = device.createTexture(wgpu::TextureDescriptor{}.setDimension(wgpu::TextureDimension::e2D)
            .setSize({1, 1, 6})
            .setFormat(wgpu::TextureFormat::eDepth32Float).setUsage(wgpu::TextureUsage::eTextureBinding));
        const auto directional = device.createTexture(wgpu::TextureDescriptor{}.setDimension(wgpu::TextureDimension::e2D)
            .setSize({1, 1, 1})
            .setFormat(wgpu::TextureFormat::eDepth32Float).setUsage(wgpu::TextureUsage::eTextureBinding));
        pbr::ViewClusterBindings clusters{wgpu::BufferBindingType::eStorage};
        clusters.push_offset_and_counts(0, {}); clusters.write_buffers(device, queue);
        const auto view = world->spawn(std::move(clusters), epix::core_graph::Tonemapping::None,
            render::view::Msaa::Off, pbr::ViewShadowBindings{
                .point_light_depth_texture = point,
                .point_light_depth_texture_view = point.createView(wgpu::TextureViewDescriptor{}
                    .setDimension(wgpu::TextureViewDimension::eCubeArray)),
                .directional_light_depth_texture = directional,
                .directional_light_depth_texture_view = directional.createView(wgpu::TextureViewDescriptor{}
                    .setDimension(wgpu::TextureViewDimension::e2DArray))}).id();
        auto system = ecs::make_system_unique(pbr::prepare_mesh_view_bind_groups); system->initialize(*world);
        EXPECT_TRUE(system->run({}, *world)); system->apply_deferred(*world);
        return view;
    }
};
TEST_P(ClusteredDecalBindings, DisabledAndUnallocatedPathsDoNotProduceBindings) {
    insert({image_id(1), {}, {}, {}});
    EXPECT_FALSE(resolve()); EXPECT_FALSE(resolve(false));
    upload();
    EXPECT_FALSE(resolve(false)); ASSERT_TRUE(resolve());
}

TEST_P(ClusteredDecalBindings, EmptyScenesBindOneOrEightDimensionCorrectFallbacks) {
    upload(); const auto result = resolve(); ASSERT_TRUE(result);
    ASSERT_EQ(result->texture_views.size(), partial ? 1u : 8u);
    for (const auto& view : result->texture_views) EXPECT_EQ(view, fallback.d2.texture_view);
    EXPECT_EQ(result->sampler, fallback.d2.sampler); EXPECT_EQ(result->decals, *buffer.buffer());
}

TEST_P(ClusteredDecalBindings, DeduplicatedOrderUsesFirstLoadedSamplerAndReevaluatesMissingImages) {
    const auto a = image({12, 34, 56, 255}, {12, 34, 56, 255});
    const auto b = image({98, 76, 54, 255}, {98, 76, 54, 255}, true);
    insert({image_id(1), image_id(2), image_id(1), image_id(3)});
    images.insert(image_id(2), render::texture::GpuImage{a});
    images.insert(image_id(3), render::texture::GpuImage{b}); upload();
    const auto first = resolve(); ASSERT_TRUE(first);
    ASSERT_EQ(first->texture_views.size(), partial ? 3u : 8u);
    EXPECT_EQ(first->texture_views[0], fallback.d2.texture_view);
    EXPECT_EQ(first->texture_views[1], a.texture_view); EXPECT_EQ(first->texture_views[2], b.texture_view);
    EXPECT_EQ(first->sampler, a.sampler);
    images.remove(image_id(2));
    const auto next = resolve(); ASSERT_TRUE(next);
    EXPECT_EQ(next->texture_views[1], fallback.d2.texture_view); EXPECT_EQ(next->sampler, b.sampler);
    EXPECT_EQ(first->texture_views[1], a.texture_view); // Owning handles retain their native lifetime.
    images.remove(image_id(3));
    const auto empty = resolve(); ASSERT_TRUE(empty);
    EXPECT_EQ(empty->sampler, fallback.d2.sampler);
    for (const auto& view : empty->texture_views) EXPECT_EQ(view, fallback.d2.texture_view);
}

TEST_P(ClusteredDecalBindings, ResolverDoesNotSilentlyTruncateNativeImageOrder) {
    for (unsigned i = 1; i <= 11; ++i) insert({image_id(i), {}, {}, {}});
    upload(); const auto result = resolve(); ASSERT_TRUE(result);
    EXPECT_EQ(result->texture_views.size(), 11u);
    // This is a CPU resolver contract, not a promise that an over-capacity group validates.
}

TEST_P(ClusteredDecalBindings, DeclaredBindingsSampleLoadedImagesFallbacksAndTheSelectedFilter) {
    insert({image_id(1), image_id(2), image_id(3), {}}); upload();
    images.insert(image_id(2), image({0, 0, 0, 255}, {0, 255, 0, 255}, true));
    images.insert(image_id(3), image({0, 0, 64, 255}, {0, 0, 64, 255}));
    const auto result = resolve(); ASSERT_TRUE(result);
    sample_resolved(*result, {1.0f, 0.5f, 64.0f / 255.0f, 37.0f});
    images.remove(image_id(2));
    const auto missing = resolve(); ASSERT_TRUE(missing);
    sample_resolved(*missing, {1.0f, 1.0f, 64.0f / 255.0f, 37.0f});
}

TEST_P(ClusteredDecalBindings, ProductionViewPreparationPublishesSampleableDecalEntries) {
    insert({image_id(1), image_id(2), image_id(3), {}}); upload();
    images.insert(image_id(2), image({0, 0, 0, 255}, {0, 255, 0, 255}, true));
    images.insert(image_id(3), image({0, 0, 64, 255}, {0, 0, 64, 255}));
    const auto view = prepare_view();
    const auto first = world->entity(view).get<pbr::MeshViewBindGroup>(); ASSERT_TRUE(first);
    const auto key = pbr::MeshPipelineViewLayoutKey::from_msaa(render::view::Msaa::Off);
    const auto layout = world->resource<pbr::MeshPipeline>().get_view_layout(key).binding_array_layout;
    ASSERT_TRUE(first->get().main); ASSERT_TRUE(first->get().empty);
    check_draw(first->get().binding_array, layout, {1.0f, 0.5f, 64.0f / 255.0f, 37.0f});
    world->resource_mut<Images>().remove(image_id(2));
    auto system = ecs::make_system_unique(pbr::prepare_mesh_view_bind_groups); system->initialize(*world);
    ASSERT_TRUE(system->run({}, *world)); system->apply_deferred(*world);
    const auto updated = world->entity(view).get<pbr::MeshViewBindGroup>(); ASSERT_TRUE(updated);
    check_draw(updated->get().binding_array, layout, {1.0f, 1.0f, 64.0f / 255.0f, 37.0f});
}

INSTANTIATE_TEST_SUITE_P(NativeDevices, ClusteredDecalBindings,
    testing::Combine(testing::Values(render::Backends::Vulkan, render::Backends::Dx12), testing::Bool()));
}  // namespace
