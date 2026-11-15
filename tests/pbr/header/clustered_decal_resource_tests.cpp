#include <gtest/gtest.h>
#include <epix/pbr/clustered_decal_resources.hpp>
#include "../../render/header/shared_shader_libraries_fixture.hpp"
#include <format>
#include <limits>
#include <type_traits>

namespace {
namespace pbr = epix::pbr;
namespace ecs = epix::ecs;
namespace render = epix::render;
using Id = epix::assets::AssetId<epix::image::Image>;
using Images = std::array<std::optional<Id>, 4>;
static_assert(std::default_initializable<pbr::RenderClusteredDecals>);
static_assert(std::copyable<pbr::RenderClusteredDecals>);
static_assert(std::same_as<decltype(std::declval<const pbr::RenderClusteredDecals&>().get(ecs::Entity{})),
                           std::optional<std::size_t>>);

Id image_id(unsigned value) {
    return Id{uuids::uuid::from_string(std::format("00000000-0000-0000-0000-{:012x}", value)).value()};
}
TEST(ClusteredDecalResource, DefaultHasNoEntityRecords) {
    const pbr::RenderClusteredDecals records;
    EXPECT_FALSE(records.get(ecs::Entity::PLACEHOLDER));
    EXPECT_FALSE(records.get(ecs::Entity::from_index(0)));
}
TEST(ClusteredDecalResource, MissingTexturesStillAllocateDistinctRecords) {
    pbr::RenderClusteredDecals records;
    for (unsigned i = 0; i < 17; ++i) {
        const auto entity = ecs::Entity::from_index(i);
        records.insert_decal(entity, {}, glm::mat4(1), i);
        EXPECT_EQ(records.get(entity), i);
    }
    EXPECT_FALSE(records.get(ecs::Entity::from_index(17)));
}
TEST(ClusteredDecalResource, RepeatedEntityAppendsRatherThanReplacingOldRecord) {
    pbr::RenderClusteredDecals records;
    const auto a = ecs::Entity::from_index(3), b = ecs::Entity::from_index(4);
    records.insert_decal(a, {}, glm::mat4(1), 1);
    records.insert_decal(b, {}, glm::mat4(1), 2);
    records.insert_decal(a, {}, glm::mat4(1), 3);
    EXPECT_EQ(records.get(a), 2u); EXPECT_EQ(records.get(b), 1u);
}
TEST(ClusteredDecalResource, FullEntityGenerationParticipatesInIdentity) {
    pbr::RenderClusteredDecals records;
    const auto a = ecs::Entity::from_parts(7, 1), b = ecs::Entity::from_parts(7, 2);
    records.insert_decal(a, {}, glm::mat4(1), 1);
    records.insert_decal(b, {}, glm::mat4(1), 2);
    EXPECT_EQ(records.get(a), 0u); EXPECT_EQ(records.get(b), 1u);
    EXPECT_FALSE(records.get(ecs::Entity::from_parts(7, 3)));
}
TEST(ClusteredDecalResource, CopyOwnsIndependentTables) {
    pbr::RenderClusteredDecals original;
    const auto entity = ecs::Entity::from_index(9);
    original.insert_decal(entity, {image_id(1), {}, {}, {}}, glm::mat4(1), 1);
    auto copy = original;
    copy.insert_decal(entity, {image_id(2), {}, {}, {}}, glm::mat4(1), 2);
    EXPECT_EQ(original.get(entity), 0u); EXPECT_EQ(copy.get(entity), 1u);
    auto moved = std::move(copy);
    EXPECT_EQ(moved.get(entity), 1u);
}

class ClusteredDecalUpload : public shared_shader_test::Graphics,
                             public testing::WithParamInterface<render::Backends> {
   protected:
    ecs::World world{3};
    void SetUp() override {
        initialize(GetParam()); ASSERT_TRUE(device);
        world.insert_resource(device); world.insert_resource(queue);
        world.init_resource<pbr::RenderClusteredDecals>(); world.init_resource<pbr::DecalsBuffer>();
    }
    void upload() {
        auto system = ecs::make_system_unique(pbr::upload_decals);
        system->initialize(world); ASSERT_TRUE(system->run({}, world));
    }
    void check_draw() {
        const auto& buffer = world.resource<pbr::DecalsBuffer>();
        ASSERT_NE(buffer.buffer(), nullptr); ASSERT_FALSE(buffer.is_empty());
        EXPECT_EQ(buffer.buffer()->getUsage(), wgpu::BufferUsage::eStorage | wgpu::BufferUsage::eCopyDst);
        EXPECT_GE(buffer.buffer()->getSize(), buffer.len() * sizeof(pbr::RenderClusteredDecal));
        const auto layout = render::BindGroupLayoutDescriptor::create("clustered decal records", {
            wgpu::BindGroupLayoutEntry{}.setBinding(0).setVisibility(wgpu::ShaderStage::eFragment)
                .setBuffer(wgpu::BufferBindingLayout{}.setType(wgpu::BufferBindingType::eReadOnlyStorage)
                    .setMinBindingSize(sizeof(pbr::RenderClusteredDecal)))});
        const auto native = app.resource<render::PipelineServer>().get_bind_group_layout(layout);
        const std::array entries{wgpu::BindGroupEntry{}.setBinding(0).setBuffer(*buffer.buffer())
            .setSize(buffer.len() * sizeof(pbr::RenderClusteredDecal))};
        const std::array groups{device.createBindGroup(wgpu::BindGroupDescriptor{}.setLayout(native).setEntries(entries))};
        draw(epix::shader::Shader::from_wgsl(R"wgsl(
struct Record {
    local_from_world: mat4x4<f32>, image_indices: vec4<i32>, tag: u32,
    pad_a: u32, pad_b: u32, pad_c: u32,
};
@group(0) @binding(0) var<storage, read> records: array<Record>;
@vertex fn vertex(@builtin(vertex_index) id: u32) -> @builtin(position) vec4<f32> {
    return vec4(select(-1.0, 3.0, id == 1u), select(-1.0, 3.0, id == 2u), 0.0, 1.0);
}
@fragment fn fragment(@builtin(position) p: vec4<f32>) -> @location(0) vec4<f32> {
    let index = u32(p.y); let field = u32(p.x);
    if (field < 4u) { return records[index].local_from_world[field]; }
    if (field == 4u) { return vec4<f32>(records[index].image_indices); }
    return vec4<f32>(f32(records[index].tag), f32(records[index].pad_a),
                     f32(records[index].pad_b), f32(records[index].pad_c));
}
)wgsl", "clustered_decal/upload.wgsl"), {layout}, groups, 6, static_cast<std::uint32_t>(buffer.len()));
        ASSERT_EQ(pixels.size(), buffer.len() * 6);
        for (std::size_t row = 0; row < buffer.len(); ++row) {
            const auto& record = *buffer.get(static_cast<std::uint32_t>(row));
            for (unsigned column = 0; column < 4; ++column)
                for (unsigned channel = 0; channel < 4; ++channel)
                    EXPECT_EQ(pixels[row * 6 + column][channel], record.local_from_world[column][channel]);
            for (unsigned channel = 0; channel < 4; ++channel)
                EXPECT_EQ(pixels[row * 6 + 4][channel], float(record.image_indices[channel]));
            EXPECT_EQ(pixels[row * 6 + 5], (std::array{float(record.tag), 0.0f, 0.0f, 0.0f}));
        }
    }
};

TEST_P(ClusteredDecalUpload, EmptyResourceUploadsIdentityFallbackAndReusesAllocation) {
    EXPECT_TRUE(world.resource<pbr::DecalsBuffer>().is_empty());
    EXPECT_EQ(world.resource<pbr::DecalsBuffer>().buffer(), nullptr);
    upload();
    const auto& buffer = world.resource<pbr::DecalsBuffer>();
    ASSERT_EQ(buffer.len(), 1u); const auto first = *buffer.buffer();
    EXPECT_EQ(buffer.get(0)->local_from_world, glm::mat4(1));
    EXPECT_EQ(buffer.get(0)->image_indices, (std::array<std::int32_t, 4>{}));
    EXPECT_EQ(buffer.get(0)->tag, 0u); check_draw();
    upload(); EXPECT_EQ(*buffer.buffer(), first); EXPECT_EQ(buffer.len(), 1u); check_draw();
}
TEST_P(ClusteredDecalUpload, DeduplicatesImageIdentitiesAcrossSlotsAndRecords) {
    auto& records = world.resource_mut<pbr::RenderClusteredDecals>();
    const auto a = image_id(1), b = image_id(2), c = image_id(3);
    records.insert_decal(ecs::Entity::from_index(0), {a, {}, a, b}, glm::mat4(1), 123);
    records.insert_decal(ecs::Entity::from_index(1), {b, c, {}, a}, glm::mat4(2), 456);
    records.insert_decal(ecs::Entity::from_index(2), {}, glm::mat4(3), 789);
    upload(); const auto& buffer = world.resource<pbr::DecalsBuffer>();
    ASSERT_EQ(buffer.len(), 3u);
    EXPECT_EQ(buffer.get(0)->image_indices, (std::array<std::int32_t, 4>{0, -1, 0, 1}));
    EXPECT_EQ(buffer.get(1)->image_indices, (std::array<std::int32_t, 4>{1, 2, -1, 0}));
    EXPECT_EQ(buffer.get(2)->image_indices, (std::array<std::int32_t, 4>{-1, -1, -1, -1}));
    check_draw();
}
TEST_P(ClusteredDecalUpload, UploadPreservesOrderMatricesTagsPaddingAndReplacement) {
    auto& records = world.resource_mut<pbr::RenderClusteredDecals>();
    for (unsigned i = 0; i < 33; ++i) {
        glm::mat4 matrix;
        for (unsigned column = 0; column < 4; ++column)
            for (unsigned row = 0; row < 4; ++row) matrix[column][row] = float(i * 16 + column * 4 + row) / 8.0f;
        records.insert_decal(ecs::Entity::from_parts(i % 11, i / 11),
            {image_id(i % 5), {}, image_id(i % 5), {}}, matrix, i == 32 ? UINT32_MAX : i);
    }
    upload(); const auto& buffer = world.resource<pbr::DecalsBuffer>();
    ASSERT_EQ(buffer.len(), 33u); EXPECT_EQ(buffer.get(32)->tag, UINT32_MAX);
    for (unsigned i = 0; i < 33; ++i) {
        EXPECT_EQ(records.get(ecs::Entity::from_parts(i % 11, i / 11)), i);
        EXPECT_EQ(buffer.get(i)->image_indices, (std::array<std::int32_t, 4>{std::int32_t(i % 5), -1, std::int32_t(i % 5), -1}));
        EXPECT_EQ(buffer.get(i)->pad_a | buffer.get(i)->pad_b | buffer.get(i)->pad_c, 0u);
    }
    check_draw(); const auto allocation = *buffer.buffer();
    records = pbr::RenderClusteredDecals{};
    upload(); ASSERT_EQ(buffer.len(), 1u); EXPECT_EQ(*buffer.buffer(), allocation);
    EXPECT_EQ(buffer.get(0)->local_from_world, glm::mat4(1)); EXPECT_EQ(buffer.get(0)->tag, 0u);
    check_draw();
}
INSTANTIATE_TEST_SUITE_P(Native, ClusteredDecalUpload,
    testing::Values(render::Backends::Dx12, render::Backends::Vulkan));
}  // namespace
