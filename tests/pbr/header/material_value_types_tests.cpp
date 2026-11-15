#include <epix/pbr/parallax.hpp>
#include <epix/pbr/standard_material_key.hpp>
#include <gtest/gtest.h>

#include <array>
#include <bit>
#include <cstdint>
#include <limits>
#include <unordered_set>

namespace {
namespace pbr = epix::pbr;
using Key = pbr::StandardMaterialKey;
using Method = pbr::ParallaxMappingMethod;

TEST(MaterialValueTypes, EveryNamedKeyFlagMatchesThePinnedBitPosition) {
    const std::array flags{
        Key::CULL_FRONT, Key::CULL_BACK, Key::NORMAL_MAP, Key::RELIEF_MAPPING,
        Key::DIFFUSE_TRANSMISSION, Key::SPECULAR_TRANSMISSION, Key::CLEARCOAT,
        Key::CLEARCOAT_NORMAL_MAP, Key::ANISOTROPY, Key::BASE_COLOR_UV, Key::EMISSIVE_UV,
        Key::METALLIC_ROUGHNESS_UV, Key::OCCLUSION_UV, Key::SPECULAR_TRANSMISSION_UV,
        Key::THICKNESS_UV, Key::DIFFUSE_TRANSMISSION_UV, Key::NORMAL_MAP_UV, Key::ANISOTROPY_UV,
        Key::CLEARCOAT_UV, Key::CLEARCOAT_ROUGHNESS_UV, Key::CLEARCOAT_NORMAL_UV,
        Key::SPECULAR_UV, Key::SPECULAR_TINT_UV};
    static_assert(flags.size() == 23);
    for (std::size_t bit = 0; bit < flags.size(); ++bit) {
        EXPECT_EQ(flags[bit].bits(), std::uint64_t{1} << bit) << bit;
    }
    EXPECT_EQ(Key::DEPTH_BIAS.bits(), UINT64_C(0xffffffff00000000));
}

TEST(MaterialValueTypes, BitOperationsRetainUnknownBitsAndNativeEmptySetSemantics) {
    constexpr auto unknown = Key::from_bits_retain(UINT64_C(0x80800000));
    constexpr Key empty;
    static_assert(empty.contains(empty));
    static_assert(!empty.intersects(empty));
    auto key = unknown | Key::NORMAL_MAP;
    key |= Key::CULL_BACK;
    EXPECT_TRUE(key.contains(empty));
    EXPECT_TRUE(key.contains(Key::CULL_BACK | Key::NORMAL_MAP));
    EXPECT_TRUE(key.intersects(Key::NORMAL_MAP | Key::CULL_FRONT));
    EXPECT_FALSE(key.contains(Key::CULL_FRONT | Key::NORMAL_MAP));
    EXPECT_FALSE(key.intersects(empty));
    key.set(Key::CULL_BACK | Key::NORMAL_MAP, false);
    EXPECT_EQ(key, unknown);
    key.set(Key::CULL_FRONT | Key::RELIEF_MAPPING, true);
    EXPECT_EQ((key & unknown).bits(), unknown.bits());
    EXPECT_EQ(key.bits(), unknown.bits() | UINT64_C(9));
}

TEST(MaterialValueTypes, DepthBiasRecoversTheWholeSignedHighWord) {
    constexpr std::array<std::int32_t, 9> values{
        std::numeric_limits<std::int32_t>::min(), -2147483647, -65536, -1, 0, 1, 65536,
        2147483646, std::numeric_limits<std::int32_t>::max()};
    for (const auto value : values) {
        const auto high = std::uint64_t{std::bit_cast<std::uint32_t>(value)} << 32;
        const auto key = Key::from_bits_retain(high | UINT64_C(0x80800005));
        EXPECT_EQ(key.depth_bias(), value);
        EXPECT_EQ((key & Key::DEPTH_BIAS).bits(), high);
        EXPECT_EQ(key.bits() & UINT64_C(0xffffffff), UINT64_C(0x80800005));
    }
}

TEST(MaterialValueTypes, EqualityAndHashIncludeUnknownAndDepthBiasBits) {
    const auto first = Key::from_bits_retain(UINT64_C(0x8000000080800005));
    const auto equal = first | Key{};
    const auto low_changed = Key::from_bits_retain(first.bits() ^ (UINT64_C(1) << 31));
    const auto high_changed = Key::from_bits_retain(first.bits() ^ (UINT64_C(1) << 63));
    EXPECT_EQ(first, equal);
    EXPECT_EQ(std::hash<Key>{}(first), std::hash<Key>{}(equal));
    EXPECT_NE(first, low_changed);
    EXPECT_NE(first, high_changed);
    const std::unordered_set<Key> keys{first, equal, low_changed, high_changed};
    EXPECT_EQ(keys.size(), 3u);
    EXPECT_TRUE(keys.contains(first));
    EXPECT_TRUE(keys.contains(low_changed));
    EXPECT_TRUE(keys.contains(high_changed));
}

TEST(MaterialValueTypes, UvChannelDefaultsToTheFirstAttribute) {
    constexpr pbr::UvChannel channel{};
    static_assert(channel == pbr::UvChannel::Uv0);
    EXPECT_NE(channel, pbr::UvChannel::Uv1);
}

TEST(MaterialValueTypes, ZeroStepReliefIsNotDefaultOcclusion) {
    constexpr Method occlusion;
    constexpr Method relief{Method::Relief{0}};
    static_assert(!occlusion.is_relief() && occlusion.max_steps() == 0);
    static_assert(relief.is_relief() && relief.max_steps() == 0);
    EXPECT_NE(occlusion, relief);
    EXPECT_TRUE(std::holds_alternative<Method::Occlusion>(occlusion.value));
    EXPECT_TRUE(std::holds_alternative<Method::Relief>(relief.value));
}

TEST(MaterialValueTypes, ReliefPreservesTheDefaultAndFullUnsignedStepRange) {
    constexpr auto default_relief = Method::DEFAULT_RELIEF_MAPPING;
    static_assert(default_relief.is_relief() && default_relief.max_steps() == 5);
    EXPECT_EQ(default_relief, (Method{Method::Relief{5}}));
    for (const auto steps : {0u, 1u, 5u, 65536u, std::numeric_limits<std::uint32_t>::max()}) {
        const Method method{Method::Relief{steps}};
        const auto copy = method;
        EXPECT_EQ(copy, method);
        EXPECT_TRUE(copy.is_relief());
        EXPECT_EQ(copy.max_steps(), steps);
        EXPECT_EQ(std::get<Method::Relief>(copy.value).max_steps, steps);
    }
}
}  // namespace
