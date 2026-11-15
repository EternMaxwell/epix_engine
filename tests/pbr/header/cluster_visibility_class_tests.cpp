#include <gtest/gtest.h>

#include <epix/app.hpp>
#include <epix/camera/visibility.hpp>
#include <epix/mesh/components.hpp>
#include <epix/pbr/cluster_visibility_class.hpp>
#include <epix/pbr/directional_light.hpp>
#include <epix/pbr/light_cluster.hpp>
#include <epix/pbr/point_light.hpp>
#include <epix/pbr/spot_light.hpp>

#include <algorithm>
#include <array>
#include <vector>

namespace {
namespace camera = epix::camera;
namespace ecs = epix::ecs;
namespace pbr = epix::pbr;
struct OtherClass {};
auto cluster_class() { return epix::meta::type_index(epix::meta::type_id<pbr::ClusterVisibilityClass>()); }
auto other_class() { return epix::meta::type_index(epix::meta::type_id<OtherClass>()); }
std::vector<epix::meta::type_index> classes(const ecs::World& world, ecs::Entity entity) {
    return world.entity(entity).get<camera::VisibilityClass>()->get().classes;
}

template <typename Component>
class ClusterVisibility : public testing::Test {};
using ClusterComponents = testing::Types<pbr::PointLight, pbr::SpotLight, pbr::DirectionalLight, pbr::ClusteredDecal>;
TYPED_TEST_SUITE(ClusterVisibility, ClusterComponents);

TYPED_TEST(ClusterVisibility, StandaloneWorldAddsExactSharedClassAndRequirements) {
    ecs::World world(3);
    const auto entity = world.spawn(TypeParam{}).id();
    EXPECT_EQ(classes(world, entity), std::vector{cluster_class()});
    EXPECT_TRUE(world.entity(entity).template contains<epix::transform::Transform>());
    EXPECT_TRUE(world.entity(entity).template contains<camera::Visibility>());
}

TYPED_TEST(ClusterVisibility, ExistingClassIsPreserved) {
    ecs::World world(3);
    const auto entity = world.spawn(camera::VisibilityClass{other_class()}).id();
    world.entity_mut(entity).insert(TypeParam{});
    EXPECT_EQ(classes(world, entity), (std::vector{other_class(), cluster_class()}));
}

TYPED_TEST(ClusterVisibility, ReplacementDoesNotRunAddHook) {
    ecs::World world(3);
    const auto entity = world.spawn(TypeParam{}).id();
    world.entity_mut(entity).insert(TypeParam{});
    world.entity_mut(entity).insert(TypeParam{});
    EXPECT_EQ(classes(world, entity), std::vector{cluster_class()});
}

TYPED_TEST(ClusterVisibility, RemovalAndReadditionAppendWithoutDeduplication) {
    ecs::World world(3);
    const auto entity = world.spawn(TypeParam{}).id();
    world.entity_mut(entity).template remove<TypeParam>();
    EXPECT_EQ(classes(world, entity), std::vector{cluster_class()});
    world.entity_mut(entity).insert(TypeParam{});
    EXPECT_EQ(classes(world, entity), (std::vector{cluster_class(), cluster_class()}));
}

TYPED_TEST(ClusterVisibility, RegistrationWorksInIndependentWorlds) {
    ecs::World first(2), second(3);
    const auto a = first.spawn(TypeParam{}).id();
    const auto b = second.spawn(camera::VisibilityClass{other_class()}, TypeParam{}).id();
    EXPECT_EQ(classes(first, a), std::vector{cluster_class()});
    EXPECT_EQ(classes(second, b), (std::vector{other_class(), cluster_class()}));
}

TEST(ClusterVisibilityClass, MixedBundleAppendsOnceForEachAddedComponent) {
    ecs::World world(3);
    const auto entity = world.spawn(camera::VisibilityClass{other_class()}, pbr::PointLight{}, pbr::SpotLight{},
                                    pbr::DirectionalLight{}, pbr::ClusteredDecal{}).id();
    EXPECT_EQ(classes(world, entity), (std::vector{other_class(), cluster_class(), cluster_class(),
                                                  cluster_class(), cluster_class()}));
    world.entity_mut(entity).insert(pbr::PointLight{}, pbr::SpotLight{});
    EXPECT_EQ(classes(world, entity).size(), 5u);
}

TEST(ClusterVisibilityClass, MeshAndLightClassesCoexist) {
    auto app = epix::app::App::create();
    app.add_plugins(camera::VisibilityPlugin{});
    auto& world = app.world_mut();
    const auto entity = world.spawn(epix::mesh::Mesh3d{}).id();
    world.entity_mut(entity).insert(pbr::PointLight{});
    EXPECT_EQ(classes(world, entity), (std::vector{epix::meta::type_index(epix::meta::type_id<epix::mesh::Mesh3d>()),
                                                  cluster_class()}));
}

TEST(ClusterVisibilityClass, CameraVisibilityRoutesAllFourTypesThroughSharedClass) {
    ecs::World world(3);
    const auto view = world.spawn(camera::Camera{}, camera::Frustum{}, camera::NoCpuCulling{}).id();
    const std::array clusterables{
        world.spawn(pbr::PointLight{}, camera::InheritedVisibility::VISIBLE, camera::ViewVisibility::HIDDEN,
                    epix::transform::GlobalTransform{}).id(),
        world.spawn(pbr::SpotLight{}, camera::InheritedVisibility::VISIBLE, camera::ViewVisibility::HIDDEN,
                    epix::transform::GlobalTransform{}).id(),
        world.spawn(pbr::DirectionalLight{}, camera::InheritedVisibility::VISIBLE, camera::ViewVisibility::HIDDEN,
                    epix::transform::GlobalTransform{}).id(),
        world.spawn(pbr::ClusteredDecal{}, camera::InheritedVisibility::VISIBLE, camera::ViewVisibility::HIDDEN,
                    epix::transform::GlobalTransform{}).id()};
    auto system = ecs::make_system_unique(camera::check_visibility);
    system->initialize(world);
    ASSERT_TRUE(system->run({}, world));
    const auto& visible = world.entity(view).get<camera::VisibleEntities>()->get();
    EXPECT_EQ(visible.len(cluster_class()), 4u);
    for (const auto entity : clusterables) {
        EXPECT_TRUE(world.entity(entity).get<camera::ViewVisibility>()->get().get());
        EXPECT_TRUE(std::ranges::contains(visible.get(cluster_class()), entity));
    }
    world.entity_mut(clusterables[0]).insert(camera::RenderLayers::layer(1));
    world.entity_mut(clusterables[1]).insert(camera::InheritedVisibility::HIDDEN);
    ASSERT_TRUE(system->run({}, world));
    EXPECT_EQ(world.entity(view).get<camera::VisibleEntities>()->get().len(cluster_class()), 2u);
}
}  // namespace
