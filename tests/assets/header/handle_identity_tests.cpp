#include <gtest/gtest.h>

#include <epix/assets.hpp>

#include <compare>
#include <concepts>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

namespace {
using namespace epix::assets;
const auto custom_uuid = uuids::uuid::from_string("6435c143-66f3-4f0a-b794-f893a66422ad").value();
const auto other_uuid = uuids::uuid::from_string("7435c143-66f3-4f0a-b794-f893a66422ad").value();

TEST(AssetHandleIdentity, IndependentTypedOwnersCompareEqual) {
    Assets<std::string> assets;
    const auto first = assets.emplace("value");
    const auto second = assets.get_strong_handle(first.id());
    ASSERT_TRUE(second);
    ASSERT_EQ(first.id(), second->id());
    EXPECT_EQ(first, *second);
}

TEST(AssetHandleIdentity, IndependentUntypedOwnersCompareEqual) {
    Assets<std::string> assets;
    const auto first = assets.emplace("value");
    const auto second = assets.get_strong_handle(first.id());
    ASSERT_TRUE(second);
    EXPECT_EQ(first.untyped(), second->untyped());
}

TEST(AssetHandleIdentity, CopiedOwnersCompareEqual) {
    Assets<std::string> assets;
    const auto first = assets.emplace("value");
    const auto copy = first;
    EXPECT_EQ(first, copy);
    EXPECT_EQ(first.untyped(), copy.untyped());
}

TEST(AssetHandleIdentity, StrongAndWeakIndexedHandlesCompareEqual) {
    Assets<std::string> assets;
    const auto first = assets.emplace("value");
    EXPECT_EQ(first, first.weak());
    EXPECT_EQ(first.weak(), first);
    EXPECT_EQ(first.untyped(), first.untyped().weak());
    EXPECT_EQ(first.untyped().weak(), first.untyped());
}

TEST(AssetHandleIdentity, DifferentAssetsRemainUnequal) {
    Assets<std::string> assets;
    const auto first = assets.emplace("first");
    const auto second = assets.emplace("second");
    EXPECT_NE(first, second);
    EXPECT_NE(first.untyped(), second.untyped());
}

TEST(AssetHandleIdentity, UuidCopiesCompareEqualWithoutOwnership) {
    const Handle<std::string> first(custom_uuid), second(custom_uuid);
    EXPECT_TRUE(first.is_weak());
    EXPECT_EQ(first, second);
    EXPECT_EQ(first.untyped(), second.untyped());
}

TEST(AssetHandleIdentity, UntypedEqualityRetainsAssetType) {
    const Handle<std::string> first(custom_uuid);
    const Handle<int> second(custom_uuid);
    EXPECT_NE(first.untyped(), second.untyped());
    AssetIndexAllocator allocator;
    const auto index = allocator.reserve();
    const Handle<std::string> indexed(index);
    const Handle<int> other_indexed(index);
    EXPECT_NE(indexed.untyped(), other_indexed.untyped());
}

TEST(AssetHandleIdentity, LookupUsesIdentityForIndependentOwners) {
    Assets<std::string> assets;
    const auto first = assets.emplace("value");
    const auto second = assets.get_strong_handle(first.id());
    ASSERT_TRUE(second);
    EXPECT_EQ(&assets.get(first)->get(), &assets.get(*second)->get());
}

TEST(AssetHandleIdentity, IndexedReplacementKeepsOneLiveAsset) {
    Assets<std::string> assets;
    const auto handle = assets.emplace("initial");
    const auto replaced = assets.insert(handle.id(), "replacement");
    ASSERT_TRUE(replaced);
    EXPECT_TRUE(*replaced);
    EXPECT_EQ(assets.get(handle)->get(), "replacement");
    EXPECT_EQ(assets.len(), 1u);
}

TEST(AssetHandleIdentity, RepeatedIndexedReplacementDoesNotAccumulateLength) {
    Assets<std::string> assets;
    const auto handle = assets.emplace("initial");
    for (int i = 0; i < 4; ++i) ASSERT_TRUE(assets.insert(handle.id(), "replacement"));
    EXPECT_EQ(assets.len(), 1u);
    EXPECT_EQ(assets.ids().size(), assets.len());
}

TEST(AssetHandleIdentity, RemovingReplacedIndexedAssetLeavesEmptyStore) {
    Assets<std::string> assets;
    const auto handle = assets.emplace("initial");
    ASSERT_TRUE(assets.insert(handle.id(), "replacement"));
    ASSERT_TRUE(assets.remove(handle.id()));
    EXPECT_FALSE(assets.get(handle));
    EXPECT_EQ(assets.len(), 0u);
    EXPECT_TRUE(assets.is_empty());
}

TEST(AssetHandleIdentity, UuidReplacementKeepsOneLiveAsset) {
    Assets<std::string> assets;
    const AssetId<std::string> id(custom_uuid);
    ASSERT_TRUE(assets.insert(id, "initial"));
    const auto replaced = assets.insert(id, "replacement");
    ASSERT_TRUE(replaced);
    EXPECT_TRUE(*replaced);
    EXPECT_EQ(assets.len(), 1u);
    ASSERT_TRUE(assets.remove(id));
    EXPECT_TRUE(assets.is_empty());
}

TEST(AssetHandleIdentity, IndexedRemovalAndReinsertionKeepsLength) {
    Assets<std::string> assets;
    const auto handle = assets.emplace("initial");
    ASSERT_TRUE(assets.remove(handle.id()));
    const auto inserted = assets.insert(handle.id(), "reinserted");
    ASSERT_TRUE(inserted);
    EXPECT_FALSE(*inserted);
    EXPECT_EQ(assets.len(), 1u);
    EXPECT_EQ(assets.get(handle)->get(), "reinserted");
}

TEST(AssetHandleIdentity, UuidAssetsRefuseStrongOwners) {
    Assets<std::string> assets;
    const AssetId<std::string> id(custom_uuid);
    ASSERT_TRUE(assets.insert(id, "persistent"));
    EXPECT_FALSE(assets.get_strong_handle(id));
}

void expect_uuid_survives_owner_attempt(const uuids::uuid& uuid) {
    Assets<std::string> assets;
    const AssetId<std::string> id(uuid);
    ASSERT_TRUE(assets.insert(id, "persistent"));
    { const auto owner = assets.get_strong_handle(id); }
    assets.handle_events_manual();
    EXPECT_TRUE(assets.get(id));
    EXPECT_EQ(assets.len(), 1u);
}

TEST(AssetHandleIdentity, DefaultUuidSurvivesOwnerAttemptAndEventDrain) {
    expect_uuid_survives_owner_attempt(DEFAULT_UUID);
}

TEST(AssetHandleIdentity, CustomUuidSurvivesOwnerAttemptAndEventDrain) {
    expect_uuid_survives_owner_attempt(custom_uuid);
}

TEST(AssetHandleIdentity, DroppingPlainUuidHandleDoesNotUnloadAsset) {
    Assets<std::string> assets;
    const AssetId<std::string> id(custom_uuid);
    ASSERT_TRUE(assets.insert(id, "persistent"));
    { const Handle<std::string> handle(id); }
    assets.handle_events_manual();
    EXPECT_TRUE(assets.get(id));
    EXPECT_EQ(assets.len(), 1u);
}

TEST(AssetHandleIdentity, IndependentIndexedOwnersRetainAssetUntilLastDrop) {
    Assets<std::string> assets;
    std::optional<Handle<std::string>> first(assets.emplace("value"));
    const auto id = first->id();
    {
        const auto second = assets.get_strong_handle(id);
        ASSERT_TRUE(second);
        first.reset();
        assets.handle_events_manual();
        EXPECT_TRUE(assets.get(id));
    }
    assets.handle_events_manual();
    EXPECT_FALSE(assets.get(id));
    EXPECT_TRUE(assets.is_empty());
}

TEST(AssetHandleIdentity, MissingIndexedAssetRefusesStrongOwner) {
    Assets<std::string> assets;
    const auto first = assets.emplace("value");
    ASSERT_TRUE(assets.remove(first.id()));
    EXPECT_FALSE(assets.get_strong_handle(first.id()));
}

TEST(AssetHandleIdentity, MakeStrongUpgradesOnlyExistingIndexedAssets) {
    Assets<std::string> assets;
    const auto first = assets.emplace("value");
    auto weak = first.weak();
    weak.make_strong(assets);
    ASSERT_TRUE(weak.is_strong());
    EXPECT_EQ(weak.id(), first.id());
    Handle<std::string> uuid(custom_uuid);
    ASSERT_TRUE(assets.insert(uuid.id(), "persistent"));
    uuid.make_strong(assets);
    EXPECT_TRUE(uuid.is_weak());
    EXPECT_EQ(uuid.id(), AssetId<std::string>(custom_uuid));
}

template <typename T>
concept Hashable = requires(std::hash<T> hash, const T& value) {
    { hash(value) } -> std::same_as<std::size_t>;
};

template <typename T>
void expect_hash_identity(const std::vector<T>& handles, std::size_t unique) {
    EXPECT_TRUE(Hashable<T>);
    if constexpr (Hashable<T>) {
        std::unordered_set<T> values;
        for (const auto& handle : handles) {
            EXPECT_EQ(std::hash<T>{}(handle), std::hash<decltype(handle.id())>{}(handle.id()));
            for (const auto& other : handles) {
                if (handle.id() == other.id()) EXPECT_EQ(std::hash<T>{}(handle), std::hash<T>{}(other));
            }
            values.insert(handle);
        }
        EXPECT_EQ(values.size(), unique);
        for (const auto& handle : handles) EXPECT_TRUE(values.contains(handle));
    }
}

TEST(AssetHandleIdentity, TypedHashDeduplicatesIndependentOwnersAndWeakHandles) {
    Assets<std::string> assets;
    const auto first = assets.emplace("value");
    const auto duplicate = assets.get_strong_handle(first.id());
    ASSERT_TRUE(duplicate);
    expect_hash_identity<Handle<std::string>>({first, *duplicate, first.weak()}, 1);
}

TEST(AssetHandleIdentity, UntypedHashDeduplicatesIndependentOwnersAndWeakHandles) {
    Assets<std::string> assets;
    const auto first = assets.emplace("value");
    const auto duplicate = assets.get_strong_handle(first.id());
    ASSERT_TRUE(duplicate);
    expect_hash_identity<UntypedHandle>({first.untyped(), duplicate->untyped(), first.untyped().weak()}, 1);
}

TEST(AssetHandleIdentity, TypedHashRetainsDistinctIdsAndUuids) {
    const Handle<std::string> first(custom_uuid), copy(custom_uuid), other(other_uuid);
    AssetIndexAllocator allocator;
    const auto index = allocator.reserve();
    allocator.release(index);
    const Handle<std::string> indexed(index), next_generation(allocator.reserve());
    ASSERT_NE(indexed.id(), next_generation.id());
    expect_hash_identity<Handle<std::string>>({first, copy, other, indexed, next_generation}, 4);
}

TEST(AssetHandleIdentity, UntypedHashRetainsDifferentAssetTypes) {
    const Handle<std::string> first(custom_uuid), other(other_uuid);
    const Handle<int> other_type(custom_uuid);
    expect_hash_identity<UntypedHandle>({first.untyped(), first.untyped(), other.untyped(), other_type.untyped()}, 3);
}

template <typename T>
void expect_total_order(const std::vector<T>& handles, std::size_t unique) {
    EXPECT_TRUE(std::totally_ordered<T>);
    if constexpr (std::totally_ordered<T>) {
        static_assert(std::three_way_comparable<T, std::strong_ordering>);
        for (const auto& left : handles) {
            for (const auto& right : handles) {
                EXPECT_EQ(left <=> right, left.id() <=> right.id());
                EXPECT_EQ(left < right, left.id() < right.id());
                EXPECT_EQ(left <= right, left.id() <= right.id());
                EXPECT_EQ(left > right, left.id() > right.id());
                EXPECT_EQ(left >= right, left.id() >= right.id());
            }
        }
        const std::set<T> values(handles.begin(), handles.end());
        EXPECT_EQ(values.size(), unique);
    }
}

TEST(AssetHandleIdentity, TypedOrderUsesIdsNotIndependentOwnerPointers) {
    Assets<std::string> assets;
    const auto first = assets.emplace("value");
    const auto duplicate = assets.get_strong_handle(first.id());
    ASSERT_TRUE(duplicate);
    const auto other = assets.emplace("other");
    expect_total_order<Handle<std::string>>({first, *duplicate, first.weak(), other}, 2);
}

TEST(AssetHandleIdentity, TypedOrderCoversUuidAndIndexVariantsAndGenerations) {
    AssetIndexAllocator allocator;
    const auto index = allocator.reserve();
    allocator.release(index);
    const auto next_generation = allocator.reserve();
    ASSERT_EQ(index.index(), next_generation.index());
    ASSERT_NE(index.generation(), next_generation.generation());
    expect_total_order<Handle<std::string>>({Handle<std::string>(custom_uuid), Handle<std::string>(other_uuid),
        Handle<std::string>(index), Handle<std::string>(next_generation), Handle<std::string>{}}, 5);
}

template <typename T>
concept PartiallyOrderedHandle = requires(const T& left, const T& right) {
    { left <=> right } -> std::same_as<std::partial_ordering>;
};

template <typename T>
void expect_partial_order(const std::vector<T>& handles) {
    EXPECT_TRUE(PartiallyOrderedHandle<T>);
    if constexpr (PartiallyOrderedHandle<T>) {
        for (const auto& left : handles) {
            for (const auto& right : handles) {
                if (left.type_id() == right.type_id()) {
                    EXPECT_EQ(left <=> right, left.id().id <=> right.id().id);
                } else {
                    EXPECT_EQ(left <=> right, std::partial_ordering::unordered);
                    EXPECT_FALSE(left < right);
                    EXPECT_FALSE(left <= right);
                    EXPECT_FALSE(left > right);
                    EXPECT_FALSE(left >= right);
                }
            }
        }
    }
}

TEST(AssetHandleIdentity, UntypedOrderUsesIdentityWithinOneAssetType) {
    Assets<std::string> assets;
    const auto first = assets.emplace("value");
    const auto duplicate = assets.get_strong_handle(first.id());
    ASSERT_TRUE(duplicate);
    expect_partial_order<UntypedHandle>({first.untyped(), duplicate->untyped(), first.untyped().weak(),
        Handle<std::string>(custom_uuid).untyped(), Handle<std::string>(other_uuid).untyped()});
}

TEST(AssetHandleIdentity, UntypedOrderIsUnorderedAcrossTypesEvenForEqualRawIds) {
    AssetIndexAllocator allocator;
    const auto index = allocator.reserve();
    expect_partial_order<UntypedHandle>({Handle<std::string>(custom_uuid).untyped(), Handle<int>(custom_uuid).untyped(),
        Handle<std::string>(index).untyped(), Handle<int>(index).untyped()});
}
}  // namespace
