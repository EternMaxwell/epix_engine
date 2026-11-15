#include <gtest/gtest.h>
#include <epix/pbr/clustered_decal_extract.hpp>
#include <epix/pbr/cluster_prepare.hpp>
#include <epix/pbr/light_systems.hpp>
#include "../../render/header/shared_shader_libraries_fixture.hpp"
#include <format>

namespace {
namespace pbr = epix::pbr;
namespace ecs = epix::ecs;
namespace render = epix::render;
namespace camera = epix::camera;
using Id = epix::assets::AssetId<epix::image::Image>;
using Handle = epix::assets::Handle<epix::image::Image>;
using RenderEntity = render::sync_world::RenderEntity;

Handle image(unsigned index) {
    return Handle{Id{uuids::uuid::from_string(std::format("00000000-0000-0000-0000-{:012x}", index)).value()}};
}
camera::ViewVisibility visibility(bool visible) {
    camera::ViewVisibility value;
    if (visible) value.set_visible();
    return value;
}
epix::transform::GlobalTransform transform(float x = 0) {
    auto matrix = glm::translate(glm::mat4(1), glm::vec3(x, -3, 7));
    matrix = glm::rotate(matrix, 0.5f, glm::normalize(glm::vec3(1, 2, 3)));
    matrix = glm::scale(matrix, glm::vec3(2, 3, 4));
    return {matrix};
}
template <typename F>
void run(F function, ecs::World& world) {
    auto system = ecs::make_system_unique(function);
    system->initialize(world); ASSERT_TRUE(system->run({}, world)); system->apply_deferred(world);
}
struct Worlds {
    ecs::World main{3}, render{3};
    Worlds() {
        render.insert_resource(epix::app::ExtractedWorld{main});
        render.init_resource<pbr::RenderClusteredDecals>();
        render.init_resource<pbr::GlobalClusterableObjectMeta>();
        for (unsigned i = 0; i < 12; ++i) render.spawn();
    }
    template <typename Component>
    std::pair<ecs::Entity, ecs::Entity> spawn(Component value, bool visible = true, float x = 0) {
        const auto target = render.spawn().id();
        const auto source = main.spawn(std::move(value), RenderEntity{target}, transform(x), visibility(visible)).id();
        return {source, target};
    }
    void extract() { run(pbr::extract_decals, render); }
    void copy() { run(pbr::extract_clustered_decal, render); }
    void prepare() { run(pbr::prepare_decals, render); }
    const auto& records() const { return render.resource<pbr::RenderClusteredDecals>(); }
};

TEST(ClusteredDecalExtract, EmptyFrameClearsPreviouslyInsertedEntity) {
    Worlds worlds;
    const auto entity = ecs::Entity::from_index(50);
    worlds.render.resource_mut<pbr::RenderClusteredDecals>().insert_decal(entity, {}, glm::mat4(1), 7);
    ASSERT_EQ(worlds.records().get(entity), 0u);
    worlds.extract(); EXPECT_FALSE(worlds.records().get(entity));
    worlds.extract(); EXPECT_FALSE(worlds.records().get(entity));
}
TEST(ClusteredDecalExtract, UsesRenderEntityIdentityAndNativeFamilyOrder) {
    Worlds worlds;
    const auto directional = worlds.spawn(pbr::DirectionalLightTexture{});
    const auto point = worlds.spawn(pbr::PointLightTexture{});
    const auto spot = worlds.spawn(pbr::SpotLightTexture{});
    const auto decal = worlds.spawn(pbr::ClusteredDecal{});
    worlds.extract();
    EXPECT_EQ(worlds.records().get(decal.second), 0u); EXPECT_EQ(worlds.records().get(spot.second), 1u);
    EXPECT_EQ(worlds.records().get(point.second), 2u); EXPECT_EQ(worlds.records().get(directional.second), 3u);
    for (auto source : {decal.first, spot.first, point.first, directional.first}) EXPECT_FALSE(worlds.records().get(source));
}

TEST(ClusteredDecalExtract, InvisibleFamiliesAreSkippedAndLaterVisibilityRebuilds) {
    Worlds worlds;
    const std::array objects{worlds.spawn(pbr::ClusteredDecal{}, false), worlds.spawn(pbr::SpotLightTexture{}, false),
        worlds.spawn(pbr::PointLightTexture{}, false), worlds.spawn(pbr::DirectionalLightTexture{}, false)};
    worlds.extract();
    for (const auto [source, target] : objects) EXPECT_FALSE(worlds.records().get(target));
    for (const auto [source, target] : objects) worlds.main.entity_mut(source).insert(visibility(true));
    worlds.extract();
    for (unsigned i = 0; i < objects.size(); ++i) EXPECT_EQ(worlds.records().get(objects[i].second), i);
    for (const auto [source, target] : objects) worlds.main.entity_mut(source).insert(visibility(false));
    worlds.extract();
    for (const auto [source, target] : objects) EXPECT_FALSE(worlds.records().get(target));
}
TEST(ClusteredDecalExtract, RequiresMappingTransformAndViewVisibilityForRecords) {
    Worlds worlds;
    const auto no_transform = worlds.spawn(pbr::ClusteredDecal{});
    const auto no_visibility = worlds.spawn(pbr::SpotLightTexture{});
    const auto no_mapping = worlds.spawn(pbr::PointLightTexture{});
    worlds.main.entity_mut(no_transform.first).remove<epix::transform::GlobalTransform>();
    worlds.main.entity_mut(no_visibility.first).remove<camera::ViewVisibility>();
    worlds.main.entity_mut(no_mapping.first).remove<RenderEntity>();
    worlds.extract();
    for (auto target : {no_transform.second, no_visibility.second, no_mapping.second})
        EXPECT_FALSE(worlds.records().get(target));
}
TEST(ClusteredDecalExtract, ComponentCopyIncludesInvisibleMissingTransformAndAllTextures) {
    Worlds worlds;
    pbr::ClusteredDecal decal{.base_color_texture = image(1), .normal_map_texture = image(2),
        .metallic_roughness_texture = image(3), .emissive_texture = image(4), .tag = UINT32_MAX};
    const auto [source, target] = worlds.spawn(decal, false);
    worlds.main.entity_mut(source).remove<epix::transform::GlobalTransform>();
    worlds.copy(); const auto copy = worlds.render.entity(target).get<pbr::ClusteredDecal>();
    ASSERT_TRUE(copy); EXPECT_EQ(copy->get().tag, UINT32_MAX);
    EXPECT_EQ(copy->get().base_color_texture->id(), image(1).id());
    EXPECT_EQ(copy->get().normal_map_texture->id(), image(2).id());
    EXPECT_EQ(copy->get().metallic_roughness_texture->id(), image(3).id());
    EXPECT_EQ(copy->get().emissive_texture->id(), image(4).id());
    worlds.extract(); EXPECT_FALSE(worlds.records().get(target));
    worlds.main.entity_mut(source).insert(pbr::ClusteredDecal{.tag = 7});
    worlds.copy(); EXPECT_EQ(worlds.render.entity(target).get<pbr::ClusteredDecal>()->get().tag, 7u);
    EXPECT_FALSE(worlds.render.entity(target).get<pbr::ClusteredDecal>()->get().base_color_texture);
}
TEST(ClusteredDecalExtract, DespawnAndComponentRemovalClearTheirRecordsOnTheNextFrame) {
    Worlds worlds;
    const auto a = worlds.spawn(pbr::ClusteredDecal{}), b = worlds.spawn(pbr::SpotLightTexture{});
    worlds.extract(); ASSERT_TRUE(worlds.records().get(a.second)); ASSERT_TRUE(worlds.records().get(b.second));
    worlds.main.entity_mut(a.first).despawn(); worlds.main.entity_mut(b.first).remove<pbr::SpotLightTexture>();
    worlds.extract(); EXPECT_FALSE(worlds.records().get(a.second)); EXPECT_FALSE(worlds.records().get(b.second));
}
TEST(ClusteredDecalExtract, SharedRenderEntityRetainsLastFamilyIndex) {
    Worlds worlds;
    const auto [source, target] = worlds.spawn(pbr::ClusteredDecal{});
    worlds.main.entity_mut(source).insert(pbr::SpotLightTexture{}, pbr::PointLightTexture{},
        pbr::DirectionalLightTexture{});
    worlds.extract(); EXPECT_EQ(worlds.records().get(target), 3u);
}

TEST(ClusteredDecalExtract, PreparePublishesOnlyVisibleCopiedDecalsAndPreservesLightIndices) {
    Worlds worlds;
    const auto visible = worlds.spawn(pbr::ClusteredDecal{}), hidden = worlds.spawn(pbr::ClusteredDecal{}, false);
    const auto spot = worlds.spawn(pbr::SpotLightTexture{});
    auto& indices = worlds.render.resource_mut<pbr::GlobalClusterableObjectMeta>().entity_to_index;
    indices.emplace(spot.second, 73);
    worlds.extract(); worlds.copy(); worlds.prepare();
    ASSERT_EQ(indices.size(), 2u); EXPECT_EQ(indices.at(visible.second), 0u); EXPECT_EQ(indices.at(spot.second), 73u);
    EXPECT_FALSE(indices.contains(hidden.second));
    worlds.main.entity_mut(visible.first).insert(visibility(false));
    indices.clear(); indices.emplace(spot.second, 91);
    worlds.extract(); worlds.copy(); worlds.prepare();
    EXPECT_EQ(indices.size(), 1u); EXPECT_EQ(indices.at(spot.second), 91u);
}
TEST(ClusteredDecalExtract, PrepareRequiresTheRenderComponentAndOverwritesMatchingIndex) {
    Worlds worlds; const auto a = worlds.spawn(pbr::ClusteredDecal{});
    auto& indices = worlds.render.resource_mut<pbr::GlobalClusterableObjectMeta>().entity_to_index;
    worlds.extract(); worlds.prepare(); EXPECT_TRUE(indices.empty());
    worlds.copy(); indices.emplace(a.second, 99); worlds.prepare(); EXPECT_EQ(indices.at(a.second), 0u);
}
TEST(ClusteredDecalExtract, AssignmentThroughExtractionReachesViewClusterIndices) {
    Worlds worlds;
    worlds.main.insert_resource(pbr::GlobalClusterSettings{.supports_storage_buffers = true,
        .clustered_decals_are_usable = true, .max_uniform_buffer_clusterable_objects = 204,
        .view_cluster_bindings_max_indices = 65536});
    worlds.main.init_resource<pbr::GlobalVisibleClusterableObjects>();
    camera::Camera view_camera;
    camera::PerspectiveProjection projection;
    projection.aspect_ratio = 1;
    view_camera.computed.clip_from_view = projection.get_clip_from_view();
    view_camera.viewport = camera::Viewport{.physical_size = {64, 64}};
    pbr::ClusterConfig config;
    config.kind = pbr::ClusterConfig::Kind::XYZ;
    config.dimensions = {2, 2, 4};
    config.dynamic_resizing = false;
    const auto render_view = worlds.render.spawn().id();
    const auto view = worlds.main.spawn(view_camera, RenderEntity{render_view},
        camera::Frustum::from_clip_from_world(view_camera.computed.clip_from_view), config,
        pbr::Clusters{}, epix::transform::GlobalTransform{}).id();
    const auto decal = worlds.spawn(pbr::ClusteredDecal{.tag = 23});
    worlds.main.entity_mut(decal.first).insert(epix::transform::GlobalTransform{
        glm::translate(glm::mat4(1), glm::vec3(0, 0, -10))});
    run(pbr::assign_objects_to_clusters, worlds.main);
    const auto& clusters = worlds.main.entity(view).get<pbr::Clusters>()->get();
    std::size_t assigned = 0;
    for (const auto& cluster : clusters.clusterable_objects) assigned += cluster.counts.decals;
    ASSERT_GT(assigned, 0u);
    run(pbr::extract_clusters, worlds.render);
    worlds.extract(); worlds.copy(); worlds.prepare();
    const auto extracted = worlds.render.entity(render_view).get<pbr::ExtractedClusterableObjects>();
    ASSERT_TRUE(extracted);
    std::size_t extracted_decals = 0;
    for (const auto& record : extracted->get().data) {
        if (record.kind == pbr::ExtractedClusterableObjectElement::Kind::ClusterHeader) continue;
        ++extracted_decals;
        EXPECT_EQ(record.entity, decal.second);
    }
    EXPECT_EQ(extracted_decals, assigned);
    const auto bindings = pbr::prepare_view_cluster_bindings(extracted->get().data,
        worlds.render.resource<pbr::GlobalClusterableObjectMeta>().entity_to_index,
        wgpu::BufferBindingType::eReadOnlyStorage, true);
    const auto& storage = std::get<pbr::ViewClusterBuffersStorage>(bindings.buffers.buffers);
    ASSERT_EQ(storage.clusterable_object_index_lists.get().data.size(), assigned);
    for (auto index : storage.clusterable_object_index_lists.get().data) EXPECT_EQ(index, 0u);
    worlds.main.entity_mut(decal.first).despawn();
    run(pbr::assign_objects_to_clusters, worlds.main);
    run(pbr::extract_clusters, worlds.render);
    worlds.extract();
    worlds.render.resource_mut<pbr::GlobalClusterableObjectMeta>().entity_to_index.clear();
    worlds.prepare();
    const auto removed = pbr::prepare_view_cluster_bindings(
        worlds.render.entity(render_view).get<pbr::ExtractedClusterableObjects>()->get().data,
        worlds.render.resource<pbr::GlobalClusterableObjectMeta>().entity_to_index,
        wgpu::BufferBindingType::eReadOnlyStorage, true);
    EXPECT_EQ(removed.n_indices, 0u);
    EXPECT_FALSE(worlds.records().get(decal.second));
}

class ClusteredDecalExtractGpu : public shared_shader_test::Graphics,
                                public testing::WithParamInterface<render::Backends> {
   protected:
    Worlds worlds;
    void SetUp() override {
        initialize(GetParam()); ASSERT_TRUE(device);
        worlds.render.insert_resource(device); worlds.render.insert_resource(queue);
        worlds.render.init_resource<pbr::DecalsBuffer>();
    }
    const pbr::DecalsBuffer& upload() {
        run(pbr::upload_decals, worlds.render);
        return worlds.render.resource<pbr::DecalsBuffer>();
    }
    void expect_matrix(const glm::mat4& actual, const glm::mat4& expected) {
        for (unsigned column = 0; column < 4; ++column)
            for (unsigned row = 0; row < 4; ++row) EXPECT_NEAR(actual[column][row], expected[column][row], 2e-6f);
    }
};

TEST_P(ClusteredDecalExtractGpu, FourFamiliesKeepTextureOrderTagsAndAffineInverse) {
    const auto decal = worlds.spawn(pbr::ClusteredDecal{.base_color_texture = image(1), .normal_map_texture = image(2),
        .metallic_roughness_texture = image(1), .emissive_texture = image(3), .tag = 73}, true, 1);
    const auto spot = worlds.spawn(pbr::SpotLightTexture{.image = image(2)}, true, 2);
    const auto point = worlds.spawn(pbr::PointLightTexture{.image = image(4),
        .cubemap_layout = camera::CubemapLayout::SequenceHorizontal}, true, 3);
    const auto directional = worlds.spawn(pbr::DirectionalLightTexture{.image = image(1), .tiled = true}, true, 4);
    worlds.extract(); const auto& buffer = upload(); ASSERT_EQ(buffer.len(), 4u);
    EXPECT_EQ(buffer.get(0)->image_indices, (std::array<std::int32_t, 4>{0, 1, 0, 2}));
    EXPECT_EQ(buffer.get(1)->image_indices, (std::array<std::int32_t, 4>{1, -1, -1, -1}));
    EXPECT_EQ(buffer.get(2)->image_indices, (std::array<std::int32_t, 4>{3, -1, -1, -1}));
    EXPECT_EQ(buffer.get(3)->image_indices, (std::array<std::int32_t, 4>{0, -1, -1, -1}));
    const std::array expected_tags{73u, 0u, 3u, 1u};
    for (unsigned i = 0; i < 4; ++i) {
        EXPECT_EQ(buffer.get(i)->tag, expected_tags[i]);
        EXPECT_EQ(buffer.get(i)->pad_a | buffer.get(i)->pad_b | buffer.get(i)->pad_c, 0u);
        expect_matrix(buffer.get(i)->local_from_world, glm::inverse(transform(float(i + 1)).matrix));
    }
}
TEST_P(ClusteredDecalExtractGpu, NextFrameRebuildsBothImageMapsAndDropsOldRecords) {
    const auto first = worlds.spawn(pbr::ClusteredDecal{.base_color_texture = image(10)}, true);
    const auto second = worlds.spawn(pbr::SpotLightTexture{.image = image(20)}, true);
    worlds.extract(); const auto& buffer = upload(); ASSERT_EQ(buffer.len(), 2u);
    const auto old_index = *worlds.records().get(second.second);
    EXPECT_EQ(buffer.get(static_cast<unsigned>(old_index))->image_indices[0], 1);
    worlds.main.entity_mut(first.first).insert(visibility(false));
    worlds.extract(); upload(); ASSERT_EQ(buffer.len(), 1u);
    EXPECT_FALSE(worlds.records().get(first.second)); EXPECT_EQ(worlds.records().get(second.second), 0u);
    EXPECT_EQ(buffer.get(0)->image_indices, (std::array<std::int32_t, 4>{0, -1, -1, -1}));
    worlds.main.entity_mut(second.first).despawn();
    worlds.extract(); upload(); ASSERT_EQ(buffer.len(), 1u);
    EXPECT_FALSE(worlds.records().get(second.second));
    EXPECT_EQ(buffer.get(0)->local_from_world, glm::mat4(1));
    EXPECT_EQ(buffer.get(0)->image_indices, (std::array<std::int32_t, 4>{}));
}
TEST_P(ClusteredDecalExtractGpu, PointLayoutsAndDirectionalTilingAreExplicitTags) {
    const std::array layouts{camera::CubemapLayout::CrossVertical, camera::CubemapLayout::CrossHorizontal,
        camera::CubemapLayout::SequenceVertical, camera::CubemapLayout::SequenceHorizontal};
    std::array<ecs::Entity, 4> points;
    for (unsigned i = 0; i < layouts.size(); ++i)
        points[i] = worlds.spawn(pbr::PointLightTexture{.image = image(1), .cubemap_layout = layouts[i]}).second;
    const auto untiled = worlds.spawn(pbr::DirectionalLightTexture{.image = image(1), .tiled = false});
    const auto tiled = worlds.spawn(pbr::DirectionalLightTexture{.image = image(1), .tiled = true});
    worlds.extract(); const auto& buffer = upload(); ASSERT_EQ(buffer.len(), 6u);
    for (unsigned i = 0; i < points.size(); ++i)
        EXPECT_EQ(buffer.get(static_cast<unsigned>(*worlds.records().get(points[i])))->tag, i);
    EXPECT_EQ(buffer.get(static_cast<unsigned>(*worlds.records().get(untiled.second)))->tag, 0u);
    EXPECT_EQ(buffer.get(static_cast<unsigned>(*worlds.records().get(tiled.second)))->tag, 1u);
}
INSTANTIATE_TEST_SUITE_P(Native, ClusteredDecalExtractGpu,
    testing::Values(render::Backends::Dx12, render::Backends::Vulkan));
}  // namespace
