#include <gtest/gtest.h>

#include <epix/render/specialized_pipeline.hpp>
#include <functional>
#include <type_traits>

namespace {
namespace render = epix::render;
struct NoHashKey { int value = 0; bool operator==(const NoHashKey&) const = default; };
struct NoEqualityKey { int value = 0; };
struct NoCloneKey {
    int value = 0;
    NoCloneKey() = default;
    NoCloneKey(const NoCloneKey&) = delete;
    NoCloneKey(NoCloneKey&&) = default;
    bool operator==(const NoCloneKey&) const = default;
};
struct NonDefaultKey {
    int value;
    explicit NonDefaultKey(int value) : value(value) {}
    bool operator==(const NonDefaultKey&) const = default;
};
}
template <> struct std::hash<NoEqualityKey> {
    std::size_t operator()(const NoEqualityKey& key) const { return key.value; }
};
template <> struct std::hash<NoCloneKey> {
    std::size_t operator()(const NoCloneKey& key) const { return key.value; }
};
template <> struct std::hash<NonDefaultKey> {
    std::size_t operator()(const NonDefaultKey& key) const { return key.value; }
};

namespace {
// These declarations are only queried; no pipeline creation or GPU work occurs.
template <typename K> struct RenderPipeline {
    using Key = K;
    render::RenderPipelineDescriptor specialize(const Key&) const;
};
template <typename K> struct ComputePipeline {
    using Key = K;
    render::ComputePipelineDescriptor specialize(const Key&) const;
};
template <typename K> struct MeshPipeline {
    using Key = K;
    std::expected<render::RenderPipelineDescriptor, render::SpecializedMeshPipelineError>
    specialize(const Key&, const epix::mesh::MeshVertexBufferLayoutRef&) const;
};
template <typename P> concept RenderCache = requires { typename render::SpecializedRenderPipelines<P>; };
template <typename P> concept ComputeCache = requires { typename render::SpecializedComputePipelines<P>; };
template <typename P> concept MeshCache = requires { typename render::SpecializedMeshPipelines<P>; };

TEST(SpecializedPipelineConstraints, RenderRequiresKeyClone) {
    EXPECT_FALSE(render::SpecializedRenderPipeline<RenderPipeline<NoCloneKey>>);
    EXPECT_FALSE(RenderCache<RenderPipeline<NoCloneKey>>);
}
TEST(SpecializedPipelineConstraints, RenderRequiresKeyHash) {
    EXPECT_FALSE(render::SpecializedRenderPipeline<RenderPipeline<NoHashKey>>);
    EXPECT_FALSE(RenderCache<RenderPipeline<NoHashKey>>);
}
TEST(SpecializedPipelineConstraints, RenderRequiresKeyEquality) {
    EXPECT_FALSE(render::SpecializedRenderPipeline<RenderPipeline<NoEqualityKey>>);
    EXPECT_FALSE(RenderCache<RenderPipeline<NoEqualityKey>>);
}
TEST(SpecializedPipelineConstraints, ComputeDeclarationRequiresKeyClone) {
    EXPECT_FALSE(render::SpecializedComputePipeline<ComputePipeline<NoCloneKey>>);
    EXPECT_FALSE(ComputeCache<ComputePipeline<NoCloneKey>>);
}
TEST(SpecializedPipelineConstraints, ComputeDeclarationRequiresKeyHash) {
    EXPECT_FALSE(render::SpecializedComputePipeline<ComputePipeline<NoHashKey>>);
    EXPECT_FALSE(ComputeCache<ComputePipeline<NoHashKey>>);
}
TEST(SpecializedPipelineConstraints, ComputeDeclarationRequiresKeyEquality) {
    EXPECT_FALSE(render::SpecializedComputePipeline<ComputePipeline<NoEqualityKey>>);
    EXPECT_FALSE(ComputeCache<ComputePipeline<NoEqualityKey>>);
}
TEST(SpecializedPipelineConstraints, MeshRequiresKeyClone) {
    EXPECT_FALSE(render::SpecializedMeshPipeline<MeshPipeline<NoCloneKey>>);
    EXPECT_FALSE(MeshCache<MeshPipeline<NoCloneKey>>);
}
TEST(SpecializedPipelineConstraints, MeshRequiresKeyHash) {
    EXPECT_FALSE(render::SpecializedMeshPipeline<MeshPipeline<NoHashKey>>);
    EXPECT_FALSE(MeshCache<MeshPipeline<NoHashKey>>);
}
TEST(SpecializedPipelineConstraints, MeshRequiresKeyEquality) {
    EXPECT_FALSE(render::SpecializedMeshPipeline<MeshPipeline<NoEqualityKey>>);
    EXPECT_FALSE(MeshCache<MeshPipeline<NoEqualityKey>>);
}
TEST(SpecializedPipelineConstraints, KeysNeedNeitherDefaultConstructionNorNonthrowingHash) {
    static_assert(!std::default_initializable<NonDefaultKey>);
    static_assert(!std::is_nothrow_invocable_v<std::hash<NonDefaultKey>, const NonDefaultKey&>);
    EXPECT_TRUE(RenderCache<RenderPipeline<NonDefaultKey>>);
    EXPECT_TRUE(ComputeCache<ComputePipeline<NonDefaultKey>>);
    EXPECT_TRUE(MeshCache<MeshPipeline<NonDefaultKey>>);
    render::SpecializedRenderPipelines<RenderPipeline<NonDefaultKey>> render_cache;
    render::SpecializedMeshPipelines<MeshPipeline<NonDefaultKey>> mesh_cache;
    EXPECT_TRUE(render_cache.cache.empty());
    EXPECT_TRUE(mesh_cache.mesh_layout_cache.empty());
}
TEST(SpecializedPipelineConstraints, InvalidCallbacksAreStillRejected) {
    struct Invalid {
        using Key = int;
        int specialize(const Key&) const;
        int specialize(const Key&, const epix::mesh::MeshVertexBufferLayoutRef&) const;
    };
    EXPECT_FALSE(render::SpecializedRenderPipeline<Invalid>);
    EXPECT_FALSE(render::SpecializedComputePipeline<Invalid>);
    EXPECT_FALSE(render::SpecializedMeshPipeline<Invalid>);
}
TEST(SpecializedPipelineConstraints, MissingKeyTypesAreRejectedWithoutBodyErrors) {
    struct NoKey {};
    EXPECT_FALSE(render::SpecializedRenderPipeline<NoKey>);
    EXPECT_FALSE(render::SpecializedComputePipeline<NoKey>);
    EXPECT_FALSE(render::SpecializedMeshPipeline<NoKey>);
}
}
