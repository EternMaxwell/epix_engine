#include <gtest/gtest.h>

#include <array>
#include <bit>
#include <cstring>
#include <epix/pbr/standard_material_uniform.hpp>

#include "standard_material_uniform_fixture.hpp"

namespace {
using namespace standard_material_test;

TEST(StandardMaterialUniform, EncodingMatchesNativeEncaseIncludingMatrixColumnsAndPadding) {
    static_assert(Info::shader_size == 192);
    std::array<std::uint8_t, 196> encoded;
    encoded.fill(0xa5);
    Info::write_into(fixture(), encoded);
    for (std::size_t index = 0; index < native_words.size(); ++index) {
        std::uint32_t word;
        std::memcpy(&word, encoded.data() + index * 4, 4);
        EXPECT_EQ(word, native_words[index]) << "word " << index;
    }
    for (std::size_t i = 192; i < encoded.size(); ++i) EXPECT_EQ(encoded[i], 0xa5u);
}

TEST(StandardMaterialUniform, NativeRecordDecodesAndReencodesWithoutHostLayoutAssumptions) {
    std::array<std::uint8_t, 192> native;
    std::memcpy(native.data(), native_words.data(), native.size());
    auto decoded = Info::read_from(native);
    ASSERT_TRUE(decoded);
    EXPECT_EQ(decoded->uv_transform, fixture().uv_transform);
    EXPECT_EQ(decoded->reflectance, glm::vec3(22, 23, 24));
    EXPECT_EQ(decoded->anisotropy_rotation, glm::vec2(35, 36));
    EXPECT_EQ(decoded->flags, 0x12345678u);
    EXPECT_EQ(decoded->max_relief_mapping_search_steps, 0x87654321u);
    EXPECT_EQ(decoded->deferred_lighting_pass_id, 0x10203040u);
    std::array<std::uint8_t, 192> reencoded;
    Info::write_into(*decoded, reencoded);
    EXPECT_EQ(native, reencoded);
}

TEST(StandardMaterialUniform, ArraysUseTheNativeRecordStride) {
    std::array<Uniform, 2> values{fixture(), fixture()};
    values[1].base_color.x = 99;
    auto encoded           = rr::encode_shader_values<Uniform>(values);
    ASSERT_EQ(encoded.size(), 384u);
    auto second = Info::read_from(std::span<const std::uint8_t>{encoded}.subspan(192));
    ASSERT_TRUE(second);
    EXPECT_EQ(second->base_color.x, 99);
    EXPECT_EQ(second->uv_transform, fixture().uv_transform);
    EXPECT_EQ(second->roughness, 25);
}

TEST(StandardMaterialUniform, DefaultIsZeroWithTheNativeDefaultIdentityMatrix) {
    const Uniform value;
    EXPECT_EQ(value.base_color, glm::vec4{0});
    EXPECT_EQ(value.uv_transform, glm::mat3{1});
    EXPECT_EQ(value.reflectance, glm::vec3{0});
    EXPECT_EQ(value.alpha_cutoff, 0);
    EXPECT_EQ(value.deferred_lighting_pass_id, 0u);
}

TEST(StandardMaterialUniform, ShortBuffersAreRejectedBeforeWriting) {
    std::array<std::uint8_t, 191> bytes;
    bytes.fill(0xa5);
    EXPECT_THROW(Info::write_into(fixture(), bytes), std::out_of_range);
    EXPECT_EQ(bytes[0], 0xa5u);
    EXPECT_FALSE(Info::read_from(bytes));
}
}  // namespace
