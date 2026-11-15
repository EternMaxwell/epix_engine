#include <gtest/gtest.h>

#include <epix/pbr/clustered_decal.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace {
using epix::pbr::RenderClusteredDecal;
using Encoding = epix::render::render_resource::ShaderTypeInfo<RenderClusteredDecal>;
}  // namespace

TEST(ClusteredDecalDefault, DefaultUsesIdentityMatrix) {
    const RenderClusteredDecal value{};
    EXPECT_EQ(value.local_from_world, glm::mat4(1.0f));
    EXPECT_EQ(value.image_indices, (std::array<std::int32_t, 4>{}));
    EXPECT_EQ(value.tag, 0u);
    EXPECT_EQ(value.pad_a, 0u);
    EXPECT_EQ(value.pad_b, 0u);
    EXPECT_EQ(value.pad_c, 0u);
}

TEST(ClusteredDecalDefault, PartialAggregateKeepsIdentityMatrix) {
    const RenderClusteredDecal value{.tag = 37};
    EXPECT_EQ(value.local_from_world, glm::mat4(1.0f));
    EXPECT_EQ(value.tag, 37u);
    EXPECT_EQ(value.image_indices, (std::array<std::int32_t, 4>{}));
}

TEST(ClusteredDecalDefault, DefaultArrayPreservesWorldPositions) {
    const std::array<RenderClusteredDecal, 3> values{};
    const glm::vec4 world{2.0f, -3.0f, 5.0f, 1.0f};
    for (const auto& value : values) EXPECT_EQ(value.local_from_world * world, world);
}

TEST(ClusteredDecalDefault, EncodedDefaultHasIdentityAndZeroScalars) {
    std::array<std::uint8_t, 96> bytes{};
    Encoding::write_into(RenderClusteredDecal{}, bytes);
    std::array<float, 24> words{};
    std::memcpy(words.data(), bytes.data(), bytes.size());
    for (std::size_t index = 0; index < words.size(); ++index) {
        SCOPED_TRACE(index);
        EXPECT_EQ(words[index], index < 16 && index % 5 == 0 ? 1.0f : 0.0f);
    }
}

TEST(ClusteredDecalDefault, ExplicitZeroMatrixDoesNotBecomeDefaultIdentity) {
    const RenderClusteredDecal zero{.local_from_world = glm::mat4(0.0f)};
    EXPECT_EQ(zero.local_from_world, glm::mat4(0.0f));
    std::array<std::uint8_t, 96> bytes{};
    Encoding::write_into(zero, bytes);
    EXPECT_EQ(bytes, (std::array<std::uint8_t, 96>{}));
}

TEST(ClusteredDecalDefault, ExplicitValuesRoundTripWithoutLayoutChange) {
    static_assert(std::is_aggregate_v<RenderClusteredDecal>);
    static_assert(std::is_standard_layout_v<RenderClusteredDecal>);
    static_assert(std::is_trivially_copyable_v<RenderClusteredDecal>);
    EXPECT_EQ(Encoding::shader_size, 96u);
    EXPECT_EQ(offsetof(RenderClusteredDecal, image_indices), 64u);
    EXPECT_EQ(offsetof(RenderClusteredDecal, tag), 80u);
    EXPECT_EQ(offsetof(RenderClusteredDecal, pad_c), 92u);
    RenderClusteredDecal value{.local_from_world = glm::mat4(2.0f),
                             .image_indices = {-1, 4, 8, 2}, .tag = 37};
    value.pad_a = 1;
    value.pad_b = 2;
    value.pad_c = 3;
    std::array<std::uint8_t, 96> bytes{};
    Encoding::write_into(value, bytes);
    const auto decoded = Encoding::read_from(bytes);
    ASSERT_TRUE(decoded);
    EXPECT_EQ(std::memcmp(&value, &*decoded, sizeof(value)), 0);
}
