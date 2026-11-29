#include <gtest/gtest.h>

// Include the standalone key header, not the mesh umbrella.
#include <array>
#include <cstdlib>
#include <epix/mesh/base_mesh_pipeline.hpp>
#include <list>
#include <print>
#include <ranges>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace {
using Key            = epix::mesh::BaseMeshPipelineKey;
constexpr auto morph = std::uint64_t{1} << 63;
template <typename T>
concept KeyRange = requires(T&& values, Key& key) {
    { Key::from_iter(std::forward<T>(values)) } -> std::same_as<Key>;
    { key.extend(std::forward<T>(values)) } -> std::same_as<void>;
};
static_assert(KeyRange<std::array<Key, 0>>);
static_assert(KeyRange<const std::vector<Key>&>);
static_assert(KeyRange<std::list<Key>&>);
static_assert(!KeyRange<std::vector<std::uint64_t>>);
static_assert(!KeyRange<int>);
static_assert(!std::convertible_to<Key, std::uint64_t>);
static_assert(!std::convertible_to<std::uint64_t, Key>);
static_assert(std::same_as<Key::Bits, std::uint64_t>);
static_assert(sizeof(Key) == sizeof(std::uint64_t));
static_assert(std::ranges::input_range<Key>);
static_assert(std::ranges::input_range<Key::Iter>);
static_assert(std::ranges::input_range<Key::IterNames>);
static_assert(std::ranges::input_range<Key::IterDefinedNames>);
static_assert(std::ranges::input_range<Key::IterEqualNames>);
static_assert(std::same_as<std::ranges::range_value_t<Key>, Key>);
static_assert(Key::all().bits() == morph);
static_assert(Key::all_named().bits() == morph);
static_assert(Key::from_bits(0)->is_empty());
static_assert(!Key::from_bits(1));
static_assert(Key::from_bits_truncate(~std::uint64_t{}).bits() == morph);
static_assert((~Key::empty()).bits() == morph);
static_assert(std::same_as<decltype(std::declval<Key&>() &= Key{}), Key&>);

constexpr auto inputs() {
    std::array<std::uint64_t, 80> result{};
    const std::array<std::uint64_t, 16> edges{0,
                                              morph,
                                              1,
                                              morph | 1,
                                              3,
                                              morph | 3,
                                              7ull << 60,
                                              morph | (7ull << 60),
                                              ~std::uint64_t{},
                                              morph - 1,
                                              0x5555555555555555ull,
                                              0xaaaaaaaaaaaaaaaaull,
                                              0x7000000000000001ull,
                                              0x123456789abcdef0ull,
                                              0x4000000000000000ull,
                                              0x9000000000000000ull};
    std::ranges::copy(edges, result.begin());
    for (unsigned i = 0; i < 64; ++i) result[16 + i] = std::uint64_t{1} << i;
    return result;
}

TEST(BaseMeshKeyContract, FactoriesAndFlagTableMatchNamedBits) {
    EXPECT_TRUE(Key::empty().is_empty());
    EXPECT_EQ(Key::FLAGS.size(), 1u);
    EXPECT_EQ(Key::FLAGS[0].name(), "MORPH_TARGETS");
    EXPECT_EQ(Key::FLAGS[0].value(), Key::MORPH_TARGETS);
    EXPECT_TRUE(Key::FLAGS[0].is_named());
    EXPECT_FALSE(Key::FLAGS[0].is_unnamed());
    EXPECT_TRUE((Key::Flag{"", Key{}}.is_unnamed()));
    for (const auto bits : inputs()) {
        const auto value = Key::from_bits(bits);
        EXPECT_EQ(value.has_value(), (bits & ~morph) == 0);
        if (value) EXPECT_EQ(value->bits(), bits);
        EXPECT_EQ(Key::from_bits_truncate(bits).bits(), bits & morph);
        EXPECT_EQ(Key::from_bits_retain(bits).bits(), bits);
    }
}

TEST(BaseMeshKeyContract, NamesAreExactAndDoNotParseExpressions) {
    ASSERT_TRUE(Key::from_name("MORPH_TARGETS"));
    EXPECT_EQ(Key::from_name("MORPH_TARGETS")->bits(), morph);
    for (const auto name :
         {"", "morph_targets", " MORPH_TARGETS", "MORPH_TARGETS ", "MORPH_TARGETS | 0x1", "0x8000000000000000"})
        EXPECT_FALSE(Key::from_name(name));
    EXPECT_FALSE(Key::from_name(std::string_view{"MORPH_TARGETS\0", 14}));
}

TEST(BaseMeshKeyContract, UnknownBitsAndEmptyPredicatesArePreserved) {
    for (const auto bits : inputs()) {
        const auto key = Key::from_bits_retain(bits);
        EXPECT_EQ(key.known_bits(), bits & morph);
        EXPECT_EQ(key.unknown_bits(), bits & ~morph);
        EXPECT_EQ(key.contains_unknown_bits(), (bits & ~morph) != 0);
        EXPECT_EQ(key.is_all(), (bits & morph) != 0);
        EXPECT_EQ(key.is_empty(), bits == 0);
        EXPECT_TRUE(key.contains(Key::empty()));
        EXPECT_FALSE(key.intersects(Key::empty()));
    }
}

TEST(BaseMeshKeyContract, BinaryMethodsOperatorsAndMutatorsKeepUnknownBits) {
    for (const auto left : inputs())
        for (const auto right : inputs()) {
            const auto a = Key::from_bits_retain(left), b = Key::from_bits_retain(right);
            EXPECT_EQ(a.intersection(b).bits(), left & right);
            EXPECT_EQ((a & b).bits(), left & right);
            EXPECT_EQ(a.union_(b).bits(), left | right);
            EXPECT_EQ((a | b).bits(), left | right);
            EXPECT_EQ(a.symmetric_difference(b).bits(), left ^ right);
            EXPECT_EQ((a ^ b).bits(), left ^ right);
            EXPECT_EQ(a.difference(b).bits(), left & ~right);
            EXPECT_EQ((a - b).bits(), left & ~right);
            EXPECT_EQ(a.contains(b), (left & right) == right);
            EXPECT_EQ(a.intersects(b), (left & right) != 0);
            auto key = a;
            key.insert(b);
            EXPECT_EQ(key.bits(), left | right);
            key = a;
            key.remove(b);
            EXPECT_EQ(key.bits(), left & ~right);
            key = a;
            key.toggle(b);
            EXPECT_EQ(key.bits(), left ^ right);
            key = a;
            key.set(b, true);
            EXPECT_EQ(key.bits(), left | right);
            key = a;
            key.set(b, false);
            EXPECT_EQ(key.bits(), left & ~right);
            key = a;
            EXPECT_EQ(&(key &= b), &key);
            EXPECT_EQ(key.bits(), left & right);
            key = a;
            EXPECT_EQ(&(key |= b), &key);
            EXPECT_EQ(key.bits(), left | right);
            key = a;
            EXPECT_EQ(&(key ^= b), &key);
            EXPECT_EQ(key.bits(), left ^ right);
            key = a;
            EXPECT_EQ(&(key -= b), &key);
            EXPECT_EQ(key.bits(), left & ~right);
        }
}

TEST(BaseMeshKeyContract, ComplementTruncatesButDifferenceDoesNot) {
    for (const auto bits : inputs()) {
        const auto key = Key::from_bits_retain(bits);
        EXPECT_EQ(key.complement().bits(), ~bits & morph);
        EXPECT_EQ((~key).bits(), ~bits & morph);
        auto truncated = key;
        truncated.truncate();
        EXPECT_EQ(truncated.bits(), bits & morph);
        auto cleared = key;
        cleared.clear();
        EXPECT_TRUE(cleared.is_empty());
    }
    const auto unknown = Key::from_bits_retain(3);
    EXPECT_EQ((unknown - Key::from_bits_retain(1)).bits(), 2u);
    EXPECT_EQ((unknown & ~Key::from_bits_retain(1)).bits(), 0u);
}

TEST(BaseMeshKeyContract, NamesCursorRetainsUnmatchedBitsAndExhausts) {
    auto names = Key::from_bits_retain(morph | 7).iter_names();
    EXPECT_EQ(names.remaining().bits(), morph | 7);
    const auto first = names.next();
    ASSERT_TRUE(first);
    EXPECT_EQ(first->first, "MORPH_TARGETS");
    EXPECT_EQ(first->second.bits(), morph);
    EXPECT_EQ(names.remaining().bits(), 7u);
    EXPECT_FALSE(names.next());
    EXPECT_FALSE(names.next());
    EXPECT_EQ(names.remaining().bits(), 7u);
    auto unknown = Key::from_bits_retain(7).iter_names();
    EXPECT_FALSE(unknown.next());
    EXPECT_EQ(unknown.remaining().bits(), 7u);
}

TEST(BaseMeshKeyContract, ValueCursorYieldsOneGroupedUnknownTailAndRoundtrips) {
    for (const auto bits : inputs()) {
        const auto key = Key::from_bits_retain(bits);
        auto cursor    = key.iter();
        std::vector<Key> parts;
        while (const auto part = cursor.next()) parts.push_back(*part);
        EXPECT_FALSE(cursor.next());
        EXPECT_EQ(parts.size(), std::size_t((bits & morph) != 0) + ((bits & ~morph) != 0));
        if (bits & morph) EXPECT_EQ(parts.front().bits(), morph);
        if (bits & ~morph) EXPECT_EQ(parts.back().bits(), bits & ~morph);
        EXPECT_EQ(Key::from_iter(parts), key);
        EXPECT_EQ(Key::from_iter(key), key);
        EXPECT_EQ(Key::from_iter(key.iter()), key);
    }
}

TEST(BaseMeshKeyContract, CursorRangesConsumeStateButKeyRangesOwnTheirSnapshot) {
    auto source   = Key::from_bits_retain(morph | 3);
    auto iterator = source.begin();
    source.clear();
    EXPECT_EQ((*iterator).bits(), morph);
    ++iterator;
    EXPECT_EQ((*iterator).bits(), 3u);
    ++iterator;
    EXPECT_EQ(iterator, std::default_sentinel);
    auto names        = Key::from_bits_retain(morph | 3).iter_names();
    const auto values = std::ranges::to<std::vector>(names);
    ASSERT_EQ(values.size(), 1u);
    EXPECT_EQ(values[0].first, "MORPH_TARGETS");
    EXPECT_EQ(names.remaining().bits(), 3u);
    EXPECT_EQ(names.begin(), std::default_sentinel);
    auto cursor = Key::from_bits_retain(morph | 3).iter();
    ASSERT_TRUE(cursor.next());
    EXPECT_EQ(Key::from_iter(cursor).bits(), 3u);
    EXPECT_EQ(cursor.begin(), std::default_sentinel);
}

TEST(BaseMeshKeyContract, DefinedAndEqualNamesUseExactFlagValues) {
    auto defined = Key::iter_defined_names();
    ASSERT_TRUE(defined.next());
    EXPECT_FALSE(defined.next());
    for (const auto bits : inputs()) {
        auto equal       = Key::from_bits_retain(bits).iter_equal_names();
        const auto value = equal.next();
        EXPECT_EQ(value.has_value(), bits == morph);
        if (value) EXPECT_EQ(*value, "MORPH_TARGETS");
        EXPECT_FALSE(equal.next());
    }
    EXPECT_EQ(std::ranges::distance(Key::iter_defined_names()), 1);
}

TEST(BaseMeshKeyContract, CollectionAcceptsSinglePassInputAndPropagatesExceptions) {
    std::istringstream stream{"0 1 2"};
    unsigned reads = 0;
    auto keys      = std::views::istream<unsigned>(stream) | std::views::transform([&](unsigned i) {
                    ++reads;
                    return Key::from_bits_retain((std::array<std::uint64_t, 3>{morph, 1, 2})[i]);
                     });
    static_assert(KeyRange<decltype(keys)>);
    EXPECT_EQ(Key::from_iter(keys).bits(), morph | 3);
    EXPECT_EQ(reads, 3u);
    auto key      = Key::from_bits_retain(8);
    auto throwing = std::views::iota(0, 3) | std::views::transform([](int i) -> Key {
                        if (i == 1) throw std::runtime_error("key range failure");
                        return Key::MORPH_TARGETS;
                    });
    EXPECT_THROW(key.extend(throwing), std::runtime_error);
    EXPECT_EQ(key.bits(), morph | 8);
    EXPECT_THROW((void)Key::from_iter(throwing), std::runtime_error);
    EXPECT_TRUE(Key::from_iter(std::array<Key, 0>{}).is_empty());
}

TEST(BaseMeshKeyContract, TopologyBitsRemainUnknownAndSurviveNamedFlagChanges) {
    for (const auto topology :
         {wgpu::PrimitiveTopology::ePointList, wgpu::PrimitiveTopology::eLineList, wgpu::PrimitiveTopology::eLineStrip,
          wgpu::PrimitiveTopology::eTriangleList, wgpu::PrimitiveTopology::eTriangleStrip}) {
        auto key            = Key::from_primitive_topology(topology);
        const auto original = key.bits();
        EXPECT_EQ(key.known_bits(), 0u);
        key.insert(Key::MORPH_TARGETS);
        EXPECT_EQ(key.primitive_topology(), topology);
        key.remove(Key::MORPH_TARGETS);
        EXPECT_EQ(key.bits(), original);
        EXPECT_EQ(Key::from_iter(key).bits(), original);
    }
}

TEST(BaseMeshKeyContract, ActualNativeReferenceMatrix) {
    if (!std::getenv("EPIX_FLAG_REFERENCE")) return;
    std::println("META|{}|{}|{}", Key::FLAGS[0].name(), Key::all().bits(), Key::all_named().bits());
    for (const auto bits : inputs()) {
        const auto key = Key::from_bits_retain(bits);
        auto names     = key.iter_names();
        unsigned count = 0;
        while (names.next()) ++count;
        auto equal       = key.iter_equal_names();
        unsigned matches = 0;
        while (equal.next()) ++matches;
        std::println("KEY|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}|{}", bits, key.known_bits(), key.unknown_bits(),
                     unsigned(Key::from_bits(bits).has_value()), Key::from_bits_truncate(bits).bits(),
                     key.complement().bits(), unsigned(key.is_empty()), unsigned(key.is_all()), count,
                     names.remaining().bits(), matches, Key::from_iter(key.iter()).bits());
    }
    const auto values = inputs();
    for (unsigned i = 0; i < 16; ++i)
        for (unsigned j = 0; j < 16; ++j) {
            const auto a = Key::from_bits_retain(values[i]), b = Key::from_bits_retain(values[j]);
            std::println("PAIR|{}|{}|{}|{}|{}|{}|{}|{}", a.bits(), b.bits(), a.intersection(b).bits(),
                         a.union_(b).bits(), a.difference(b).bits(), a.symmetric_difference(b).bits(),
                         unsigned(a.contains(b)), unsigned(a.intersects(b)));
        }
}
}  // namespace
