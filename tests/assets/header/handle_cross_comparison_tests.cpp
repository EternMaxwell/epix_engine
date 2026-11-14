#include <gtest/gtest.h>

#include <epix/assets.hpp>

#include <compare>
#include <concepts>
#include <string>
#include <vector>

namespace {
using namespace epix::assets;
const auto custom_uuid = uuids::uuid::from_string("6435c143-66f3-4f0a-b794-f893a66422ad").value();

template <typename L, typename R>
concept Equality = requires(const L& left, const R& right) {
    { left == right } -> std::same_as<bool>;
    { left != right } -> std::same_as<bool>;
};

template <typename L, typename R>
concept PartialOrder = requires(const L& left, const R& right) {
    { left <=> right } -> std::same_as<std::partial_ordering>;
    { left < right } -> std::same_as<bool>;
    { left <= right } -> std::same_as<bool>;
    { left > right } -> std::same_as<bool>;
    { left >= right } -> std::same_as<bool>;
};

template <typename L, typename R>
concept ThreeWay = requires(const L& left, const R& right) { left <=> right; };

struct ErasedConvertible {
    operator UntypedHandle() const;
};

// The mixed overloads must not admit arbitrary values through conversions.
static_assert(!Equality<Handle<std::string>, Handle<int>>);
static_assert(!ThreeWay<Handle<std::string>, Handle<int>>);
static_assert(!Equality<Handle<std::string>, ErasedConvertible>);
static_assert(!Equality<ErasedConvertible, Handle<std::string>>);
static_assert(!ThreeWay<Handle<std::string>, ErasedConvertible>);
static_assert(!ThreeWay<ErasedConvertible, Handle<std::string>>);
static_assert(!Equality<Handle<std::string>, int>);
static_assert(!Equality<int, Handle<std::string>>);
static_assert(!ThreeWay<Handle<std::string>, int>);
static_assert(!ThreeWay<int, Handle<std::string>>);

template <typename L, typename R>
void expect_equality(const L& left, const R& right, bool equal) {
    EXPECT_TRUE((Equality<L, R>));
    if constexpr (Equality<L, R>) {
        static_assert(noexcept(left == right));
        static_assert(noexcept(left != right));
        EXPECT_NO_THROW({
            EXPECT_EQ(left == right, equal);
            EXPECT_EQ(left != right, !equal);
        });
    }
}

template <typename L, typename R>
void expect_order(const L& left, const R& right, std::partial_ordering expected) {
    EXPECT_TRUE((PartialOrder<L, R>));
    if constexpr (PartialOrder<L, R>) {
        static_assert(noexcept(left <=> right));
        static_assert(noexcept(left < right));
        static_assert(noexcept(left <= right));
        static_assert(noexcept(left > right));
        static_assert(noexcept(left >= right));
        EXPECT_NO_THROW({
            EXPECT_EQ(left <=> right, expected);
            EXPECT_EQ(left < right, expected < 0);
            EXPECT_EQ(left <= right, expected <= 0);
            EXPECT_EQ(left > right, expected > 0);
            EXPECT_EQ(left >= right, expected >= 0);
        });
    }
}

TEST(AssetHandleCrossCompare, TypedToUntypedSameUuid) {
    const Handle<std::string> typed(custom_uuid);
    expect_equality(typed, typed.untyped(), true);
}

TEST(AssetHandleCrossCompare, UntypedToTypedSameUuid) {
    const Handle<std::string> typed(custom_uuid);
    expect_equality(typed.untyped(), typed, true);
}

TEST(AssetHandleCrossCompare, TypedToUntypedOtherType) {
    expect_equality(Handle<std::string>(custom_uuid), Handle<int>(custom_uuid).untyped(), false);
}

TEST(AssetHandleCrossCompare, UntypedToTypedOtherType) {
    expect_equality(Handle<int>(custom_uuid).untyped(), Handle<std::string>(custom_uuid), false);
}

TEST(AssetHandleCrossCompare, TypedToUntypedDifferentUuid) {
    expect_equality(Handle<std::string>(custom_uuid), Handle<std::string>{}.untyped(), false);
}

TEST(AssetHandleCrossCompare, UntypedToTypedDifferentUuid) {
    expect_equality(Handle<std::string>{}.untyped(), Handle<std::string>(custom_uuid), false);
}

TEST(AssetHandleCrossCompare, TypedToUntypedIndependentIndexedOwner) {
    Assets<std::string> assets;
    const auto first = assets.emplace("first");
    const auto duplicate = assets.get_strong_handle(first.id());
    ASSERT_TRUE(duplicate);
    expect_equality(first, duplicate->untyped(), true);
}

TEST(AssetHandleCrossCompare, UntypedToTypedIndependentIndexedOwner) {
    Assets<std::string> assets;
    const auto first = assets.emplace("first");
    const auto duplicate = assets.get_strong_handle(first.id());
    ASSERT_TRUE(duplicate);
    expect_equality(duplicate->untyped(), first, true);
}

TEST(AssetHandleCrossCompare, TypedToUntypedUuidOrdering) {
    const Handle<std::string> first(custom_uuid), second;
    expect_order(first, first.untyped(), std::partial_ordering::equivalent);
    expect_order(first, second.untyped(), first.id() <=> second.id());
}

TEST(AssetHandleCrossCompare, UntypedToTypedUuidOrdering) {
    const Handle<std::string> first(custom_uuid), second;
    expect_order(first.untyped(), first, std::partial_ordering::equivalent);
    expect_order(first.untyped(), second, first.id() <=> second.id());
}

TEST(AssetHandleCrossCompare, TypedToUntypedCrossTypeUnordered) {
    expect_order(Handle<std::string>(custom_uuid), Handle<int>(custom_uuid).untyped(),
                 std::partial_ordering::unordered);
}

TEST(AssetHandleCrossCompare, UntypedToTypedCrossTypeUnordered) {
    expect_order(Handle<int>(custom_uuid).untyped(), Handle<std::string>(custom_uuid),
                 std::partial_ordering::unordered);
}

TEST(AssetHandleCrossCompare, HomogeneousTypedEqualityControl) {
    const Handle<std::string> typed(custom_uuid);
    expect_equality(typed, Handle<std::string>(custom_uuid), true);
    expect_equality(typed, Handle<std::string>{}, false);
}

TEST(AssetHandleCrossCompare, HomogeneousUntypedEqualityControl) {
    const auto untyped = Handle<std::string>(custom_uuid).untyped();
    expect_equality(untyped, Handle<std::string>(custom_uuid).untyped(), true);
    expect_equality(untyped, Handle<int>(custom_uuid).untyped(), false);
}

TEST(AssetHandleCrossCompare, HomogeneousUntypedOrderControl) {
    const auto first = Handle<std::string>(custom_uuid).untyped();
    expect_order(first, first, std::partial_ordering::equivalent);
    expect_order(first, Handle<int>(custom_uuid).untyped(), std::partial_ordering::unordered);
}

TEST(AssetHandleCrossCompare, HomogeneousTypedTotalOrderControl) {
    EXPECT_TRUE(std::totally_ordered<Handle<std::string>>);
}

TEST(AssetHandleCrossCompare, StrongAndWeakIndexedFormsAreSymmetric) {
    Assets<std::string> assets;
    const auto first = assets.emplace("first");
    expect_equality(first, first.untyped().weak(), true);
    expect_equality(first.untyped(), first.weak(), true);
    expect_order(first, first.untyped().weak(), std::partial_ordering::equivalent);
    expect_order(first.untyped(), first.weak(), std::partial_ordering::equivalent);
}

TEST(AssetHandleCrossCompare, IndexedOrderingReversesWithOperands) {
    Assets<std::string> assets;
    const auto first = assets.emplace("first"), second = assets.emplace("second");
    expect_order(first, second.untyped(), first.id() <=> second.id());
    expect_order(second.untyped(), first, second.id() <=> first.id());
    expect_equality(first, second.untyped(), false);
    expect_equality(second.untyped(), first, false);
}

TEST(AssetHandleCrossCompare, RecycledGenerationsRemainDistinct) {
    AssetIndexAllocator allocator;
    const auto first = allocator.reserve();
    allocator.release(first);
    const auto recycled = allocator.reserve();
    ASSERT_EQ(first.index(), recycled.index());
    ASSERT_NE(first.generation(), recycled.generation());
    const Handle<std::string> old(first), next(recycled);
    expect_equality(old, next.untyped(), false);
    expect_equality(next.untyped(), old, false);
    expect_order(old, next.untyped(), old.id() <=> next.id());
    expect_order(next.untyped(), old, next.id() <=> old.id());
}

TEST(AssetHandleCrossCompare, UuidAndIndexVariantsFollowIdOrdering) {
    AssetIndexAllocator allocator;
    const std::vector<Handle<std::string>> handles{Handle<std::string>{}, Handle<std::string>(custom_uuid),
        Handle<std::string>(allocator.reserve()), Handle<std::string>(allocator.reserve())};
    for (const auto& left : handles) {
        for (const auto& right : handles) {
            expect_equality(left, right.untyped(), left.id() == right.id());
            expect_equality(left.untyped(), right, left.id() == right.id());
            expect_order(left, right.untyped(), left.id() <=> right.id());
            expect_order(left.untyped(), right, left.id() <=> right.id());
        }
    }
}

TEST(AssetHandleCrossCompare, EqualRawIndicesOfDifferentTypesDoNotMatch) {
    AssetIndexAllocator allocator;
    const auto index = allocator.reserve();
    const Handle<std::string> typed(index);
    const auto other = Handle<int>(index).untyped();
    expect_equality(typed, other, false);
    expect_equality(other, typed, false);
    expect_order(typed, other, std::partial_ordering::unordered);
    expect_order(other, typed, std::partial_ordering::unordered);
}

TEST(AssetHandleCrossCompare, DefaultAndInvalidIdentitiesRemainDistinct) {
    const Handle<std::string> first, invalid(AssetId<std::string>::invalid());
    expect_equality(first, invalid.untyped(), false);
    expect_equality(invalid.untyped(), first, false);
    expect_order(first, invalid.untyped(), first.id() <=> invalid.id());
    expect_order(invalid.untyped(), first, invalid.id() <=> first.id());
}

TEST(AssetHandleCrossCompare, BorrowedComparisonsDoNotRetainOwners) {
    HandleProvider provider(epix::meta::type_id<std::string>{});
    const auto owner = provider.reserve(false, std::nullopt);
    const Handle<std::string> typed(owner);
    const UntypedHandle erased(owner);
    const auto count = owner.use_count();
    for (int i = 0; i < 8; ++i) {
        expect_equality(typed, erased, true);
        expect_equality(erased, typed, true);
        expect_order(typed, erased, std::partial_ordering::equivalent);
        expect_order(erased, typed, std::partial_ordering::equivalent);
    }
    EXPECT_EQ(owner.use_count(), count);
}

TEST(AssetHandleCrossCompare, ExistingConversionAndTypedIdContractsRemainAvailable) {
    static_assert(std::convertible_to<Handle<std::string>, UntypedHandle>);
    static_assert(std::convertible_to<UntypedHandle, Handle<std::string>>);
    const Handle<std::string> first(custom_uuid);
    const Handle<std::string> copy(first.untyped());
    EXPECT_EQ(copy, first);
    EXPECT_EQ(AssetId<std::string>(first), first.id());
}

template <typename H, typename U>
void expect_rvalue_contracts() {
    EXPECT_TRUE((Equality<H, U>));
    if constexpr (Equality<H, U> && PartialOrder<H, U>) {
        static_assert(std::same_as<decltype(H{} == H{}.untyped()), bool>);
        static_assert(std::same_as<decltype(H{}.untyped() == H{}), bool>);
        static_assert(std::same_as<decltype(H{} <=> H{}.untyped()), std::partial_ordering>);
        static_assert(std::same_as<decltype(H{}.untyped() <=> H{}), std::partial_ordering>);
        EXPECT_TRUE(H{} == H{}.untyped());
        EXPECT_TRUE(H{}.untyped() == H{});
        EXPECT_EQ(H{} <=> H{}.untyped(), std::partial_ordering::equivalent);
        EXPECT_EQ(H{}.untyped() <=> H{}, std::partial_ordering::equivalent);
    }
}

TEST(AssetHandleCrossCompare, TemporaryOperandsUseMixedContracts) {
    expect_rvalue_contracts<Handle<std::string>, UntypedHandle>();
}

TEST(AssetHandleCrossCompare, MixedEqualityAndOrderingHaveConsistentRelations) {
    const Handle<std::string> first(custom_uuid), other;
    for (const auto& right : {first.untyped(), other.untyped(), Handle<int>(custom_uuid).untyped()}) {
        expect_equality(first, right, first.id() == right.id());
        expect_equality(right, first, first.id() == right.id());
        const auto order = right.type_id() == epix::meta::type_id<std::string>{}
            ? std::partial_ordering(first.id() <=> AssetId<std::string>(right.id().id))
            : std::partial_ordering::unordered;
        expect_order(first, right, order);
        expect_order(right, first, 0 <=> order);
    }
}
}  // namespace
