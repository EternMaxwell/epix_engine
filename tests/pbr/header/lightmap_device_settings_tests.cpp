#include <gtest/gtest.h>

#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/camera.hpp>
#include <epix/image.hpp>
#include <epix/mesh.hpp>
#include <epix/pbr/lightmap.hpp>
#include <epix/pbr/light_probe.hpp>
#include <epix/render.hpp>
#include <epix/shader.hpp>
#include <epix/task.hpp>
#include <epix/time.hpp>
#include <epix/window.hpp>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace {
namespace pbr = epix::pbr;
namespace render = epix::render;

struct Profile {
    const char* name;
    std::optional<std::uint32_t> storage_textures;
    bool disable_nonuniform = false;
    bool disable_texture_array = false;
    bool expected_bindless = true;
};

void exercise(Profile profile) {
    epix::task::IoTaskPool::get_or_init(epix::task::TaskPoolBuilder{}.num_threads(4).build());
    auto app = epix::app::App::create();
    app.add_events<epix::window::WindowClosed>();
    app.add_plugins(epix::time::TimePlugin{}, epix::camera::CameraPlugin{},
        epix::assets::AssetPlugin{}, epix::image::ImagePlugin{}, epix::mesh::MeshPlugin{},
        epix::shader::ShaderPlugin{}, render::FrameCountPlugin{});
    render::WgpuSettings settings;
    const auto* backend = std::getenv("WGPU_BACKEND");
    settings.backends = backend && std::string_view(backend) == "vulkan"
        ? render::Backends::Vulkan : render::Backends::Dx12;
    if (profile.storage_textures) {
        auto constrained = settings.limits;
        constrained.maxStorageTexturesPerShaderStage = *profile.storage_textures;
        settings.constrained_limits = constrained;
    }
    if (profile.disable_nonuniform || profile.disable_texture_array) {
        settings.disabled_features.emplace();
        if (profile.disable_nonuniform) settings.disabled_features->push_back(
            wgpu::FeatureName::eSampledTextureAndStorageBufferArrayNonUniformIndexing);
        if (profile.disable_texture_array) settings.disabled_features->push_back(
            wgpu::FeatureName::eTextureBindingArray);
    }
    ASSERT_NO_THROW(app.add_plugins(render::RenderPlugin{
        .render_creation = render::RenderCreation::automatic(std::move(settings)),
        .synchronous_pipeline_compilation = true}));
    auto& world = app.get_sub_app_mut(render::Render)->get().world_mut();
    const auto device = world.resource<wgpu::Device>();
    const auto adapter = world.resource<wgpu::Adapter>();
    wgpu::Limits limits{};
    ASSERT_EQ(device.getLimits(&limits), wgpu::Status::eSuccess);
    if (profile.storage_textures) ASSERT_EQ(limits.maxStorageTexturesPerShaderStage, *profile.storage_textures);
    const bool texture_array = device.hasFeature(wgpu::FeatureName::eTextureBindingArray);
    const bool nonuniform = device.hasFeature(wgpu::FeatureName::eSampledTextureAndStorageBufferArrayNonUniformIndexing);
    ASSERT_EQ(texture_array, !profile.disable_texture_array);
    ASSERT_EQ(nonuniform, !profile.disable_nonuniform);

    // Spell the pinned policy independently rather than using the helper under test.
    const auto adreno = render::get_adreno_model(render::RenderAdapterInfo::from_adapter(adapter));
    constexpr auto minimum = pbr::STANDARD_MATERIAL_FRAGMENT_SHADER_MIN_TEXTURE_BINDINGS + pbr::MAX_VIEW_LIGHT_PROBES;
    const bool expected = (!adreno || *adreno > 610) &&
        limits.maxStorageTexturesPerShaderStage >= minimum && texture_array && nonuniform;
    ASSERT_EQ(expected, profile.expected_bindless) << "Requested control profile was not established";
    device.pushErrorScope(wgpu::ErrorFilter::eValidation);
    ASSERT_FALSE(world.get_resource<pbr::RenderLightmaps>());
    auto system = epix::ecs::make_system_unique(pbr::init_render_lightmaps);
    system->initialize(world);
    ASSERT_TRUE(system->run({}, world));
    system->apply_deferred(world);
    auto& lightmaps = world.resource_mut<pbr::RenderLightmaps>();
    EXPECT_EQ(lightmaps.bindless_supported, expected);
    EXPECT_TRUE(lightmaps.slabs.empty());
    EXPECT_TRUE(lightmaps.render_lightmaps.empty());
    EXPECT_TRUE(lightmaps.pending_lightmaps.empty());
    EXPECT_TRUE(lightmaps.free_slabs.empty());

    const render::texture::FallbackImage fallback{};
    const auto first = lightmaps.allocate(fallback, epix::assets::AssetId<epix::image::Image>::invalid());
    const auto second = lightmaps.allocate(fallback, epix::assets::AssetId<epix::image::Image>{});
    EXPECT_EQ(first.first.index, 0u);
    EXPECT_EQ(first.second.index, 0u);
    EXPECT_EQ(lightmaps.slabs[0].lightmaps.size(), expected ? pbr::LIGHTMAPS_PER_SLAB : 1u);
    EXPECT_EQ(second.first.index, expected ? 0u : 1u);
    EXPECT_EQ(second.second.index, expected ? 1u : 0u);
    std::cout << "[lightmap-capabilities] profile=" << profile.name
        << " storage_textures=" << limits.maxStorageTexturesPerShaderStage
        << " threshold=" << minimum << " arrays=" << texture_array << " nonuniform=" << nonuniform
        << " expected=" << expected << " startup=" << lightmaps.bindless_supported
        << " first_slab_slots=" << lightmaps.slabs[0].lightmaps.size()
        << " second_slab=" << second.first.index << " second_slot=" << second.second.index << '\n';

    struct Error { std::atomic<bool> done{false}; wgpu::PopErrorScopeStatus status{}; wgpu::ErrorType type{}; std::string message; };
    const auto error = std::make_shared<Error>();
    device.popErrorScope(wgpu::PopErrorScopeCallbackInfo{}.setMode(wgpu::CallbackMode::eAllowProcessEvents)
        .setCallback([error](wgpu::PopErrorScopeStatus status, wgpu::ErrorType type, wgpu::StringView message) {
            error->status = status; error->type = type; error->message = std::string(std::string_view(message));
            error->done.store(true);
        }));
    for (unsigned i = 0; i < 1000 && !error->done.load(); ++i) device.poll(wgpu::Bool{true});
    ASSERT_TRUE(error->done.load());
    EXPECT_EQ(error->status, wgpu::PopErrorScopeStatus::eSuccess);
    EXPECT_EQ(error->type, wgpu::ErrorType::eNoError) << error->message;
}

TEST(LightmapDeviceSettings, DefaultDevice) { exercise({"DefaultDevice", {}}); }
TEST(LightmapDeviceSettings, BelowThreshold) { exercise({"BelowThreshold", 23u, false, false, false}); }
TEST(LightmapDeviceSettings, AtThreshold) { exercise({"AtThreshold", 24u}); }
TEST(LightmapDeviceSettings, MissingNonuniform) { exercise({"MissingNonuniform", {}, true, false, false}); }
TEST(LightmapDeviceSettings, MissingTextureArray) { exercise({"MissingTextureArray", {}, false, true, false}); }
}  // namespace
