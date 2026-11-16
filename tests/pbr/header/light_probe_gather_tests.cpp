#include <gtest/gtest.h>
#include <epix/pbr/light_probe.hpp>

#include <format>
#include <limits>

namespace probe_contracts {
struct Custom { float intensity = 3.0f; };
struct BadResult {};
struct NoFactory {};
}
namespace epix::pbr {
template <>
struct LightProbeComponent<probe_contracts::Custom> {
    using AssetId = std::uint64_t;
    using ViewLightProbeInfo = std::monostate;
    static std::optional<AssetId> id(const probe_contracts::Custom&, const render::RenderAssets<render::texture::GpuImage>&) { return 7; }
    static float intensity(const probe_contracts::Custom& value) { return value.intensity; }
    static bool affects_lightmapped_mesh_diffuse(const probe_contracts::Custom&) { return true; }
    static RenderViewLightProbes<probe_contracts::Custom> create_render_view_light_probes(
        const probe_contracts::Custom*, const render::RenderAssets<render::texture::GpuImage>&) { return {}; }
};
template <>
struct LightProbeComponent<probe_contracts::NoFactory> : LightProbeComponent<probe_contracts::Custom> {
    static std::optional<AssetId> id(const probe_contracts::NoFactory&, const render::RenderAssets<render::texture::GpuImage>&) { return 1; }
    static float intensity(const probe_contracts::NoFactory&) { return 1.0f; }
    static bool affects_lightmapped_mesh_diffuse(const probe_contracts::NoFactory&) { return false; }
};
template <>
struct LightProbeComponent<probe_contracts::BadResult> : LightProbeComponent<probe_contracts::NoFactory> {
    static std::optional<AssetId> id(const probe_contracts::BadResult&, const render::RenderAssets<render::texture::GpuImage>&) { return 1; }
    static double intensity(const probe_contracts::BadResult&) { return 1.0; }
    static bool affects_lightmapped_mesh_diffuse(const probe_contracts::BadResult&) { return false; }
};
}
namespace {
namespace pbr = epix::pbr;
namespace ecs = epix::ecs;
namespace render = epix::render;
using Images = render::RenderAssets<render::texture::GpuImage>;
using Id = epix::assets::AssetId<epix::image::Image>;
using GlobalTransform = epix::transform::GlobalTransform;
template <typename T> concept ProbeList = requires { typename pbr::RenderViewLightProbes<T>; };
static_assert(pbr::LightProbeComponentImpl<pbr::EnvironmentMapLight>);
static_assert(pbr::LightProbeComponentImpl<pbr::IrradianceVolume>);
static_assert(pbr::GatherableLightProbe<pbr::EnvironmentMapLight>);
static_assert(pbr::GatherableLightProbe<pbr::IrradianceVolume>);
static_assert(pbr::GatherableLightProbe<probe_contracts::Custom>);
static_assert(pbr::LightProbeComponentImpl<probe_contracts::NoFactory>);
static_assert(!pbr::GatherableLightProbe<probe_contracts::NoFactory>);
static_assert(!pbr::LightProbeComponentImpl<probe_contracts::BadResult>);
static_assert(!pbr::GatherableLightProbe<probe_contracts::BadResult>);
static_assert(!pbr::LightProbeComponentImpl<int>);
static_assert(!pbr::GatherableLightProbe<int>);
static_assert(!ProbeList<int>);
static_assert(!ProbeList<probe_contracts::BadResult>);
static_assert(render::ExtractInstanceImpl<pbr::EnvironmentMapIds>);

Id image_id(unsigned value) {
    return Id{uuids::uuid::from_string(std::format("00000000-0000-0000-0000-{:012x}", value)).value()};
}
pbr::EnvironmentMapLight environment(unsigned diffuse = 1, unsigned specular = 2) {
    return {.diffuse_map = image_id(diffuse), .specular_map = image_id(specular), .intensity = 4.0f};
}
pbr::IrradianceVolume irradiance(unsigned value = 3) {
    return {.voxels = image_id(value), .intensity = 5.0f};
}
void add_image(Images& images, unsigned value, unsigned mips = 1) {
    images.insert(image_id(value), render::texture::GpuImage{.mip_level_count = mips});
}
GlobalTransform translation(float x, float y = 0, float z = 0) {
    return {.matrix = glm::translate(glm::mat4(1.0f), glm::vec3(x,y,z))};
}
template <typename Function>
void run(Function function, ecs::World& world) {
    auto system = ecs::make_system_unique(function);
    system->initialize(world);
    ASSERT_TRUE(system->run({}, world).has_value());
    system->apply_deferred(world);
}
TEST(LightProbeGather, EnvironmentIdentityKeepsBothFullAssetIds) {
    const pbr::EnvironmentMapIds a{image_id(1),image_id(2)}, b{image_id(1),image_id(3)}, c{image_id(3),image_id(2)};
    pbr::RenderViewLightProbes<pbr::EnvironmentMapLight> list;
    EXPECT_EQ(list.get_or_insert_cubemap(a),0u);
    EXPECT_EQ(list.get_or_insert_cubemap(b),1u);
    EXPECT_EQ(list.get_or_insert_cubemap(c),2u);
    EXPECT_EQ(list.get_or_insert_cubemap(a),0u);
    EXPECT_EQ(list.binding_index_to_textures.size(),3u);EXPECT_EQ(list.len(),0u);
    EXPECT_EQ(std::hash<pbr::EnvironmentMapIds>{}(a),std::hash<pbr::EnvironmentMapIds>{}(a));
}
TEST(LightProbeGather, EnvironmentRequiresBothReadyImages) {
    Images images;
    EXPECT_FALSE(pbr::LightProbeComponent<pbr::EnvironmentMapLight>::id(environment(),images));
    add_image(images,1);
    EXPECT_FALSE(pbr::LightProbeComponent<pbr::EnvironmentMapLight>::id(environment(),images));
    add_image(images,2);
    EXPECT_TRUE(pbr::LightProbeComponent<pbr::EnvironmentMapLight>::id(environment(),images));
    images.remove(image_id(1));
    EXPECT_FALSE(pbr::LightProbeComponent<pbr::EnvironmentMapLight>::id(environment(),images));
}
TEST(LightProbeGather, IrradianceRequiresItsReadyImage) {
    Images images;
    EXPECT_FALSE(pbr::LightProbeComponent<pbr::IrradianceVolume>::id(irradiance(),images));
    add_image(images,3);
    EXPECT_EQ(pbr::LightProbeComponent<pbr::IrradianceVolume>::id(irradiance(),images),image_id(3));
}
TEST(LightProbeGather, ViewEnvironmentReservesItsTextureFirst) {
    Images images; add_image(images,1);add_image(images,2,5);
    auto light=environment();light.intensity=2.5f;light.affects_lightmapped_mesh_diffuse=false;
    const auto list=pbr::LightProbeComponent<pbr::EnvironmentMapLight>::create_render_view_light_probes(&light,images);
    EXPECT_EQ(list.len(),0u);EXPECT_FALSE(list.is_empty());EXPECT_TRUE(list.render_light_probes.empty());
    EXPECT_EQ(list.binding_index_to_textures[0],(pbr::EnvironmentMapIds{image_id(1),image_id(2)}));
    EXPECT_EQ(list.view_light_probe_info->cubemap_index,0);
    EXPECT_EQ(list.view_light_probe_info->smallest_specular_mip_level,4u);
    EXPECT_FLOAT_EQ(list.view_light_probe_info->intensity,2.5f);
    EXPECT_FALSE(list.view_light_probe_info->affects_lightmapped_mesh_diffuse);
}
TEST(LightProbeGather, MissingViewImageKeepsDefaultMetadata) {
    Images images;add_image(images,1);
    auto light=environment();
    const auto list=pbr::LightProbeComponent<pbr::EnvironmentMapLight>::create_render_view_light_probes(&light,images);
    EXPECT_TRUE(list.is_empty());EXPECT_FALSE(list.view_light_probe_info);
    EXPECT_TRUE(list.binding_index_to_textures.empty());
}
TEST(LightProbeGather, ViewIrradianceIsNotAViewEnvironment) {
    Images images;add_image(images,3);auto light=irradiance();
    EXPECT_TRUE(pbr::LightProbeComponent<pbr::IrradianceVolume>::create_render_view_light_probes(&light,images).is_empty());
}
TEST(LightProbeGather, AffineRecordPreservesInverseRowsAndFlags) {
    Images images;add_image(images,3);auto light=irradiance();light.affects_lightmapped_meshes=false;
    auto transform=translation(1,2,3);
    transform.matrix=glm::rotate(transform.matrix,0.7f,glm::normalize(glm::vec3(1,2,3)));
    transform.matrix=glm::scale(transform.matrix,glm::vec3(2,3,4));
    const auto info=pbr::LightProbeInfo<pbr::IrradianceVolume>::from(ecs::Entity{1},transform,light,images);
    ASSERT_TRUE(info);const auto expected=glm::transpose(glm::inverse(transform.matrix));
    EXPECT_EQ(info->world_from_light,transform.matrix);
    for(unsigned i=0;i<3;++i) EXPECT_EQ(info->light_from_world[i],expected[i]);
    EXPECT_FLOAT_EQ(info->intensity,5.0f);EXPECT_FALSE(info->affects_lightmapped_mesh_diffuse);
    EXPECT_EQ(info->asset_id,image_id(3));
}
TEST(LightProbeGather, DuplicateTexturesKeepDistinctProbeRecordsAndCounts) {
    Images images;add_image(images,3);
    auto a=pbr::LightProbeInfo<pbr::IrradianceVolume>::from(ecs::Entity{2},translation(1),irradiance(),images).value();
    auto b=a;b.main_entity=render::sync_world::MainEntity{ecs::Entity{99}};b.intensity=7.0f;b.world_from_light=translation(2).matrix;
    const std::vector probes{a,b};pbr::RenderViewLightProbes<pbr::IrradianceVolume> list;
    list.maybe_gather_light_probes(probes);
    EXPECT_EQ(list.len(),2u);EXPECT_EQ(list.binding_index_to_textures.size(),1u);ASSERT_EQ(list.render_light_probes.size(),2u);
    EXPECT_EQ(list.render_light_probes[0].texture_index,0);EXPECT_EQ(list.render_light_probes[1].texture_index,0);
    pbr::LightProbesUniform uniform{};
    list.add_to_uniform(uniform.irradiance_volumes,uniform.irradiance_volume_count);
    EXPECT_EQ(uniform.irradiance_volume_count,2);EXPECT_EQ(uniform.reflection_probe_count,0);
    EXPECT_FLOAT_EQ(uniform.irradiance_volumes[1].intensity,7.0f);
    EXPECT_EQ(uniform.view_cubemap_index,-1);
}
TEST(LightProbeGather, GatherCapsTheProbeListBeforeAssigningTextureSlots) {
    Images images;std::vector<pbr::LightProbeInfo<pbr::IrradianceVolume>> probes;
    for(unsigned i=1;i<=12;++i){add_image(images,i);probes.push_back(pbr::LightProbeInfo<pbr::IrradianceVolume>::from(ecs::Entity{i},translation(float(i)),irradiance(i),images).value());}
    pbr::RenderViewLightProbes<pbr::IrradianceVolume> list;list.maybe_gather_light_probes(probes);
    EXPECT_EQ(list.len(),8u);ASSERT_EQ(list.render_light_probes.size(),8u);
    EXPECT_EQ(list.binding_index_to_textures.back(),image_id(8));
}
TEST(LightProbeGather, ViewOnlyEnvironmentHasNoReflectionProbeCount) {
    Images images;add_image(images,1);add_image(images,2,4);auto light=environment();
    const auto list=pbr::LightProbeComponent<pbr::EnvironmentMapLight>::create_render_view_light_probes(&light,images);
    EXPECT_TRUE(list.render_light_probes.empty());ASSERT_TRUE(list.view_light_probe_info);
    EXPECT_EQ(list.view_light_probe_info->cubemap_index,0);
    EXPECT_EQ(list.view_light_probe_info->smallest_specular_mip_level,3u);
    EXPECT_FLOAT_EQ(list.view_light_probe_info->intensity,4.0f);
}
TEST(LightProbeGather, ViewEnvironmentLeavesSevenAdditionalDistinctTexturePairs) {
    Images images;
    for (unsigned id=1;id<=18;++id) add_image(images,id);
    auto view=environment();
    auto list=pbr::LightProbeComponent<pbr::EnvironmentMapLight>::create_render_view_light_probes(&view,images);
    std::vector<pbr::LightProbeInfo<pbr::EnvironmentMapLight>> probes;
    for (unsigned i=0;i<8;++i) probes.push_back(pbr::LightProbeInfo<pbr::EnvironmentMapLight>::from(
        ecs::Entity{i+10},translation(float(i)),environment(3+2*i,4+2*i),images).value());
    list.maybe_gather_light_probes(probes);
    EXPECT_EQ(list.binding_index_to_textures.size(),8u);ASSERT_EQ(list.len(),7u);
    for (const auto& probe:list.render_light_probes) EXPECT_LT(probe.texture_index,8);
    EXPECT_FALSE(list.main_entity_to_render_light_probe_index.contains(render::sync_world::MainEntity{ecs::Entity{17}}));
    pbr::LightProbesUniform uniform{};list.add_to_uniform(uniform.reflection_probes,uniform.reflection_probe_count);
    EXPECT_EQ(uniform.reflection_probe_count,7);
}
TEST(LightProbeGather, SharedPairsStillServeEightLocalProbeRecordsWithAViewEnvironment) {
    Images images;add_image(images,1);add_image(images,2);add_image(images,3);add_image(images,4);
    auto view=environment();auto list=pbr::LightProbeComponent<pbr::EnvironmentMapLight>::create_render_view_light_probes(&view,images);
    std::vector<pbr::LightProbeInfo<pbr::EnvironmentMapLight>> probes;
    for(unsigned i=0;i<8;++i) probes.push_back(pbr::LightProbeInfo<pbr::EnvironmentMapLight>::from(
        ecs::Entity{i+10},translation(float(i)),environment(3,4),images).value());
    list.maybe_gather_light_probes(probes);
    ASSERT_EQ(list.len(),8u);EXPECT_EQ(list.binding_index_to_textures.size(),2u);
    for(unsigned i=0;i<8;++i) {
        EXPECT_EQ(list.render_light_probes[i].texture_index,1);
        EXPECT_EQ(list.main_entity_to_render_light_probe_index.at(render::sync_world::MainEntity{ecs::Entity{i+10}}),i);
    }
}
TEST(LightProbeGather, ASharedPairIsAcceptedAfterTheTextureCapacityIsReached) {
    Images images;for(unsigned i=1;i<=16;++i) add_image(images,i);
    auto view=environment();auto list=pbr::LightProbeComponent<pbr::EnvironmentMapLight>::create_render_view_light_probes(&view,images);
    std::vector<pbr::LightProbeInfo<pbr::EnvironmentMapLight>> probes;
    for(unsigned i=0;i<7;++i) probes.push_back(pbr::LightProbeInfo<pbr::EnvironmentMapLight>::from(
        ecs::Entity{i+10},translation(float(i)),environment(3+2*i,4+2*i),images).value());
    probes.push_back(pbr::LightProbeInfo<pbr::EnvironmentMapLight>::from(
        ecs::Entity{30},translation(8),environment(3,4),images).value());
    list.maybe_gather_light_probes(probes);
    ASSERT_EQ(list.len(),8u);EXPECT_EQ(list.binding_index_to_textures.size(),8u);
    EXPECT_EQ(list.render_light_probes.back().texture_index,1);
    EXPECT_EQ(list.main_entity_to_render_light_probe_index.at(render::sync_world::MainEntity{ecs::Entity{30}}),7u);
}
TEST(LightProbeGather, EmptyListsPreserveDefaultUniform) {
    const pbr::LightProbesUniform uniform{};
    EXPECT_EQ(uniform.reflection_probe_count,0);EXPECT_EQ(uniform.irradiance_volume_count,0);
    EXPECT_EQ(uniform.view_cubemap_index,-1);EXPECT_FLOAT_EQ(uniform.intensity_for_view,1.0f);
    EXPECT_EQ(uniform.view_environment_map_affects_lightmapped_mesh_diffuse,1u);
}
TEST(LightProbeGather, OverfilledExternalRecordCannotOverflowTheUniform) {
    pbr::RenderViewLightProbes<pbr::IrradianceVolume> list;list.render_light_probes.resize(9);
    pbr::LightProbesUniform uniform{};
    EXPECT_THROW(list.add_to_uniform(uniform.irradiance_volumes,uniform.irradiance_volume_count),std::out_of_range);
}
TEST(LightProbeGather, UniformCopiesBothListsAndLeavesUnusedRecordsAndPaddingZero) {
    Images images;add_image(images,1);add_image(images,2);add_image(images,3);
    auto light=environment();auto env=pbr::LightProbeComponent<pbr::EnvironmentMapLight>::create_render_view_light_probes(&light,images);
    const std::array env_probes{pbr::LightProbeInfo<pbr::EnvironmentMapLight>::from(ecs::Entity{4},translation(1),light,images).value()};
    env.maybe_gather_light_probes(env_probes);
    pbr::RenderViewLightProbes<pbr::IrradianceVolume> volume;
    const std::array volume_probes{pbr::LightProbeInfo<pbr::IrradianceVolume>::from(ecs::Entity{5},translation(2),irradiance(),images).value()};
    volume.maybe_gather_light_probes(volume_probes);
    pbr::LightProbesUniform value{};
    env.add_to_uniform(value.reflection_probes,value.reflection_probe_count);
    volume.add_to_uniform(value.irradiance_volumes,value.irradiance_volume_count);
    EXPECT_EQ(value.reflection_probe_count,1);EXPECT_EQ(value.irradiance_volume_count,1);
    EXPECT_EQ(value.reflection_probes[0].texture_index,0);EXPECT_EQ(value.irradiance_volumes[0].texture_index,0);
    EXPECT_EQ(value.reflection_probes[0].light_from_world_transposed[0].w,-1.0f);
    EXPECT_EQ(value.irradiance_volumes[0].light_from_world_transposed[0].w,-2.0f);
    for(unsigned i=1;i<pbr::MAX_VIEW_LIGHT_PROBES;++i) {
        EXPECT_EQ(value.reflection_probes[i].intensity,0.0f);EXPECT_EQ(value.irradiance_volumes[i].intensity,0.0f);
    }
    EXPECT_EQ(sizeof(value),1056u);
}
}  // namespace
