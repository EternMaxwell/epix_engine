#include <gtest/gtest.h>

#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/mesh.hpp>
#include <epix/pbr/material_plugin.hpp>
#include <epix/task.hpp>
#include <epix/time.hpp>
#include <epix/transform.hpp>
#include <epix/window.hpp>

#include <algorithm>
#include <vector>

#include "material_test_binding.hpp"

namespace {
namespace app = epix::app;
namespace assets = epix::assets;
namespace ecs = epix::ecs;
namespace mesh = epix::mesh;
namespace pbr = epix::pbr;

struct ScheduleMaterial : pbr::Material<ScheduleMaterial> {
    int revision = 0;
};
struct UnshadowedMaterial : pbr::Material<UnshadowedMaterial> {
    static bool enable_shadows() { return false; }
};
}  // namespace

template <>
struct epix::render::render_resource::AsBindGroup<ScheduleMaterial>
    : material_test::EmptyBinding<ScheduleMaterial> {};
template <>
struct epix::render::render_resource::AsBindGroup<UnshadowedMaterial>
    : material_test::EmptyBinding<UnshadowedMaterial> {};

namespace {
using Queue = pbr::EntitiesNeedingSpecialization<ScheduleMaterial>;
using Component = pbr::MeshMaterial3d<ScheduleMaterial>;

struct SeenMeshes {
    std::vector<ecs::Entity> entities;
};

void observe_changed_meshes(
    ecs::Query<ecs::Item<ecs::Entity>, ecs::Filter<ecs::Modified<mesh::Mesh3d>>> changed,
    ecs::ResMut<SeenMeshes> seen) {
    seen->entities.clear();
    for (auto&& [entity] : changed.iter()) seen->entities.push_back(entity);
}

template <typename M = ScheduleMaterial>
app::App make_app(bool explicit_checker = false, bool explicit_mark = false, bool render_world = false) {
    epix::task::IoTaskPool::get_or_init(epix::task::TaskPoolBuilder{}.num_threads(4).build());
    auto result = app::App::create();
    result.add_events<epix::window::WindowClosed>();
    if (render_world) result.add_sub_app(epix::render::Render);
    result.add_plugins(epix::time::TimePlugin{}, epix::transform::TransformPlugin{},
        assets::AssetPlugin{}, mesh::MeshPlugin{}, pbr::MaterialPlugin<M>{});
    result.world_mut().init_resource<SeenMeshes>();
    if (explicit_checker) {
        result.add_systems(app::PostUpdate, ecs::into(pbr::check_entities_needing_specialization<M>));
    }
    if (explicit_mark) {
        result.add_systems(app::PostUpdate, ecs::into(pbr::mark_meshes_as_changed_if_their_materials_changed<M>));
    }
    result.add_systems(app::Last, ecs::into(observe_changed_meshes));
    return result;
}

template <typename M = ScheduleMaterial>
bool queued(const app::App& application, ecs::Entity entity) {
    return std::ranges::contains(application.resource<pbr::EntitiesNeedingSpecialization<M>>().entities, entity);
}

bool observed(const app::App& application, ecs::Entity entity) {
    return std::ranges::contains(application.resource<SeenMeshes>().entities, entity);
}

auto replacement() {
    return assets::Handle<ScheduleMaterial>(
        uuids::uuid::from_string("6435c143-66f3-4f0a-b794-f893a66422ad").value());
}

TEST(MaterialPluginSchedule, TypedResourcesWithoutRenderWorldControl) {
    const auto application = make_app();
    EXPECT_TRUE(application.get_plugin<pbr::MaterialPlugin<ScheduleMaterial>>());
    EXPECT_TRUE(application.get_resource<assets::Assets<ScheduleMaterial>>());
    EXPECT_TRUE(application.get_resource<Queue>());
    EXPECT_FALSE(application.get_sub_app(epix::render::Render));
}

TEST(MaterialPluginSchedule, QueuesNewMaterialEntityWithoutRenderWorld) {
    auto application = make_app();
    const auto entity = application.world_mut().spawn(mesh::Mesh3d{}, Component{}).id();
    application.update();
    EXPECT_TRUE(queued(application, entity));
}

TEST(MaterialPluginSchedule, ExplicitCheckerQueuesNewEntityControl) {
    auto application = make_app(true);
    const auto entity = application.world_mut().spawn(mesh::Mesh3d{}, Component{}).id();
    application.update();
    EXPECT_TRUE(queued(application, entity));
}

void expect_replacement(bool explicit_checker) {
    auto application = make_app(explicit_checker);
    const auto entity = application.world_mut().spawn(mesh::Mesh3d{}, Component{}).id();
    application.update();
    application.update();
    application.world_mut().entity_mut(entity).insert(Component{replacement()});
    application.update();
    EXPECT_TRUE(queued(application, entity));
}

TEST(MaterialPluginSchedule, QueuesReplacedMaterialWithoutRenderWorld) { expect_replacement(false); }
TEST(MaterialPluginSchedule, ExplicitCheckerQueuesReplacementControl) { expect_replacement(true); }

TEST(MaterialPluginSchedule, ExplicitCheckerIgnoresEntityWithoutMaterialControl) {
    auto application = make_app(true);
    const auto entity = application.world_mut().spawn(mesh::Mesh3d{}).id();
    application.update();
    EXPECT_FALSE(queued(application, entity));
}

void expect_swap_marks_mesh(bool explicit_mark, bool render_world = false) {
    auto application = make_app(false, explicit_mark, render_world);
    const auto entity = application.world_mut().spawn(mesh::Mesh3d{}, Component{}).id();
    application.update();
    application.update();
    ASSERT_FALSE(observed(application, entity));
    application.world_mut().entity_mut(entity).insert(Component{replacement()});
    application.update();
    EXPECT_TRUE(observed(application, entity));
}

TEST(MaterialPluginSchedule, MarksMeshAfterMaterialComponentSwap) { expect_swap_marks_mesh(false); }
TEST(MaterialPluginSchedule, ExplicitMarkSystemAfterSwapControl) { expect_swap_marks_mesh(true); }

TEST(MaterialPluginSchedule, ExplicitMarkDoesNotRepeatOnUnchangedFrameControl) {
    auto application = make_app(false, true);
    const auto entity = application.world_mut().spawn(mesh::Mesh3d{}, Component{}).id();
    application.update();
    EXPECT_TRUE(observed(application, entity));
    application.update();
    EXPECT_FALSE(observed(application, entity));
}

TEST(MaterialPluginSchedule, ExplicitMarkDoesNotTouchPlainMeshControl) {
    auto application = make_app(false, true);
    const auto entity = application.world_mut().spawn(mesh::Mesh3d{}).id();
    application.update();
    application.update();
    EXPECT_FALSE(observed(application, entity));
}

TEST(MaterialPluginSchedule, ChangedMaterialAssetQueuesAndMarksReferencingMesh) {
    auto application = make_app();
    const auto material = application.resource_mut<assets::Assets<ScheduleMaterial>>().emplace(ScheduleMaterial{});
    const auto entity = application.world_mut().spawn(mesh::Mesh3d{}, Component{material}).id();
    application.update();
    application.update();
    application.update();
    ASSERT_FALSE(queued(application, entity));
    ASSERT_FALSE(observed(application, entity));
    ScheduleMaterial changed;
    changed.revision = 42;
    ASSERT_TRUE(application.resource_mut<assets::Assets<ScheduleMaterial>>().insert(material.id(), changed));
    application.update();
    EXPECT_TRUE(queued(application, entity));
    EXPECT_TRUE(observed(application, entity));
    application.update();
    EXPECT_FALSE(observed(application, entity));
    // The marker and checker are unordered in Bevy. A mark after the check
    // may be observed once on the next frame, but must not persist thereafter.
    application.update();
    EXPECT_FALSE(queued(application, entity));
}

TEST(MaterialPluginSchedule, UnrelatedMaterialAssetDoesNotQueueOrMarkMesh) {
    auto application = make_app();
    auto& materials = application.resource_mut<assets::Assets<ScheduleMaterial>>();
    const auto material = materials.emplace(ScheduleMaterial{}), unrelated = materials.emplace(ScheduleMaterial{});
    const auto entity = application.world_mut().spawn(mesh::Mesh3d{}, Component{material}).id();
    application.update();
    application.update();
    ASSERT_TRUE(materials.insert(unrelated.id(), ScheduleMaterial{}));
    application.update();
    EXPECT_FALSE(queued(application, entity));
    EXPECT_FALSE(observed(application, entity));
}

TEST(MaterialPluginSchedule, MeshAssetChangeReachesSpecializationInTheSameFrame) {
    auto application = make_app();
    const auto handle = application.resource_mut<assets::Assets<mesh::Mesh>>().emplace(
        mesh::Mesh{wgpu::PrimitiveTopology::eTriangleList, assets::RenderAssetUsages::MAIN_WORLD});
    const auto entity = application.world_mut().spawn(mesh::Mesh3d{handle}, Component{}).id();
    application.update();
    application.update();
    ASSERT_TRUE(application.resource_mut<assets::Assets<mesh::Mesh>>().insert(handle.id(),
        mesh::Mesh{wgpu::PrimitiveTopology::eTriangleList, assets::RenderAssetUsages::MAIN_WORLD}));
    application.update();
    EXPECT_TRUE(observed(application, entity));
    EXPECT_TRUE(queued(application, entity));
}

TEST(MaterialPluginSchedule, ShadowMarkerIsQueuedAfterTheMaterialCheckerClearsTheQueue) {
    auto application = make_app();
    const auto entity = application.world_mut().spawn(mesh::Mesh3d{}, Component{}).id();
    application.update();
    application.update();
    application.world_mut().entity_mut(entity).insert(pbr::NotShadowCaster{});
    application.update();
    EXPECT_TRUE(queued(application, entity));
    EXPECT_EQ(application.resource<Queue>().entities.size(), 1u);
    application.update();
    EXPECT_FALSE(queued(application, entity));
}

TEST(MaterialPluginSchedule, RemovedShadowMarkerQueuesItsLiveMaterialEntity) {
    auto application = make_app();
    const auto entity = application.world_mut().spawn(mesh::Mesh3d{}, Component{}, pbr::NotShadowCaster{}).id();
    application.update();
    application.update();
    application.world_mut().entity_mut(entity).remove<pbr::NotShadowCaster>();
    application.update();
    EXPECT_TRUE(queued(application, entity));
    EXPECT_EQ(application.resource<Queue>().entities.size(), 1u);
}

TEST(MaterialPluginSchedule, ShadowDisabledMaterialDoesNotQueueOnShadowMarkerChange) {
    auto application = make_app<UnshadowedMaterial>();
    const auto entity = application.world_mut().spawn(mesh::Mesh3d{}, pbr::MeshMaterial3d<UnshadowedMaterial>{}).id();
    application.update();
    application.update();
    application.world_mut().entity_mut(entity).insert(pbr::NotShadowCaster{});
    application.update();
    EXPECT_FALSE(queued<UnshadowedMaterial>(application, entity));
}

TEST(MaterialPluginSchedule, ShadowDisabledMaterialStillQueuesItsMaterialChanges) {
    auto application = make_app<UnshadowedMaterial>();
    const auto entity = application.world_mut().spawn(mesh::Mesh3d{}, pbr::MeshMaterial3d<UnshadowedMaterial>{}).id();
    application.update();
    EXPECT_TRUE(queued<UnshadowedMaterial>(application, entity));
}

TEST(MaterialPluginSchedule, RenderWorldPresenceStillQueuesMainWorldChanges) {
    auto application = make_app(false, false, true);
    const auto entity = application.world_mut().spawn(mesh::Mesh3d{}, Component{}).id();
    ASSERT_TRUE(application.run_schedule(app::PostUpdate));
    EXPECT_TRUE(queued(application, entity));
}

TEST(MaterialPluginSchedule, RenderWorldPresenceStillMarksMeshAfterMaterialSwap) {
    expect_swap_marks_mesh(false, true);
}

TEST(MaterialPluginSchedule, QueueDropsStaleEntriesOnEachFrame) {
    auto application = make_app();
    const auto entity = application.world_mut().spawn(mesh::Mesh3d{}, Component{}).id();
    application.update();
    ASSERT_TRUE(queued(application, entity));
    const auto stale = application.world_mut().spawn(mesh::Mesh3d{}).id();
    application.resource_mut<Queue>().entities.push_back(stale);
    application.update();
    EXPECT_FALSE(queued(application, stale));
}
}  // namespace
