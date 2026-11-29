#include <gtest/gtest.h>
#ifndef EPIX_IMPORT_STD
#include <functional>
#include <string>
#include <type_traits>
#endif
#ifdef EPIX_IMPORT_STD
import std;
#endif
import epix.assets;

namespace {
using namespace epix::assets;
using TestAsset = std::string;

TEST(DefaultAsset, IdNamesNativeAssignableUuid) {
    const AssetId<TestAsset> id;
    EXPECT_EQ(id, AssetId<TestAsset>(uuids::uuid::from_string("97128bb1-2588-480b-bdc6-87b4adbec477").value()));
    EXPECT_TRUE(id.is_uuid());
    EXPECT_NE(id, AssetId<TestAsset>::invalid());
    const auto uuid = uuids::uuid::from_string("97128bb1-2588-480b-bdc6-87b4adbec477").value();
    EXPECT_EQ(std::hash<AssetId<TestAsset>>{}(id), std::hash<AssetId<TestAsset>>{}(AssetId<TestAsset>(uuid)));
}

TEST(DefaultAsset, DefaultAndInvalidSentinelsRemainSeparate) {
    const auto uuid = uuids::uuid::from_string("1038587c-0b8d-4f2e-8a3f-1a2b3c4d5e6f").value();
    EXPECT_NE(AssetId<TestAsset>{}, AssetId<TestAsset>::invalid());
    EXPECT_EQ(AssetId<TestAsset>::invalid(), AssetId<TestAsset>(uuid));
}

TEST(DefaultAsset, HandleHasNoOwnershipOrPath) {
    static_assert(std::is_nothrow_default_constructible_v<AssetId<TestAsset>>);
    static_assert(std::is_nothrow_default_constructible_v<Handle<TestAsset>>);
    static_assert(!std::is_default_constructible_v<UntypedHandle>);
    const Handle<TestAsset> handle;
    EXPECT_TRUE(handle.is_weak());
    EXPECT_FALSE(handle.is_strong());
    EXPECT_FALSE(handle.path());
    EXPECT_EQ(handle.id(), AssetId<TestAsset>{});
    EXPECT_EQ(handle, Handle<TestAsset>{});
}

TEST(DefaultAsset, TypedUntypedRoundTripPreservesDefaultAndType) {
    const Handle<TestAsset> handle;
    const auto untyped = handle.untyped();
    EXPECT_EQ(untyped.id(), UntypedAssetId(AssetId<TestAsset>{}));
    ASSERT_TRUE(untyped.try_typed<TestAsset>());
    EXPECT_EQ(untyped.typed<TestAsset>(), handle);
    EXPECT_FALSE(untyped.try_typed<int>());
    EXPECT_NE(UntypedAssetId(AssetId<TestAsset>{}), UntypedAssetId(AssetId<int>{}));
}

TEST(DefaultAsset, InsertLookupReplaceAndRemoveUseOneIdentity) {
    Assets<TestAsset> assets;
    const Handle<TestAsset> handle;
    EXPECT_FALSE(assets.get(handle));
    ASSERT_TRUE(assets.insert(AssetId<TestAsset>{}, "first"));
    ASSERT_TRUE(assets.get(handle));
    EXPECT_EQ(assets.get(handle)->get(), "first");
    auto replaced = assets.insert(handle, "second");
    ASSERT_TRUE(replaced);
    EXPECT_TRUE(*replaced);
    EXPECT_EQ(assets.get(AssetId<TestAsset>{})->get(), "second");
    ASSERT_TRUE(assets.remove(handle));
    EXPECT_FALSE(assets.get(AssetId<TestAsset>{}));
}

TEST(DefaultAsset, ExplicitNilUuidRemainsIndependent) {
    Assets<TestAsset> assets;
    const Handle<TestAsset> nil(uuids::uuid{});
    const Handle<TestAsset> defaults;
    EXPECT_NE(nil.id(), defaults.id());
    ASSERT_TRUE(assets.insert(nil, "nil"));
    ASSERT_TRUE(assets.insert(defaults, "default"));
    EXPECT_EQ(assets.get(nil)->get(), "nil");
    EXPECT_EQ(assets.get(defaults)->get(), "default");
    ASSERT_TRUE(assets.remove(defaults));
    ASSERT_TRUE(assets.get(nil));
    EXPECT_EQ(assets.get(nil)->get(), "nil");
}

TEST(DefaultAsset, DroppingDefaultHandleDoesNotRemoveAssignedAsset) {
    Assets<TestAsset> assets;
    {
        const Handle<TestAsset> handle;
        ASSERT_TRUE(assets.insert(handle, "persistent"));
    }
    ASSERT_TRUE(assets.get(Handle<TestAsset>{}));
    EXPECT_EQ(assets.get(Handle<TestAsset>{})->get(), "persistent");
}
}  // namespace
