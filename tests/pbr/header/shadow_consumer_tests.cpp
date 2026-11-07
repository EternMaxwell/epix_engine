#include <epix/pbr/mesh_instance.hpp>
#include <epix/pbr/material_plugin.hpp>
#include <epix/pbr/pipeline_specialization_cache.hpp>

#include "prepass_foundation_fixture.hpp"
#include "material_test_binding.hpp"

namespace {
struct SweepMaterialA : pbr::Material<SweepMaterialA> {};
struct SweepMaterialB : pbr::Material<SweepMaterialB> {};
}  // namespace

template <>
struct epix::render::render_resource::AsBindGroup<SweepMaterialA>
    : material_test::EmptyBinding<SweepMaterialA> {};
template <>
struct epix::render::render_resource::AsBindGroup<SweepMaterialB>
    : material_test::EmptyBinding<SweepMaterialB> {};

namespace {
class SharedMaterialSweep : public PrepassFoundation, public testing::WithParamInterface<unsigned> {
    void add_material_plugins() override {
        if (GetParam() >= 1) app.add_plugins(pbr::MaterialPlugin<SweepMaterialA>{});
        if (GetParam() >= 2) app.add_plugins(pbr::MaterialPlugin<SweepMaterialB>{});
    }
};

TEST_P(SharedMaterialSweep, PbrPluginSweepsRemovedMeshesAndAdvancesOneTickPerExtraction) {
    const auto removed = app.world_mut().spawn(mesh::Mesh3d{}).id();
    const auto replaced = app.world_mut().spawn(mesh::Mesh3d{}).id();
    const auto extract = [&] {
        auto render_app = app.take_sub_app(render::Render);
        ASSERT_TRUE(render_app);
        render_app->extract(app);
        render_app->resource_scope([](ecs::Schedules& schedules, ecs::World& world) {
            schedules.schedule_mut(render::ExtractSchedule).apply_deferred(world);
        });
        app.insert_sub_app(render::Render, std::move(render_app));
        render_world = &app.get_sub_app_mut(render::Render)->get().world_mut();
    };
    extract();
    ASSERT_FALSE(HasFatalFailure());
    auto& registry = render_world->resource_mut<pbr::RenderMaterialInstances>();
    registry.current_change_tick = ecs::Tick{100};
    const auto material = assets::UntypedAssetId{assets::AssetId<SweepMaterialA>::invalid()};
    registry.instances.emplace(render::sync_world::MainEntity{removed},
                               pbr::RenderMaterialInstance{material, ecs::Tick{99}});
    registry.instances.emplace(render::sync_world::MainEntity{replaced},
                               pbr::RenderMaterialInstance{material, ecs::Tick{100}});
    app.world_mut().entity_mut(removed).remove<mesh::Mesh3d>();
    app.world_mut().entity_mut(replaced).remove<mesh::Mesh3d>();
    app.world_mut().entity_mut(replaced).insert(mesh::Mesh3d{});
    extract();
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_FALSE(registry.instances.contains(render::sync_world::MainEntity{removed}));
    EXPECT_TRUE(registry.instances.contains(render::sync_world::MainEntity{replaced}));
    EXPECT_EQ(registry.current_change_tick, ecs::Tick{101})
        << "the shared sweep belongs to PbrPlugin, independent of typed material count";
    extract();
    ASSERT_FALSE(HasFatalFailure());
    EXPECT_EQ(registry.current_change_tick, ecs::Tick{102});
}

INSTANTIATE_TEST_SUITE_P(ZeroOneTwoTypes, SharedMaterialSweep, testing::Values(0u, 1u, 2u));
}  // namespace
