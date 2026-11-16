#include <gtest/gtest.h>
#include <epix/sprite_render/tilemap_chunk.hpp>
#include <algorithm>
#include <array>
#include <cstring>
#include <limits>

namespace {
using namespace epix;
using Material = sprite_render::TilemapChunkMaterial;

struct ImageCase { glm::uvec2 size; unsigned records; };
class TilemapImageContract : public testing::TestWithParam<ImageCase> {};

TEST_P(TilemapImageContract, LiteralMetadataAndPayloadDoNotDependOnEachOther) {
    const auto [size, count] = GetParam();
    std::vector<sprite_render::PackedTileData> packed;
    for (unsigned n = 0; n < count; ++n)
        packed.emplace_back(sprite_render::TileData::from_tileset_index(static_cast<std::uint16_t>(n + 1)));
    const auto image = sprite_render::make_chunk_tile_data_image(size, packed);
    EXPECT_EQ(image.size(), size); EXPECT_EQ(image.depth_or_layers(), 1u);
    EXPECT_EQ(image.texture_descriptor.dimension, wgpu::TextureDimension::e2D);
    EXPECT_EQ(image.texture_format(), wgpu::TextureFormat::eRGBA16Uint);
    EXPECT_EQ(image.texture_descriptor.usage, wgpu::TextureUsage::eTextureBinding | wgpu::TextureUsage::eCopyDst);
    EXPECT_EQ(image.texture_descriptor.mipLevelCount, 1u);
    EXPECT_EQ(image.texture_descriptor.sampleCount, 1u);
    EXPECT_TRUE(static_cast<std::string_view>(image.texture_descriptor.label).empty());
    EXPECT_TRUE(image.texture_descriptor.viewFormats.empty());
    EXPECT_EQ(image.data_order, image::TextureDataOrder::LayerMajor);
    EXPECT_TRUE(image.has_data());
    EXPECT_TRUE(std::ranges::equal(image.raw_view(), std::as_bytes(std::span{packed})));
    EXPECT_EQ(image.usage(), assets::MAIN_WORLD | assets::RENDER_WORLD);
    EXPECT_FALSE(image.copy_on_resize()); EXPECT_FALSE(image.texture_view_descriptor);
    ASSERT_NE(image.sampler_descriptor(), nullptr);
    EXPECT_EQ(image.sampler_descriptor()->mag_filter, image::ImageFilterMode::Nearest);
    EXPECT_EQ(image.sampler_descriptor()->min_filter, image::ImageFilterMode::Nearest);
}

INSTANTIATE_TEST_SUITE_P(Payloads, TilemapImageContract, testing::Values(
    ImageCase{{2, 2}, 4}, ImageCase{{2, 2}, 0}, ImageCase{{2, 2}, 1},
    ImageCase{{2, 2}, 5}, ImageCase{{0, 0}, 1},
    ImageCase{glm::uvec2{std::numeric_limits<std::uint32_t>::max()}, 1}));

TEST(TilemapLookupContract, WideningPrecedesMultiplicationAndAddition) {
    sprite_render::TilemapChunkTileData data{.tiles = {sprite_render::TileData::from_tileset_index(9)}};
    EXPECT_FALSE(data.tile_data_from_tile_pos({1u << 31, 2}, {0, 2}));
    EXPECT_FALSE(data.tile_data_from_tile_pos({std::numeric_limits<std::uint32_t>::max(), 2}, {1, 1}));
    const auto tile = data.tile_data_from_tile_pos({0, 0}, {0, 0});
    ASSERT_TRUE(tile); EXPECT_EQ(tile->get().tileset_index, 9);
}

TEST(TilemapImageIntegrationContract, RegisteredHookAndUpdateRetainTheLiteralDescriptor) {
    ecs::World world{2};
    world.init_resource<sprite_render::TilemapChunkMeshCache>();
    world.init_resource<assets::Assets<mesh::Mesh>>();
    world.init_resource<assets::Assets<image::Image>>();
    world.init_resource<assets::Assets<Material>>();
    const auto entity = world.spawn(sprite_render::TilemapChunk{.chunk_size = {1, 1}, .tile_display_size = {8, 8}},
        sprite_render::TilemapChunkTileData{.tiles = {sprite_render::TileData::from_tileset_index(2)}}).id();
    const auto material = world.entity(entity).get<sprite_render::MeshMaterial2d<Material>>();
    ASSERT_TRUE(material);
    const auto material_asset = world.resource<assets::Assets<Material>>().get(material->get().id());
    ASSERT_TRUE(material_asset);
    const auto image_id = material_asset->get().tile_data.id();
    const auto& images = world.resource<assets::Assets<image::Image>>();
    const auto before = images.get(image_id); ASSERT_TRUE(before);
    EXPECT_EQ(before->get().texture_descriptor.usage, wgpu::TextureUsage::eTextureBinding | wgpu::TextureUsage::eCopyDst);
    world.entity_mut(entity).get_mut<sprite_render::TilemapChunkTileData>()->get_mut().tiles[0] =
        sprite_render::TileData::from_tileset_index(7);
    auto update = ecs::make_system_unique(sprite_render::update_tilemap_chunk_indices); update->initialize(world);
    ASSERT_TRUE(update->run({}, world));
    const auto after = images.get(image_id); ASSERT_TRUE(after);
    EXPECT_EQ(after->get().texture_descriptor.usage, wgpu::TextureUsage::eTextureBinding | wgpu::TextureUsage::eCopyDst);
    ASSERT_EQ(after->get().raw_view().size(), sizeof(sprite_render::PackedTileData));
    sprite_render::PackedTileData packed;
    std::memcpy(&packed, after->get().raw_view().data(), sizeof(packed));
    EXPECT_EQ(packed.tileset_index, 7);
}

}  // namespace
