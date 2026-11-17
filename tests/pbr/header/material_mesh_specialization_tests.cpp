#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/camera.hpp>
#include <epix/core_graph.hpp>
#include <epix/image.hpp>
#include <epix/mesh.hpp>
#include <epix/pbr/material_plugin.hpp>
#include <epix/pbr/mesh_instance.hpp>
#include <epix/pbr/pbr_plugin.hpp>
#include <epix/render.hpp>
#include <epix/shader.hpp>
#include <epix/task.hpp>
#include <epix/time.hpp>
#include <epix/transform.hpp>
#include <epix/window.hpp>
#include <gtest/gtest.h>

#include <memory>
#include <thread>
#include <vector>

#include "material_test_binding.hpp"

namespace {
struct SpecializationMaterial : epix::pbr::Material<SpecializationMaterial> {};
}

template <>
struct epix::render::render_resource::AsBindGroup<SpecializationMaterial>
    : material_test::EmptyBinding<SpecializationMaterial> {};

namespace {
namespace assets = epix::assets;
namespace ecs = epix::ecs;
namespace mesh = epix::mesh;
namespace pbr = epix::pbr;
namespace render = epix::render;

struct IoTaskPoolInit {
    IoTaskPoolInit() { epix::task::IoTaskPool::get_or_init(epix::task::TaskPoolBuilder{}.num_threads(4).build()); }
} io_task_pool_init;

class MaterialMeshSpecialization : public testing::Test {
   protected:
    epix::app::App app = epix::app::App::create();
    ecs::World* render_world = nullptr;
    assets::Handle<mesh::Mesh> mesh_handle;
    assets::Handle<SpecializationMaterial> material_handle;
    render::sync_world::MainEntity main_entity{ecs::Entity::PLACEHOLDER};
    render::sync_world::MainEntity view_main_entity{ecs::Entity::PLACEHOLDER};
    render::view::RetainedViewEntity retained_view{view_main_entity};
    ecs::Entity render_entity{};
    ecs::Entity view_entity{};

    template <class F>
    void run(F function) {
        auto system = ecs::make_system_unique(function);
        system->initialize(*render_world);
        ASSERT_TRUE(system->run({}, *render_world).has_value());
        system->apply_deferred(*render_world);
    }

    void SetUp() override {
        app.add_events<epix::window::WindowClosed>();
        app.add_plugins(epix::time::TimePlugin{}, epix::camera::CameraPlugin{}, assets::AssetPlugin{},
                        epix::image::ImagePlugin{}, epix::mesh::MeshPlugin{}, epix::transform::TransformPlugin{},
                        epix::shader::ShaderPlugin{}, render::FrameCountPlugin{});
        ASSERT_NO_THROW(app.add_plugins(
            render::RenderPlugin{.render_creation = render::RenderCreation::automatic({}),
                                 .synchronous_pipeline_compilation = true}));
        app.add_plugins(epix::core_graph::CoreGraphPlugin{}, pbr::PbrPlugin{},
                        pbr::MaterialPlugin<SpecializationMaterial>{});
        app.resource_scope([this](epix::app::internal::Plugins& plugins) { plugins.ready_all(app); });
        auto& render_app = app.get_sub_app_mut(render::Render)->get();
        render_world = &render_app.world_mut();
        ASSERT_TRUE(render_app.run_schedule(render::RenderStartup));

        auto source = mesh::Cuboid(1.0f, 1.0f, 1.0f).mesh().build();
        mesh_handle = app.resource_mut<assets::Assets<mesh::Mesh>>().emplace(source);
        material_handle =
            app.resource_mut<assets::Assets<SpecializationMaterial>>().emplace(SpecializationMaterial{});

        auto& layouts = render_world->resource_mut<mesh::MeshVertexBufferLayouts>();
        const auto layout = source.get_mesh_vertex_buffer_layout(layouts);
        render_world->resource_mut<render::RenderAssets<render::mesh::RenderMesh>>().insert(
            mesh_handle.id(), render::mesh::RenderMesh{.vertex_count = static_cast<std::uint32_t>(source.count_vertices()),
                                                       .buffer_info = render::mesh::RenderMeshBufferInfo::non_indexed(),
                                                       .key_bits = mesh::BaseMeshPipelineKey::from_primitive_topology(
                                                           source.primitive_topology()),
                                                       .layout = layout});

        auto properties = std::make_shared<pbr::MaterialProperties>();
        properties->material_layout = render::BindGroupLayoutDescriptor::create(
            "material specialization test", std::vector<wgpu::BindGroupLayoutEntry>{});
        render_world->resource_mut<render::erased_render_asset::ErasedRenderAssets<pbr::PreparedMaterial>>().insert(
            assets::UntypedAssetId{material_handle.id()}, pbr::PreparedMaterial{.properties = std::move(properties)});

        main_entity = render::sync_world::MainEntity{app.world_mut().spawn().id()};
        view_main_entity = render::sync_world::MainEntity{app.world_mut().spawn().id()};
        render_entity = render_world->spawn().id();

        auto& instances = render_world->resource_mut<pbr::RenderMeshInstances>();
        instances.kind = pbr::RenderMeshInstances::Kind::CpuBuilding;
        instances.cpu_instances.emplace(
            main_entity, pbr::RenderMeshInstanceCpu{.shared = pbr::RenderMeshInstanceShared::for_cpu_building(
                                                         nullptr, mesh::Mesh3d{mesh_handle}, nullptr,
                                                         pbr::MaterialBindingId{}, false, false, nullptr, nullptr)});
        render_world->resource_mut<pbr::RenderMaterialInstances>().instances.emplace(
            main_entity, pbr::RenderMaterialInstance{assets::UntypedAssetId{material_handle.id()},
                                                      render_world->change_tick()});
        render_world->resource_mut<pbr::EntitySpecializationTicks>().entities.emplace(
            main_entity, pbr::EntitySpecializationTickPair{render_world->change_tick(), ecs::Tick{0}});

        retained_view = render::view::RetainedViewEntity{view_main_entity};
        render::view::RenderVisibleEntities visible;
        visible.entities[epix::meta::type_index(epix::meta::type_id<mesh::Mesh3d>())].emplace_back(render_entity,
                                                                                                  main_entity);
        render::view::ExtractedView view{.retained_view_entity = retained_view,
                                         .clip_from_view = glm::mat4(1.0f),
                                         .world_from_view = epix::transform::GlobalTransform{glm::mat4(1.0f)}};
        view_entity = render_world->spawn(view_main_entity, std::move(view), std::move(visible)).id();

        render_world->resource_mut<pbr::ViewKeyCache>().keys[retained_view] =
            pbr::MeshPipelineKey::from_primitive_topology(wgpu::PrimitiveTopology::eTriangleList);
        render_world->resource_mut<pbr::ViewSpecializationTicks>().ticks[retained_view] = render_world->change_tick();
        render_world->resource_mut<render::phase::ViewBinnedRenderPhases<epix::core_graph::core_3d::Opaque3d>>()
            .prepare_for_new_frame(retained_view, render::batching::GpuPreprocessingMode::None);
        render_world->resource_mut<render::phase::ViewBinnedRenderPhases<epix::core_graph::core_3d::AlphaMask3d>>()
            .prepare_for_new_frame(retained_view, render::batching::GpuPreprocessingMode::None);
        render_world->resource_mut<render::phase::ViewSortedRenderPhases<epix::core_graph::core_3d::Transmissive3d>>()
            .insert_or_clear(retained_view);
        render_world->resource_mut<render::phase::ViewSortedRenderPhases<epix::core_graph::core_3d::Transparent3d>>()
            .insert_or_clear(retained_view);
        render_world->init_resource<render::view::RenderVisibilityRanges>();
        render_world->init_resource<pbr::SpecializedMaterialPipelineCache>();
        render_world->init_resource<render::SpecializedMeshPipelines<pbr::MaterialPipelineSpecializer>>();
        render_world->flush();
    }

    auto& cache() {
        return render_world->resource_mut<pbr::SpecializedMaterialPipelineCache>().map.at(retained_view).map;
    }
};

TEST_F(MaterialMeshSpecialization, RealVisibleMeshUsesAndInvalidatesThePerViewCache) {
    ASSERT_TRUE(render_world);

    run(pbr::specialize_material_meshes);
    ASSERT_EQ(cache().size(), 1u);
    const auto first = cache().at(main_entity);

    render_world->increment_change_tick();
    run(pbr::specialize_material_meshes);
    ASSERT_EQ(cache().size(), 1u);
    EXPECT_EQ(cache().at(main_entity), first) << "unchanged view/entity ticks reuse the cached specialization";

    render_world->increment_change_tick();
    render_world->resource_mut<pbr::EntitySpecializationTicks>().entities.at(main_entity).system_tick =
        render_world->change_tick();
    run(pbr::specialize_material_meshes);
    ASSERT_EQ(cache().size(), 1u);
    EXPECT_NE(cache().at(main_entity).first, first.first)
        << "an entity specialization tick invalidates the per-view record";
    EXPECT_EQ(cache().at(main_entity).second, first.second)
        << "the unchanged material and mesh still reuse the compiled pipeline";

    render_world->entity_mut(view_entity).despawn();
    render_world->flush();
    run(pbr::specialize_material_meshes);
    EXPECT_TRUE(render_world->resource<pbr::SpecializedMaterialPipelineCache>().map.empty())
        << "a retired view drops its specialization cache";
}
}  // namespace
