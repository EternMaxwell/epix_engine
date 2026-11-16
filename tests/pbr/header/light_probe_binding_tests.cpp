#include "../../render/header/shared_shader_libraries_fixture.hpp"
#include <epix/core_graph.hpp>
#include <epix/pbr/mesh_view_bindings.hpp>
#include <epix/pbr/pbr_plugin.hpp>
#include <epix/pbr/light_probe.hpp>
#include <format>
#include <tuple>

namespace {
namespace pbr = epix::pbr;
namespace ecs = epix::ecs;
namespace render = epix::render;
using Id = epix::assets::AssetId<epix::image::Image>;
using Images = render::RenderAssets<render::texture::GpuImage>;
using Options = std::tuple<render::Backends, bool, bool>;

Id image_id(unsigned value) {
    return Id{uuids::uuid::from_string(std::format("00000000-0000-0000-0000-{:012x}", value)).value()};
}

// Real native textures and buffers. The resolvers and upload system are the
// production functions. Headless schedule coverage does not submit the known
// Naga-blocked clustered fragment query; the separate example retains it.
class LightProbeBindings : public shared_shader_test::Graphics, public testing::WithParamInterface<Options> {
protected:
    bool arrays = false;
    ecs::World* world = nullptr;

    void SetUp() override {
        const auto [backend, use_arrays, uniform] = GetParam();
        arrays = use_arrays;
        epix::task::IoTaskPool::get_or_init(epix::task::TaskPoolBuilder{}.num_threads(4).build());
        app.add_events<epix::window::WindowClosed>();
        app.add_plugins(epix::time::TimePlugin{}, epix::transform::TransformPlugin{},
            epix::camera::CameraPlugin{}, epix::assets::AssetPlugin{}, epix::image::ImagePlugin{},
            epix::mesh::MeshPlugin{}, epix::shader::ShaderPlugin{}, render::FrameCountPlugin{});
        render::WgpuSettings settings;
        settings.backends = backend;
        if (!arrays) settings.disabled_features.emplace(
            std::initializer_list<wgpu::FeatureName>{wgpu::FeatureName::eTextureBindingArray});
        if (uniform) {
            auto limits = settings.limits;
            limits.maxStorageBuffersPerShaderStage = 0;
            settings.constrained_limits = limits;
        }
        ASSERT_NO_THROW(app.add_plugins(render::RenderPlugin{
            .render_creation = render::RenderCreation::automatic(std::move(settings)),
            .synchronous_pipeline_compilation = true}));
        device = app.resource<wgpu::Device>();
        queue = app.resource<wgpu::Queue>();
        device.pushErrorScope(wgpu::ErrorFilter::eValidation);
        wgpu::Limits limits;
        ASSERT_EQ(device.getLimits(&limits), wgpu::Status::eSuccess);
        ASSERT_EQ(limits.maxStorageBuffersPerShaderStage == 0, uniform);
        ASSERT_EQ(bool(device.hasFeature(wgpu::FeatureName::eTextureBindingArray)), arrays);
        app.add_plugins(pbr::LightProbePlugin{});
        world = &app.get_sub_app_mut(render::Render)->get().world_mut();
    }

    render::texture::GpuImage image(bool cube, bool linear = false,
        std::array<std::uint8_t, 4> color = {31, 83, 149, 255}) {
        const auto texture = device.createTexture(wgpu::TextureDescriptor{}
            .setDimension(cube ? wgpu::TextureDimension::e2D : wgpu::TextureDimension::e3D)
            .setSize(cube ? wgpu::Extent3D{2, 2, 6} : wgpu::Extent3D{2, 2, 2})
            .setFormat(wgpu::TextureFormat::eRGBA8Unorm)
            .setUsage(wgpu::TextureUsage::eTextureBinding | wgpu::TextureUsage::eCopyDst));
        const wgpu::Extent3D size = cube ? wgpu::Extent3D{2, 2, 6} : wgpu::Extent3D{2, 2, 2};
        const std::vector texels(size.width * size.height * size.depthOrArrayLayers, color);
        queue.writeTexture(wgpu::TexelCopyTextureInfo{}.setTexture(texture), texels.data(), texels.size() * 4,
            wgpu::TexelCopyBufferLayout{}.setBytesPerRow(8).setRowsPerImage(2), size);
        const auto filter = linear ? wgpu::FilterMode::eLinear : wgpu::FilterMode::eNearest;
        return {.texture = texture,
            .texture_view = texture.createView(wgpu::TextureViewDescriptor{}.setDimension(
                cube ? wgpu::TextureViewDimension::eCube : wgpu::TextureViewDimension::e3D)),
            .texture_format = wgpu::TextureFormat::eRGBA8Unorm,
            .sampler = device.createSampler(wgpu::SamplerDescriptor{}.setMinFilter(filter).setMagFilter(filter)),
            .size = cube ? wgpu::Extent3D{2, 2, 6} : wgpu::Extent3D{2, 2, 2}, .mip_level_count = 1};
    }

    void run(auto function) {
        auto system = ecs::make_system_unique(function);
        system->initialize(*world);
        ASSERT_TRUE(system->run({}, *world));
        system->apply_deferred(*world);
    }

    template <typename T>
    T read(const wgpu::Buffer& buffer, unsigned offset) {
        const auto staging = device.createBuffer(wgpu::BufferDescriptor{}.setSize(sizeof(T))
            .setUsage(wgpu::BufferUsage::eCopyDst | wgpu::BufferUsage::eMapRead));
        const auto encoder = device.createCommandEncoder();
        encoder.copyBufferToBuffer(buffer, offset, staging, 0, sizeof(T));
        queue.submit(encoder.finish());
        struct Read { std::atomic<bool> done{false}; bool mapped = false; T value{}; };
        const auto result = std::make_shared<Read>();
        staging.mapAsync(wgpu::MapMode::eRead, 0, sizeof(T), wgpu::BufferMapCallbackInfo{}
            .setMode(wgpu::CallbackMode::eAllowProcessEvents)
            .setCallback([result, staging](wgpu::MapAsyncStatus status, wgpu::StringView) {
                if (status == wgpu::MapAsyncStatus::eSuccess) {
                    std::memcpy(&result->value, staging.getConstMappedRange(0, sizeof(T)), sizeof(T));
                    staging.unmap();result->mapped = true;
                }
                result->done.store(true);
            }));
        for (unsigned i = 0; i < 1000 && !result->done.load(); ++i) device.poll(wgpu::Bool{true});
        EXPECT_TRUE(result->done.load());EXPECT_TRUE(result->mapped);
        return result->value;
    }
};

TEST_P(LightProbeBindings, EnvironmentResolverKeepsFullPairOrderAndFirstLoadedSampler) {
    Images images;
    const auto a = image(true), b = image(true, true), c = image(true);
    images.insert(image_id(1), render::texture::GpuImage{a});images.insert(image_id(2), render::texture::GpuImage{b});
    images.insert(image_id(3), render::texture::GpuImage{c});
    pbr::RenderViewLightProbes<pbr::EnvironmentMapLight> probes;
    probes.get_or_insert_cubemap({image_id(1), image_id(2)});
    probes.get_or_insert_cubemap({image_id(3), image_id(2)});
    const auto& fallback = world->resource<render::texture::FallbackImage>();
    const auto result = pbr::RenderViewEnvironmentMapBindGroupEntries::get(&probes, images, fallback, arrays);
    if (arrays) {
        const auto& entries = std::get<pbr::RenderViewEnvironmentMapBindGroupEntries::Multiple>(result.entries);
        ASSERT_EQ(entries.diffuse_texture_views.size(), 8u);ASSERT_EQ(entries.specular_texture_views.size(), 8u);
        EXPECT_EQ(entries.diffuse_texture_views[0], a.texture_view);EXPECT_EQ(entries.diffuse_texture_views[1], c.texture_view);
        EXPECT_EQ(entries.specular_texture_views[0], b.texture_view);EXPECT_EQ(entries.specular_texture_views[1], b.texture_view);
        EXPECT_EQ(entries.diffuse_texture_views[2], fallback.cube.texture_view);EXPECT_EQ(entries.sampler, a.sampler);
        images.remove(image_id(1));
        const auto missing = pbr::RenderViewEnvironmentMapBindGroupEntries::get(&probes, images, fallback, arrays);
        const auto& changed = std::get<pbr::RenderViewEnvironmentMapBindGroupEntries::Multiple>(missing.entries);
        EXPECT_EQ(changed.diffuse_texture_views[0], fallback.cube.texture_view);
        EXPECT_EQ(changed.specular_texture_views[0], b.texture_view);EXPECT_EQ(changed.sampler, b.sampler);
    } else {
        const auto& entries = std::get<pbr::RenderViewEnvironmentMapBindGroupEntries::Single>(result.entries);
        EXPECT_EQ(entries.diffuse_texture_view, a.texture_view);EXPECT_EQ(entries.specular_texture_view, b.texture_view);
        EXPECT_EQ(entries.sampler, a.sampler);
        images.remove(image_id(1));
        const auto missing = pbr::RenderViewEnvironmentMapBindGroupEntries::get(&probes, images, fallback, arrays);
        const auto& changed = std::get<pbr::RenderViewEnvironmentMapBindGroupEntries::Single>(missing.entries);
        EXPECT_EQ(changed.diffuse_texture_view, fallback.cube.texture_view);
        EXPECT_EQ(changed.specular_texture_view, fallback.cube.texture_view);EXPECT_EQ(changed.sampler, fallback.cube.sampler);
    }
}

TEST_P(LightProbeBindings, IrradianceScalarUsesTheFirstOrderedRecordNotTextureSlotZero) {
    Images images;const auto a = image(false), b = image(false, true);
    images.insert(image_id(1), render::texture::GpuImage{a});images.insert(image_id(2), render::texture::GpuImage{b});
    pbr::RenderViewLightProbes<pbr::IrradianceVolume> probes;
    probes.get_or_insert_cubemap(image_id(1));probes.get_or_insert_cubemap(image_id(2));
    probes.render_light_probes.push_back(pbr::RenderLightProbe{.texture_index = 1});
    const auto& fallback = world->resource<render::texture::FallbackImage>();
    const auto result = pbr::RenderViewIrradianceVolumeBindGroupEntries::get(&probes, images, fallback, arrays);
    if (arrays) {
        const auto& entries = std::get<pbr::RenderViewIrradianceVolumeBindGroupEntries::Multiple>(result.entries);
        ASSERT_EQ(entries.texture_views.size(), 8u);
        EXPECT_EQ(entries.texture_views[0], a.texture_view);EXPECT_EQ(entries.texture_views[1], b.texture_view);
        EXPECT_EQ(entries.texture_views[2], fallback.d3.texture_view);EXPECT_EQ(entries.sampler, a.sampler);
    } else {
        const auto& entries = std::get<pbr::RenderViewIrradianceVolumeBindGroupEntries::Single>(result.entries);
        EXPECT_EQ(entries.texture_view, b.texture_view);EXPECT_EQ(entries.sampler, b.sampler);
        probes.render_light_probes[0].texture_index = -1;
        const auto invalid = pbr::RenderViewIrradianceVolumeBindGroupEntries::get(&probes, images, fallback, false);
        EXPECT_EQ(std::get<pbr::RenderViewIrradianceVolumeBindGroupEntries::Single>(invalid.entries).texture_view, fallback.d3.texture_view);
        probes.render_light_probes[0].texture_index = 50;
        EXPECT_EQ(std::get<pbr::RenderViewIrradianceVolumeBindGroupEntries::Single>(
            pbr::RenderViewIrradianceVolumeBindGroupEntries::get(&probes, images, fallback, false).entries).texture_view, fallback.d3.texture_view);
    }
}

TEST_P(LightProbeBindings, PopulatedAndEmptyViewsUploadDistinctAlignedRecordsAndRefresh) {
    auto& buffer = world->resource_mut<pbr::LightProbesBuffer>().uniforms;
    buffer.add_usages(wgpu::BufferUsage::eCopySrc);
    pbr::RenderViewLightProbes<pbr::EnvironmentMapLight> environment;
    environment.view_light_probe_info = pbr::EnvironmentMapViewLightProbeInfo{.cubemap_index = 0, .smallest_specular_mip_level = 4,
        .intensity = 2.5f, .affects_lightmapped_mesh_diffuse = false};
    environment.render_light_probes.push_back(pbr::RenderLightProbe{.texture_index = 1, .intensity = 3.5f});
    pbr::RenderViewLightProbes<pbr::IrradianceVolume> irradiance;
    irradiance.render_light_probes.push_back(pbr::RenderLightProbe{.texture_index = 2, .intensity = 6.0f});
    auto view = [](unsigned index) {return render::view::ExtractedView{
        .retained_view_entity = render::view::RetainedViewEntity::create(
            render::sync_world::MainEntity{ecs::Entity::from_index(index)}, std::nullopt, 0)};};
    const auto a = world->spawn(view(1), environment, irradiance).id();
    const auto b = world->spawn(view(2)).id();
    run(pbr::upload_light_probes);
    ASSERT_TRUE(buffer.buffer());
    const auto a_offset = world->entity(a).get<pbr::ViewLightProbesUniformOffset>()->get().offset;
    const auto b_offset = world->entity(b).get<pbr::ViewLightProbesUniformOffset>()->get().offset;
    wgpu::Limits limits;ASSERT_EQ(device.getLimits(&limits), wgpu::Status::eSuccess);
    EXPECT_NE(a_offset, b_offset);EXPECT_EQ(a_offset % limits.minUniformBufferOffsetAlignment, 0u);
    EXPECT_EQ(b_offset % limits.minUniformBufferOffsetAlignment, 0u);
    const auto value = read<pbr::LightProbesUniform>(*buffer.buffer(), a_offset);
    EXPECT_EQ(value.reflection_probe_count, 1);EXPECT_EQ(value.irradiance_volume_count, 1);
    EXPECT_EQ(value.view_cubemap_index, 0);EXPECT_EQ(value.smallest_specular_mip_level_for_view, 4u);
    EXPECT_EQ(value.intensity_for_view, 2.5f);EXPECT_EQ(value.view_environment_map_affects_lightmapped_mesh_diffuse, 0u);
    EXPECT_EQ(value.reflection_probes[0].texture_index, 1);EXPECT_EQ(value.reflection_probes[0].intensity, 3.5f);
    EXPECT_EQ(value.irradiance_volumes[0].texture_index, 2);EXPECT_EQ(value.irradiance_volumes[0].intensity, 6.0f);
    for (unsigned i=1;i<pbr::MAX_VIEW_LIGHT_PROBES;++i) {
        EXPECT_EQ(value.reflection_probes[i].intensity,0.0f);
        EXPECT_EQ(value.irradiance_volumes[i].intensity,0.0f);
        EXPECT_EQ(value.reflection_probes[i].tail_padding,0u);
        EXPECT_EQ(value.irradiance_volumes[i].tail_padding,0u);
    }
    EXPECT_EQ(value.tail_padding,(std::array<std::uint32_t,2>{}));
    const auto empty = read<pbr::LightProbesUniform>(*buffer.buffer(), b_offset);
    EXPECT_EQ(empty.reflection_probe_count, 0);EXPECT_EQ(empty.irradiance_volume_count, 0);
    EXPECT_EQ(empty.view_cubemap_index, -1);EXPECT_EQ(empty.intensity_for_view, 1.0f);
    EXPECT_EQ(empty.view_environment_map_affects_lightmapped_mesh_diffuse,1u);
    world->entity_mut(a).remove<pbr::RenderViewLightProbes<pbr::EnvironmentMapLight>>();
    world->entity_mut(a).remove<pbr::RenderViewLightProbes<pbr::IrradianceVolume>>();
    run(pbr::upload_light_probes);
    const auto updated = read<pbr::LightProbesUniform>(*buffer.buffer(), world->entity(a).get<pbr::ViewLightProbesUniformOffset>()->get().offset);
    EXPECT_EQ(updated.view_cubemap_index, -1);EXPECT_EQ(updated.reflection_probe_count, 0);EXPECT_EQ(updated.irradiance_volume_count, 0);
}

TEST_P(LightProbeBindings, ResolvedNativeTexturesCreateTheDeclaredLayouts) {
    Images images;images.insert(image_id(1), image(true, false, {32,64,96,255}));
    images.insert(image_id(2), image(true, false, {120,80,40,255}));
    images.insert(image_id(3), image(false, false, {16,144,208,255}));
    pbr::RenderViewLightProbes<pbr::EnvironmentMapLight> env;
    env.get_or_insert_cubemap({image_id(1), image_id(2)});
    pbr::RenderViewLightProbes<pbr::IrradianceVolume> volume;
    volume.get_or_insert_cubemap(image_id(3));volume.render_light_probes.push_back(pbr::RenderLightProbe{});
    const auto& fallback = world->resource<render::texture::FallbackImage>();
    // Simulate an image disappearing after extraction. Both resolver results
    // must create valid native groups and produce the expected sampled values.
    for (const bool missing_volume : {false,true}) {
    SCOPED_TRACE(missing_volume ? "irradiance image removed after gathering" : "ready images");
    if (missing_volume) images.remove(image_id(3));
    const auto e = pbr::RenderViewEnvironmentMapBindGroupEntries::get(&env, images, fallback, arrays);
    const auto v = pbr::RenderViewIrradianceVolumeBindGroupEntries::get(&volume, images, fallback, arrays);
    const auto env_layout = pbr::environment_map_bind_group_layout_entries(arrays);
    const auto vol_layout = pbr::irradiance_volume_bind_group_layout_entries(arrays);
    const std::array layout_entries{env_layout[0].build(0, wgpu::ShaderStage::eFragment),
        env_layout[1].build(1, wgpu::ShaderStage::eFragment), env_layout[2].build(2, wgpu::ShaderStage::eFragment),
        vol_layout[0].build(3, wgpu::ShaderStage::eFragment), vol_layout[1].build(4, wgpu::ShaderStage::eFragment)};
    const auto layout = device.createBindGroupLayout(wgpu::BindGroupLayoutDescriptor{}.setEntries(layout_entries));
    std::vector<wgpu::BindGroupEntry> entries;
    std::array<wgpu::BindGroupEntryExtras, 3> extras;
    auto texture = [&](unsigned binding, const wgpu::TextureView& view) {entries.push_back(wgpu::BindGroupEntry{}.setBinding(binding).setTextureView(view));};
    auto sampler = [&](unsigned binding, const wgpu::Sampler& value) {entries.push_back(wgpu::BindGroupEntry{}.setBinding(binding).setSampler(value));};
    auto array = [&](unsigned binding, const std::vector<wgpu::TextureView>& views, unsigned index) {
        extras[index].setTextureViews(views);
        entries.push_back(wgpu::BindGroupEntry{}.setBinding(binding).setNextInChain(extras[index]));
    };
    if (arrays) {
        const auto& environment = std::get<pbr::RenderViewEnvironmentMapBindGroupEntries::Multiple>(e.entries);
        const auto& irradiance = std::get<pbr::RenderViewIrradianceVolumeBindGroupEntries::Multiple>(v.entries);
        array(0, environment.diffuse_texture_views, 0);array(1, environment.specular_texture_views, 1);sampler(2, environment.sampler);
        array(3, irradiance.texture_views, 2);sampler(4, irradiance.sampler);
    } else {
        const auto& environment = std::get<pbr::RenderViewEnvironmentMapBindGroupEntries::Single>(e.entries);
        const auto& irradiance = std::get<pbr::RenderViewIrradianceVolumeBindGroupEntries::Single>(v.entries);
        texture(0, environment.diffuse_texture_view);texture(1, environment.specular_texture_view);sampler(2, environment.sampler);
        texture(3, irradiance.texture_view);sampler(4, irradiance.sampler);
    }
    const auto group = device.createBindGroup(wgpu::BindGroupDescriptor{}.setLayout(layout).setEntries(entries));
    ASSERT_TRUE(group);
    std::string source;
    if (arrays) source = R"wgsl(
@group(0) @binding(0) var diffuse:binding_array<texture_cube<f32>>;
@group(0) @binding(1) var specular:binding_array<texture_cube<f32>>;
@group(0) @binding(3) var irradiance:binding_array<texture_3d<f32>>;
fn sample_maps()->vec3<f32> {
    return textureSampleLevel(diffuse[0],env_sampler,vec3(1.0,0.0,0.0),0.0).rgb +
        textureSampleLevel(specular[0],env_sampler,vec3(1.0,0.0,0.0),0.0).rgb*0.25 +
        textureSampleLevel(irradiance[0],vol_sampler,vec3(0.5),0.0).rgb*0.0625 +
        textureSampleLevel(diffuse[7],env_sampler,vec3(1.0,0.0,0.0),0.0).rgb*0.125 +
        textureSampleLevel(irradiance[7],vol_sampler,vec3(0.5),0.0).rgb*0.125;
}
)wgsl";
    else source = R"wgsl(
@group(0) @binding(0) var diffuse:texture_cube<f32>;
@group(0) @binding(1) var specular:texture_cube<f32>;
@group(0) @binding(3) var irradiance:texture_3d<f32>;
fn sample_maps()->vec3<f32> {
    return textureSampleLevel(diffuse,env_sampler,vec3(1.0,0.0,0.0),0.0).rgb +
        textureSampleLevel(specular,env_sampler,vec3(1.0,0.0,0.0),0.0).rgb*0.25 +
        textureSampleLevel(irradiance,vol_sampler,vec3(0.5),0.0).rgb*0.0625;
}
)wgsl";
    source += R"wgsl(
@group(0) @binding(2) var env_sampler:sampler;
@group(0) @binding(4) var vol_sampler:sampler;
@vertex fn vertex(@builtin(vertex_index) id:u32)->@builtin(position) vec4<f32> {
    let p=array(vec2(-1.0,-1.0),vec2(3.0,-1.0),vec2(-1.0,3.0));return vec4(p[id],0.0,1.0);
}
@fragment fn fragment()->@location(0) vec4<f32> {return vec4(sample_maps(),1.0);}
)wgsl";
    const auto descriptor = render::BindGroupLayoutDescriptor::create("light probe sampled bindings",
        std::vector<wgpu::BindGroupLayoutEntry>{layout_entries.begin(), layout_entries.end()});
    const std::array groups{group};
    draw(epix::shader::Shader::from_wgsl(std::move(source), "light_probe_bindings.wgsl"), {descriptor}, groups, 1, 1);
    ASSERT_EQ(pixels.size(), 1u);
    const std::array<float,3> volume_color = missing_volume ? std::array{255.0f,255.0f,255.0f}
                                                          : std::array{16.0f,144.0f,208.0f};
    const std::array<float, 3> expected{(32.0f + 120.0f * 0.25f + volume_color[0] * 0.0625f) / 255.0f,
        (64.0f + 80.0f * 0.25f + volume_color[1] * 0.0625f) / 255.0f,
        (96.0f + 40.0f * 0.25f + volume_color[2] * 0.0625f) / 255.0f};
    for (unsigned channel = 0; channel < 3; ++channel) EXPECT_NEAR(pixels[0][channel], expected[channel] + (arrays ? 0.25f : 0.0f), 1e-6f);
    // Graphics::TearDown checks the native validation scope, not just a non-null handle.
    }
}

INSTANTIATE_TEST_SUITE_P(BackendsStorageAndBindings, LightProbeBindings,
    testing::Combine(testing::Values(render::Backends::Vulkan, render::Backends::Dx12), testing::Bool(), testing::Bool()));
}  // namespace
