#include <gtest/gtest.h>

#include <epix/render/assets.hpp>
#include <tuple>

namespace {
namespace render = epix::render;
struct Source {};
struct Unimplemented {};
struct Valid {};
struct MissingTypes {};
struct InvalidParam {};
struct Stateful {};
struct WrongReturn {};

template <typename Prepared, typename P = std::tuple<>>
struct AssetShape {
    using SourceAsset = Source;
    using ExtractedAsset = Source;
    using Param = P;
    std::expected<Prepared, render::PrepareAssetError<Source>> prepare_asset(
        Source&&, epix::assets::AssetId<Source>, Param&, const Prepared*);
    static epix::assets::RenderAssetUsages asset_usage(const Source&);
};
}
template <> struct epix::render::RenderAsset<Valid> : AssetShape<Valid> {};
template <> struct epix::render::RenderAsset<MissingTypes> {};
template <> struct epix::render::RenderAsset<InvalidParam> : AssetShape<InvalidParam, std::tuple<int>> {};
template <> struct epix::render::RenderAsset<Stateful> : AssetShape<Stateful> { int state = 0; };
template <> struct epix::render::RenderAsset<WrongReturn> : AssetShape<WrongReturn> {
    int prepare_asset(Source&&, epix::assets::AssetId<Source>, Param&, const WrongReturn*);
};
namespace {
TEST(RenderAssetConstraints, MissingSpecializationsAreRejectedWithoutIncompleteTypeErrors) {
    EXPECT_FALSE(render::RenderAssetImpl<Unimplemented>);
}
TEST(RenderAssetConstraints, AValidStatelessImplementationRemainsAccepted) {
    EXPECT_TRUE(render::RenderAssetImpl<Valid>);
}
TEST(RenderAssetConstraints, MalformedImplementationsRemainRejected) {
    EXPECT_FALSE(render::RenderAssetImpl<MissingTypes>);
    EXPECT_FALSE(render::RenderAssetImpl<InvalidParam>);
    EXPECT_FALSE(render::RenderAssetImpl<Stateful>);
    EXPECT_FALSE(render::RenderAssetImpl<WrongReturn>);
}
}
