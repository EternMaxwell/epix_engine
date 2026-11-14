#include <gtest/gtest.h>

#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/camera.hpp>
#include <epix/core_graph.hpp>
#include <epix/image.hpp>
#include <epix/mesh.hpp>
#include <epix/pbr/mesh_pipeline_resource.hpp>
#include <epix/pbr/light_systems.hpp>
#include <epix/pbr/clustered_decal.hpp>
#include "../../../epix_engine/pbr/src/device_capabilities.hpp"
#include <epix/pbr/pbr_plugin.hpp>
#include <epix/render.hpp>
#include <epix/shader.hpp>
#include <epix/task.hpp>
#include <epix/time.hpp>
#include <epix/transform.hpp>
#include <epix/window.hpp>

#include <cstdlib>
#include <atomic>
#include <iostream>
#include <memory>
#include <optional>
#include <string_view>

namespace {
namespace pbr = epix::pbr;
namespace render = epix::render;

template<typename Plugin>
concept HasStorageHint = requires(Plugin plugin) { plugin.supports_storage_buffers; };
template<typename Plugin>
concept HasDecalHint = requires(Plugin plugin) { plugin.clustered_decals_are_usable; };
static_assert(!HasStorageHint<pbr::PbrPlugin>);
static_assert(!HasDecalHint<pbr::PbrPlugin>);
static_assert(std::same_as<decltype(&pbr::make_global_cluster_settings),
    pbr::GlobalClusterSettings(*)(const epix::ecs::World&)>);

epix::app::App base_app() {
    epix::task::IoTaskPool::get_or_init(epix::task::TaskPoolBuilder{}.num_threads(4).build());
    auto app = epix::app::App::create();
    app.add_events<epix::window::WindowClosed>();
    app.add_plugins(epix::time::TimePlugin{}, epix::transform::TransformPlugin{},
        epix::camera::CameraPlugin{}, epix::assets::AssetPlugin{}, epix::image::ImagePlugin{},
        epix::mesh::MeshPlugin{}, epix::shader::ShaderPlugin{}, render::FrameCountPlugin{});
    return app;
}

TEST(ClusterDeviceSettings, PluginReadinessAndAssignmentFollowActualDevice) {
    auto app = base_app();
    render::WgpuSettings settings;
    const auto* backend = std::getenv("WGPU_BACKEND");
    settings.backends = backend && std::string_view(backend) == "vulkan"
        ? render::Backends::Vulkan : render::Backends::Dx12;
    ASSERT_NO_THROW(app.add_plugins(render::RenderPlugin{
        .render_creation = render::RenderCreation::automatic(std::move(settings)),
        .synchronous_pipeline_compilation = true}));
    const auto validation_device=app.resource<wgpu::Device>();
    validation_device.pushErrorScope(wgpu::ErrorFilter::eValidation);
    app.add_plugins(epix::core_graph::CoreGraphPlugin{}, pbr::PbrPlugin{});
    EXPECT_FALSE(app.get_resource<pbr::GlobalClusterSettings>());
    app.resource_scope([&](epix::app::internal::Plugins& plugins) { plugins.ready_all(app); });

    const auto& world = app.get_sub_app(render::Render)->get().world();
    const auto device = world.get_resource<wgpu::Device>();
    ASSERT_TRUE(device);
    wgpu::Limits actual{};
    ASSERT_EQ(device->get().getLimits(&actual), wgpu::Status::eSuccess);
    ASSERT_GE(actual.maxStorageBuffersPerShaderStage, pbr::CLUSTERED_FORWARD_STORAGE_BUFFER_COUNT);

    const auto cluster = app.get_resource<pbr::GlobalClusterSettings>();
    const auto mesh = world.get_resource<pbr::MeshPipeline>();
    ASSERT_TRUE(cluster);
    ASSERT_TRUE(mesh);
    const bool expected_storage = actual.maxStorageBuffersPerShaderStage >= pbr::CLUSTERED_FORWARD_STORAGE_BUFFER_COUNT;
    const auto expected_binding = expected_storage ? wgpu::BufferBindingType::eReadOnlyStorage
                                                  : wgpu::BufferBindingType::eUniform;
    std::cout << "[cluster-capabilities] profile=PluginDefault"
        << " actual_storage_limit=" << actual.maxStorageBuffersPerShaderStage
        << " expected_storage=" << expected_storage
        << " assignment_storage=" << cluster->get().supports_storage_buffers
        << " pipeline_binding=" << static_cast<unsigned>(mesh->get().clustered_forward_buffer_binding_type)
        << " assignment_decals=" << cluster->get().clustered_decals_are_usable
        << " pipeline_decals=" << mesh->get().clustered_decals_are_usable << '\n';
    EXPECT_EQ(mesh->get().clustered_forward_buffer_binding_type, expected_binding);
    EXPECT_EQ(cluster->get().supports_storage_buffers, expected_storage);
    EXPECT_EQ(cluster->get().clustered_decals_are_usable, mesh->get().clustered_decals_are_usable);
    // No clustered-decal pass/feature is enabled in this configuration.
    EXPECT_FALSE(mesh->get().clustered_decals_are_usable);
    EXPECT_EQ(cluster->get().max_uniform_buffer_clusterable_objects, pbr::MAX_UNIFORM_BUFFER_CLUSTERABLE_OBJECTS);
    EXPECT_EQ(cluster->get().view_cluster_bindings_max_indices, pbr::VIEW_CLUSTER_MAX_INDICES);
    EXPECT_FALSE(world.get_resource<pbr::GlobalClusterSettings>());

    // Exercise the actual assignment consumer without running renderer passes.
    // First distinguish omitted probes and erroneously enabled decals without
    // letting the uniform light cap mask either effect.
    auto& main_world = app.world_mut();
    epix::camera::Camera camera;
    epix::camera::PerspectiveProjection projection;
    projection.fov = glm::radians(60.0f);
    projection.aspect_ratio = 1.0f;
    projection.near_plane = 0.1f;
    camera.computed.clip_from_view = projection.get_clip_from_view();
    camera.viewport = epix::camera::Viewport{.physical_size = {64u,64u}};
    pbr::ClusterConfig config;
    config.kind = pbr::ClusterConfig::Kind::XYZ;
    config.dimensions = {1u,1u,1u};
    const auto view = main_world.spawn(camera,
        epix::camera::Frustum::from_clip_from_world(camera.computed.clip_from_view),
        config, pbr::Clusters{}, epix::transform::GlobalTransform{}).id();
    const auto object_transform = epix::transform::GlobalTransform{
        glm::translate(glm::mat4(1.0f),glm::vec3(0.0f,0.0f,-10.0f))};
    const auto probe = main_world.spawn(pbr::LightProbe{},pbr::EnvironmentMapLight{},object_transform).id();
    const auto decal = main_world.spawn(pbr::ClusteredDecal{},object_transform).id();
    auto assignment = epix::ecs::make_system_unique(pbr::assign_objects_to_clusters);
    assignment->initialize(main_world);
    ASSERT_TRUE(assignment->run({},main_world));
    const auto& probe_visible = main_world.resource<pbr::GlobalVisibleClusterableObjects>().entities;
    EXPECT_EQ(probe_visible.contains(probe),expected_storage);
    EXPECT_FALSE(probe_visible.contains(decal));
    std::cout << "[cluster-assignment-probes] expected=" << expected_storage
        << " actual=" << probe_visible.contains(probe) << " decal=" << probe_visible.contains(decal) << '\n';
    main_world.entity_mut(probe).despawn();
    main_world.entity_mut(decal).despawn();

    // 205 co-located visible lights expose a wrong uniform-side truncation even
    // though all profiles use the same geometry and actual assignment system.
    pbr::PointLight light;
    light.range = 2.0f;
    auto visible = epix::camera::ViewVisibility::HIDDEN;
    visible.set_visible();
    for(unsigned i=0;i<205;++i) main_world.spawn(light,object_transform,visible);
    ASSERT_TRUE(assignment->run({},main_world));
    const auto assigned = main_world.resource<pbr::GlobalVisibleClusterableObjects>().entities.size();
    const auto expected_lights = expected_storage ? 205u : pbr::MAX_UNIFORM_BUFFER_CLUSTERABLE_OBJECTS;
    EXPECT_EQ(assigned,expected_lights);
    const auto& clusters = main_world.entity(view).get<pbr::Clusters>()->get();
    ASSERT_EQ(clusters.clusterable_objects.size(),1u);
    EXPECT_EQ(clusters.clusterable_objects[0].counts.point_lights,expected_lights);
    std::cout << "[cluster-assignment-lights] expected=" << expected_lights << " actual=" << assigned << '\n';
    struct Error {std::atomic<bool> done{false};wgpu::PopErrorScopeStatus status{};wgpu::ErrorType type{};std::string message;};
    const auto error=std::make_shared<Error>();
    validation_device.popErrorScope(wgpu::PopErrorScopeCallbackInfo{}.setMode(wgpu::CallbackMode::eAllowProcessEvents)
        .setCallback([error](wgpu::PopErrorScopeStatus status,wgpu::ErrorType type,wgpu::StringView message) {
            error->status=status;error->type=type;error->message=std::string(std::string_view(message));error->done.store(true);
        }));
    for(unsigned i=0;i<1000 && !error->done.load();++i) validation_device.poll(wgpu::Bool{true});
    ASSERT_TRUE(error->done.load());
    EXPECT_EQ(error->status,wgpu::PopErrorScopeStatus::eSuccess);
    EXPECT_EQ(error->type,wgpu::ErrorType::eNoError)<<error->message;
}


TEST(ClusterDeviceSettings, NoRenderWorldDoesNotInventDeviceSettings) {
    auto app = base_app();
    app.add_plugins(pbr::PbrPlugin{});
    app.resource_scope([&](epix::app::internal::Plugins& plugins) { plugins.ready_all(app); });
    EXPECT_FALSE(app.get_sub_app(render::Render));
    EXPECT_FALSE(app.get_resource<pbr::GlobalClusterSettings>());
}
TEST(ClusterDeviceSettings, FactoryUsesEnabledZeroTwoThreeLimitsWithoutMeshPipeline) {
    for (const std::uint32_t requested : {0u,2u,3u}) {
        auto app = base_app();
        render::WgpuSettings settings;
        const auto* backend = std::getenv("WGPU_BACKEND");
        settings.backends = backend && std::string_view(backend) == "vulkan"
            ? render::Backends::Vulkan : render::Backends::Dx12;
        auto limits = settings.limits;
        limits.maxStorageBuffersPerShaderStage = requested;
        limits.maxUniformBufferBindingSize = 16384;
        settings.constrained_limits = limits;
        ASSERT_NO_THROW(app.add_plugins(render::RenderPlugin{
            .render_creation=render::RenderCreation::automatic(std::move(settings)),
            .synchronous_pipeline_compilation=true}));
        const auto& world = app.get_sub_app(render::Render)->get().world();
        ASSERT_FALSE(world.get_resource<pbr::MeshPipeline>());
        wgpu::Limits actual{};
        ASSERT_EQ(world.resource<wgpu::Device>().getLimits(&actual),wgpu::Status::eSuccess);
        ASSERT_EQ(actual.maxStorageBuffersPerShaderStage,requested);
        const auto cluster = pbr::make_global_cluster_settings(world);
        EXPECT_EQ(cluster.supports_storage_buffers,requested>=3u);
        EXPECT_FALSE(cluster.clustered_decals_are_usable);
        EXPECT_EQ(cluster.max_uniform_buffer_clusterable_objects,pbr::MAX_UNIFORM_BUFFER_CLUSTERABLE_OBJECTS);
        EXPECT_EQ(cluster.view_cluster_bindings_max_indices,pbr::VIEW_CLUSTER_MAX_INDICES);
        EXPECT_FALSE(app.get_resource<pbr::GlobalClusterSettings>());
        EXPECT_FALSE(world.get_resource<pbr::GlobalClusterSettings>());
    }
}

TEST(ClusterDeviceSettings, SharedReadOnlyBindingPolicyUsesTheRequestedCount) {
    for (const std::uint32_t available : {0u,1u,2u,3u,4u,8u}) {
        wgpu::Limits limits{};
        limits.maxStorageBuffersPerShaderStage=available;
        for (const std::uint32_t required : {1u,2u,3u,4u,8u}) {
            EXPECT_EQ(pbr::detail::supported_read_only_binding_type(limits,required),
                available>=required ? wgpu::BufferBindingType::eReadOnlyStorage : wgpu::BufferBindingType::eUniform);
        }
    }
    static_assert(!pbr::detail::clustered_decals_feature_enabled);
}
}  // namespace
