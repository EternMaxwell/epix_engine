#include <gtest/gtest.h>
#include <array>
#include <string>
#include <epix/pbr/mesh_view_key.hpp>

namespace {
using namespace epix;
using Key = pbr::MeshPipelineKey;

class MeshViewKeyContract : public testing::Test {
protected:
    ecs::World world{3};
    decltype(ecs::make_system_unique(pbr::check_views_need_specialization)) system;
    render::view::RetainedViewEntity id = render::view::RetainedViewEntity::create(
        render::sync_world::MainEntity{ecs::Entity::from_index(10)}, std::nullopt, 0);

    void SetUp() override {
        world.init_resource<pbr::ViewKeyCache>();
        world.init_resource<pbr::ViewSpecializationTicks>();
        system = ecs::make_system_unique(pbr::check_views_need_specialization);
        system->initialize(world);
    }
    ecs::Entity spawn(bool hdr = false) {
        return world.spawn(render::view::ExtractedView{.retained_view_entity = id, .hdr = hdr},
                           render::view::Msaa::Off).id();
    }
    void run() {
        world.increment_change_tick();
        ASSERT_TRUE(system->run({}, world));
    }
    bool recorded() const { return world.resource<pbr::ViewKeyCache>().keys.contains(id); }
    Key key() const { return world.resource<pbr::ViewKeyCache>().keys.at(id); }
    ecs::Tick tick() const { return world.resource<pbr::ViewSpecializationTicks>().ticks.at(id); }
};

TEST_F(MeshViewKeyContract, MissingProjectionStillRecordsViewAndTick) {
    spawn(); run();
    ASSERT_TRUE(recorded());
    EXPECT_EQ(key(), Key::from_msaa_samples(1) | Key::SHADOW_FILTER_METHOD_GAUSSIAN);
    EXPECT_TRUE(world.resource<pbr::ViewSpecializationTicks>().ticks.contains(id));
    const auto first = tick(); run(); EXPECT_EQ(tick(), first);
}

TEST_F(MeshViewKeyContract, ProjectionTransitionsIncludeRemoval) {
    const auto entity = spawn();
    world.entity_mut(entity).insert(camera::Projection{}); run();
    ASSERT_TRUE(recorded());
    EXPECT_EQ(key() & Key::VIEW_PROJECTION_RESERVED_BITS, Key::VIEW_PROJECTION_PERSPECTIVE);
    const auto perspective_tick = tick();
    world.entity_mut(entity).insert(camera::Projection{camera::OrthographicProjection{}}); run();
    EXPECT_EQ(key() & Key::VIEW_PROJECTION_RESERVED_BITS, Key::VIEW_PROJECTION_ORTHOGRAPHIC);
    EXPECT_NE(tick(), perspective_tick);
    world.entity_mut(entity).insert(camera::Projection{camera::CustomProjection{}}); run();
    EXPECT_EQ(key() & Key::VIEW_PROJECTION_RESERVED_BITS, Key::VIEW_PROJECTION_NONSTANDARD);
    const auto custom_tick = tick();
    world.entity_mut(entity).remove<camera::Projection>(); run();
    EXPECT_EQ(key() & Key::VIEW_PROJECTION_RESERVED_BITS, Key::VIEW_PROJECTION_NONSTANDARD);
    EXPECT_EQ(tick(), custom_tick) << "absent and custom both contribute zero projection bits";
}

TEST_F(MeshViewKeyContract, NonHdrTonemappingMethodsDoNotRequireCamera3d) {
    const auto entity = spawn();
    world.entity_mut(entity).insert(camera::Projection{});
    const std::array methods{core_graph::Tonemapping::None, core_graph::Tonemapping::Reinhard,
        core_graph::Tonemapping::ReinhardLuminance, core_graph::Tonemapping::AcesFitted,
        core_graph::Tonemapping::AgX, core_graph::Tonemapping::SomewhatBoringDisplayTransform,
        core_graph::Tonemapping::TonyMcMapface, core_graph::Tonemapping::BlenderFilmic};
    std::optional<ecs::Tick> previous;
    for (const auto method : methods) {
        SCOPED_TRACE(static_cast<int>(method));
        world.entity_mut(entity).insert(method); run(); ASSERT_TRUE(recorded());
        EXPECT_TRUE(key().contains(Key::TONEMAP_IN_SHADER));
        EXPECT_EQ(key() & Key::TONEMAP_METHOD_RESERVED_BITS, pbr::tonemapping_pipeline_key(method));
        if (previous) EXPECT_NE(tick(), *previous);
        previous = tick(); run(); EXPECT_EQ(tick(), *previous);
    }
    world.entity_mut(entity).remove<core_graph::Tonemapping>(); run();
    EXPECT_FALSE(key().contains(Key::TONEMAP_IN_SHADER));
    EXPECT_EQ(key() & Key::TONEMAP_METHOD_RESERVED_BITS, Key::TONEMAP_METHOD_NONE);
    EXPECT_NE(tick(), *previous);
}

TEST_F(MeshViewKeyContract, HdrSuppressesTonemappingAndDitherEvenWithCamera3d) {
    const auto entity = spawn(true);
    world.entity_mut(entity).insert(camera::Camera3d{}, core_graph::Tonemapping::AgX,
                                    core_graph::DebandDither::Enabled); run();
    ASSERT_TRUE(recorded());
    EXPECT_FALSE(key().contains(Key::TONEMAP_IN_SHADER));
    EXPECT_FALSE(key().contains(Key::DEBAND_DITHER));
    EXPECT_EQ(key() & Key::TONEMAP_METHOD_RESERVED_BITS, Key::TONEMAP_METHOD_NONE);
    const auto hdr_tick = tick();
    world.entity_mut(entity).get_mut<render::view::ExtractedView>()->get_mut().hdr = false; run();
    EXPECT_TRUE(key().contains(Key::TONEMAP_IN_SHADER));
    EXPECT_TRUE(key().contains(Key::DEBAND_DITHER));
    EXPECT_EQ(key() & Key::TONEMAP_METHOD_RESERVED_BITS, Key::TONEMAP_METHOD_AGX);
    EXPECT_NE(tick(), hdr_tick);
}

TEST_F(MeshViewKeyContract, DitherIsIndependentOfTonemappingAndCamera3d) {
    const auto entity = spawn();
    world.entity_mut(entity).insert(camera::Projection{}, core_graph::DebandDither::Enabled); run();
    ASSERT_TRUE(recorded());
    EXPECT_TRUE(key().contains(Key::DEBAND_DITHER));
    EXPECT_FALSE(key().contains(Key::TONEMAP_IN_SHADER));
    const auto enabled_tick = tick();
    world.entity_mut(entity).insert(core_graph::DebandDither::Disabled); run();
    EXPECT_FALSE(key().contains(Key::DEBAND_DITHER)); EXPECT_NE(tick(), enabled_tick);
    const auto disabled_tick = tick();
    world.entity_mut(entity).remove<core_graph::DebandDither>(); run();
    EXPECT_EQ(tick(), disabled_tick);
}

TEST_F(MeshViewKeyContract, ProbePresenceAndRemovalChangeTicksOnlyWhenKeyChanges) {
    const auto entity = spawn(); world.entity_mut(entity).insert(camera::Projection{});
    run(); ASSERT_TRUE(recorded()); const auto plain = key(); const auto first = tick();
    world.entity_mut(entity).insert(pbr::RenderViewLightProbes<pbr::EnvironmentMapLight>{}); run();
    EXPECT_TRUE(key().contains(Key::ENVIRONMENT_MAP)); EXPECT_NE(tick(), first);
    const auto environment_tick = tick(); run(); EXPECT_EQ(tick(), environment_tick);
    world.entity_mut(entity).insert(pbr::RenderViewLightProbes<pbr::IrradianceVolume>{}); run();
    EXPECT_TRUE(key().contains(Key::ENVIRONMENT_MAP)); EXPECT_TRUE(key().contains(Key::IRRADIANCE_VOLUME));
    EXPECT_NE(tick(), environment_tick);
    world.entity_mut(entity).remove<pbr::RenderViewLightProbes<pbr::EnvironmentMapLight>>(); run();
    EXPECT_FALSE(key().contains(Key::ENVIRONMENT_MAP)); EXPECT_TRUE(key().contains(Key::IRRADIANCE_VOLUME));
    world.entity_mut(entity).remove<pbr::RenderViewLightProbes<pbr::IrradianceVolume>>(); run();
    EXPECT_EQ(key(), plain); const auto removed_tick = tick(); run(); EXPECT_EQ(tick(), removed_tick);
}

TEST_F(MeshViewKeyContract, CacheEntriesRemainIndependentAcrossRetainedSubviews) {
    const auto entity = spawn(); world.entity_mut(entity).insert(camera::Projection{});
    auto other_id = id; other_id.subview_index = 1;
    world.spawn(render::view::ExtractedView{.retained_view_entity = other_id}, render::view::Msaa::Sample4,
                camera::Projection{});
    run(); ASSERT_TRUE(recorded());
    const auto other_key = world.resource<pbr::ViewKeyCache>().keys.at(other_id);
    const auto other_tick = world.resource<pbr::ViewSpecializationTicks>().ticks.at(other_id);
    EXPECT_NE(other_key, key());
    world.entity_mut(entity).insert(core_graph::DebandDither::Enabled); run();
    EXPECT_EQ(world.resource<pbr::ViewKeyCache>().keys.at(other_id), other_key);
    EXPECT_EQ(world.resource<pbr::ViewSpecializationTicks>().ticks.at(other_id), other_tick);
    EXPECT_NE(tick(), other_tick);
}

TEST_F(MeshViewKeyContract, OptionalInputsProduceNativeComparableRecords) {
    const auto entity = spawn();
    const std::array methods{core_graph::Tonemapping::None, core_graph::Tonemapping::Reinhard,
        core_graph::Tonemapping::ReinhardLuminance, core_graph::Tonemapping::AcesFitted,
        core_graph::Tonemapping::AgX, core_graph::Tonemapping::SomewhatBoringDisplayTransform,
        core_graph::Tonemapping::TonyMcMapface, core_graph::Tonemapping::BlenderFilmic};
    std::string records;
    for (bool hdr : {false, true}) for (unsigned projection = 0; projection < 4; ++projection)
    for (unsigned method = 0; method < 9; ++method) for (unsigned dither = 0; dither < 3; ++dither)
    for (unsigned probes = 0; probes < 4; ++probes) {
        auto view = world.entity_mut(entity);
        view.get_mut<render::view::ExtractedView>()->get_mut().hdr = hdr;
        view.remove<camera::Projection>();
        if (projection == 1) view.insert(camera::Projection{});
        if (projection == 2) view.insert(camera::Projection{camera::OrthographicProjection{}});
        if (projection == 3) view.insert(camera::Projection{camera::CustomProjection{}});
        view.remove<core_graph::Tonemapping>();
        if (method) view.insert(methods[method - 1]);
        view.remove<core_graph::DebandDither>();
        if (dither) view.insert(dither == 2 ? core_graph::DebandDither::Enabled : core_graph::DebandDither::Disabled);
        view.remove<pbr::RenderViewLightProbes<pbr::EnvironmentMapLight>>();
        view.remove<pbr::RenderViewLightProbes<pbr::IrradianceVolume>>();
        if (probes & 1) view.insert(pbr::RenderViewLightProbes<pbr::EnvironmentMapLight>{});
        if (probes & 2) view.insert(pbr::RenderViewLightProbes<pbr::IrradianceVolume>{});
        run(); ASSERT_TRUE(recorded());
        if (!records.empty()) records += ',';
        records += std::to_string(key().bits());
    }
    RecordProperty("native_comparison_records", records);
}

TEST(MeshViewKeyHelperContract, HdrIgnoresTonemappingAndDitherInputs) {
    pbr::MeshViewKeyInputs inputs;
    inputs.hdr = true; const auto plain = pbr::make_mesh_view_key(inputs);
    inputs.tonemap_in_shader = true; inputs.deband_dither = true;
    EXPECT_EQ(pbr::make_mesh_view_key(inputs), plain);
}

TEST(MeshViewKeyHelperContract, MethodBitsRequireTonemappingPresence) {
    pbr::MeshViewKeyInputs inputs;
    inputs.tonemapping = core_graph::Tonemapping::BlenderFilmic;
    const auto plain = pbr::make_mesh_view_key(inputs);
    EXPECT_EQ(plain & Key::TONEMAP_METHOD_RESERVED_BITS, Key::TONEMAP_METHOD_NONE);
    inputs.tonemap_in_shader = true;
    EXPECT_EQ(pbr::make_mesh_view_key(inputs), plain | Key::TONEMAP_IN_SHADER | Key::TONEMAP_METHOD_BLENDER_FILMIC);
}

}  // namespace
