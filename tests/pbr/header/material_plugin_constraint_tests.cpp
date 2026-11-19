#include <gtest/gtest.h>

#include <epix/pbr/material_plugin.hpp>
#include <epix/sprite_render/material2d.hpp>
#include <epix/task.hpp>

namespace rr = epix::render::render_resource;
namespace pbr = epix::pbr;
namespace sr = epix::sprite_render;
namespace {
struct NoHashKey { unsigned value = 0; bool operator==(const NoHashKey&) const = default; };
struct NoEqualityKey { unsigned value = 0; };
struct NonDefaultKey {
    unsigned value;
    explicit NonDefaultKey(unsigned value) : value(value) {}
    bool operator==(const NonDefaultKey&) const = default;
};
template <typename D> struct Material3d : pbr::Material<Material3d<D>> {};
template <typename D> struct Material2d : sr::Material2d<Material2d<D>> {};
struct Missing3d : pbr::Material<Missing3d> {};
struct Missing2d : sr::Material2d<Missing2d> {};
struct BadParam3d : pbr::Material<BadParam3d> {};
struct BadParam2d : sr::Material2d<BadParam2d> {};
struct NoClone3d : pbr::Material<NoClone3d> {
    NoClone3d() = default;
    NoClone3d(const NoClone3d&) = delete;
    NoClone3d(NoClone3d&&) = default;
    NoClone3d& operator=(NoClone3d&&) = default;
};
struct NoClone2d : sr::Material2d<NoClone2d> {
    NoClone2d() = default;
    NoClone2d(const NoClone2d&) = delete;
    NoClone2d(NoClone2d&&) = default;
    NoClone2d& operator=(NoClone2d&&) = default;
};
struct NoAssign3d : pbr::Material<NoAssign3d> {
    NoAssign3d() = default;
    NoAssign3d(const NoAssign3d&) = default;
    NoAssign3d(NoAssign3d&&) = default;
    NoAssign3d& operator=(const NoAssign3d&) = delete;
    NoAssign3d& operator=(NoAssign3d&&) = delete;
};
struct NoAssign2d : sr::Material2d<NoAssign2d> {
    NoAssign2d() = default;
    NoAssign2d(const NoAssign2d&) = default;
    NoAssign2d(NoAssign2d&&) = default;
    NoAssign2d& operator=(const NoAssign2d&) = delete;
    NoAssign2d& operator=(NoAssign2d&&) = delete;
};
struct WrongShader3d : pbr::Material<WrongShader3d> { static int fragment_shader() { return 0; } };
struct WrongShader2d : sr::Material2d<WrongShader2d> { static int fragment_shader() { return 0; } };
}

template <> struct std::hash<NoEqualityKey> {
    std::size_t operator()(const NoEqualityKey& key) const { return key.value; }
};
template <> struct std::hash<NonDefaultKey> {
    // Neither Default nor a nonthrowing hash is a native plugin requirement.
    std::size_t operator()(const NonDefaultKey& key) const { return key.value; }
};

template <typename C, typename D = std::monostate, typename P = std::tuple<>>
struct PluginBindingShape : rr::AsBindGroupBase {
    using Data = D;
    using Param = P;
    static constexpr std::string_view label() { return "plugin-constraint-contract"; }
    static std::vector<wgpu::BindGroupLayoutEntry> layout_entries(const wgpu::Device&, bool) { return {}; }
    static Data bind_group_data(const C&) {
        if constexpr (std::same_as<Data, NonDefaultKey>) return Data{7};
        else return {};
    }
    static std::expected<rr::UnpreparedBindGroup, rr::AsBindGroupError> unprepared_bind_group(
        const wgpu::Device&, const wgpu::BindGroupLayout&, const C&, Param&, bool) {
        return std::unexpected(rr::AsBindGroupError{rr::RetryBindGroupNextUpdate{}});
    }
};
template <typename D>
struct epix::render::render_resource::AsBindGroup<Material3d<D>> : PluginBindingShape<Material3d<D>, D> {};
template <typename D>
struct epix::render::render_resource::AsBindGroup<Material2d<D>> : PluginBindingShape<Material2d<D>, D> {};
template <> struct epix::render::render_resource::AsBindGroup<BadParam3d>
    : PluginBindingShape<BadParam3d, std::monostate, std::tuple<int>> {};
template <> struct epix::render::render_resource::AsBindGroup<BadParam2d>
    : PluginBindingShape<BadParam2d, std::monostate, std::tuple<int>> {};
template <> struct epix::render::render_resource::AsBindGroup<NoClone3d> : PluginBindingShape<NoClone3d> {};
template <> struct epix::render::render_resource::AsBindGroup<NoClone2d> : PluginBindingShape<NoClone2d> {};
template <> struct epix::render::render_resource::AsBindGroup<NoAssign3d> : PluginBindingShape<NoAssign3d> {};
template <> struct epix::render::render_resource::AsBindGroup<NoAssign2d> : PluginBindingShape<NoAssign2d> {};
template <> struct epix::render::render_resource::AsBindGroup<WrongShader3d> : PluginBindingShape<WrongShader3d> {};
template <> struct epix::render::render_resource::AsBindGroup<WrongShader2d> : PluginBindingShape<WrongShader2d> {};

namespace {
template <typename M> concept PbrPluginType = requires { typename pbr::MaterialPlugin<M>; };
template <typename M> concept SpritePluginType = requires { typename sr::Material2dPlugin<M>; };
template <typename M>
concept AddablePbrPlugin = PbrPluginType<M> && requires(epix::app::App& app) {
    { app.add_plugins(pbr::MaterialPlugin<M>{}) } -> std::same_as<epix::app::App&>;
};
template <typename M>
concept AddableSpritePlugin = SpritePluginType<M> && requires(epix::app::App& app) {
    { app.add_plugins(sr::Material2dPlugin<M>{}) } -> std::same_as<epix::app::App&>;
};
template <typename M>
concept ErasedMaterialAsset = requires {
    typename epix::render::erased_render_asset::ErasedRenderAsset<pbr::MeshMaterial3d<M>>::SourceAsset;
};

template <typename M>
concept General2dAssetDeclaration = requires {
    typename epix::render::RenderAsset<sr::PreparedMaterial2d<M>>::SourceAsset;
};

template <typename M>
concept Prepared2dRenderAsset = requires {
    typename sr::PreparedMaterial2d<M>;
    typename epix::render::RenderAsset<sr::PreparedMaterial2d<M>>;
    requires epix::render::RenderAssetImpl<sr::PreparedMaterial2d<M>>;
};

template <typename M>
concept Specialize2dSystemDeclaration = requires { &sr::specialize_material2d_meshes<M>; };
template <typename M>
concept Queue2dSystemDeclaration = requires { &sr::queue_material2d_meshes<M>; };
template <typename M>
concept Init2dSystemDeclaration = requires { &sr::init_material_2d_pipeline<M>; };
template <typename M>
concept Check2dSystemDeclaration = requires { &sr::check_entities_needing_specialization<M>; };
template <typename M>
concept Extract2dSystemDeclaration = requires { &sr::extract_mesh_materials_2d<M>; };
template <typename M>
concept Extract2dTicksDeclaration = requires { &sr::extract_entities_needs_specialization<M>; };
template <typename M>
concept Material2dDrawCommand = epix::render::phase::RenderCommandImpl<
    sr::SetMaterial2dBindGroup<M, 2>, epix::core_graph::core_2d::Opaque2D>;
template <typename M>
concept Material2dKeyHash = requires(const sr::Material2dKey<M>& key) {
    { std::hash<sr::Material2dKey<M>>{}(key) } -> std::convertible_to<std::size_t>;
};

TEST(MaterialPluginConstraints, MissingBindingImplementationsAreRejectedByTheTypeDeclaration) {
    EXPECT_FALSE(PbrPluginType<Missing3d>);
    EXPECT_FALSE(SpritePluginType<Missing2d>);
    EXPECT_FALSE(AddablePbrPlugin<Missing3d>);
    EXPECT_FALSE(AddableSpritePlugin<Missing2d>);
}
TEST(MaterialPluginConstraints, UnrelatedTypesAreRejected) {
    EXPECT_FALSE(PbrPluginType<int>);
    EXPECT_FALSE(SpritePluginType<int>);
    EXPECT_FALSE(PbrPluginType<Material2d<std::monostate>>);
    EXPECT_FALSE(SpritePluginType<Material3d<std::monostate>>);
}
TEST(MaterialPluginConstraints, InvalidSystemParametersAreRejectedByTheTypeDeclaration) {
    EXPECT_FALSE(PbrPluginType<BadParam3d>);
    EXPECT_FALSE(SpritePluginType<BadParam2d>);
}
TEST(MaterialPluginConstraints, MaterialCloneIsRequired) {
    static_assert(epix::assets::Asset<NoClone3d> && epix::assets::Asset<NoClone2d>);
    EXPECT_FALSE(PbrPluginType<NoClone3d>);
    EXPECT_FALSE(SpritePluginType<NoClone2d>);
}
TEST(MaterialPluginConstraints, NativeAssetBoundsAreDistinctFromCloneBounds) {
    static_assert(std::copy_constructible<NoAssign3d> && std::copy_constructible<NoAssign2d>);
    static_assert(!epix::assets::Asset<NoAssign3d> && !epix::assets::Asset<NoAssign2d>);
    static_assert(!pbr::MaterialImpl<NoAssign3d>);
    static_assert(!sr::Material2dImpl<NoAssign2d>);
    EXPECT_FALSE(AddablePbrPlugin<NoAssign3d>);
    EXPECT_FALSE(AddableSpritePlugin<NoAssign2d>);
    EXPECT_FALSE(General2dAssetDeclaration<NoAssign2d>);
}
TEST(MaterialPluginConstraints, HiddenMethodsMustRetainTheNativeTraitSignatures) {
    EXPECT_FALSE(PbrPluginType<WrongShader3d>);
    EXPECT_FALSE(SpritePluginType<WrongShader2d>);
}
TEST(MaterialPluginConstraints, ValidMaterialsRemainUsablePlugins) {
    EXPECT_TRUE(AddablePbrPlugin<Material3d<std::monostate>>);
    EXPECT_TRUE(AddableSpritePlugin<Material2d<std::monostate>>);
}
TEST(MaterialPluginConstraints, KeyRequirementsAreEnforcedAtTheAppEntryPoint) {
    // The native plugin type remains legal; only its Plugin implementation has
    // the extra Data key bounds.
    EXPECT_TRUE(PbrPluginType<Material3d<NoHashKey>>);
    EXPECT_TRUE(SpritePluginType<Material2d<NoEqualityKey>>);
    EXPECT_FALSE(AddablePbrPlugin<Material3d<NoHashKey>>);
    EXPECT_FALSE(AddableSpritePlugin<Material2d<NoHashKey>>);
    EXPECT_FALSE(AddablePbrPlugin<Material3d<NoEqualityKey>>);
    EXPECT_FALSE(AddableSpritePlugin<Material2d<NoEqualityKey>>);
    EXPECT_FALSE(AddablePbrPlugin<Material3d<std::unique_ptr<int>>>);
    EXPECT_FALSE(AddableSpritePlugin<Material2d<std::unique_ptr<int>>>);
}
TEST(MaterialPluginConstraints, ErasedAssetImplementationHasTheNativeKeyBounds) {
    EXPECT_TRUE(ErasedMaterialAsset<Material3d<NonDefaultKey>>);
    EXPECT_FALSE(ErasedMaterialAsset<Material3d<NoHashKey>>);
    EXPECT_FALSE(ErasedMaterialAsset<Material3d<NoEqualityKey>>);
    EXPECT_FALSE(ErasedMaterialAsset<Material3d<std::unique_ptr<int>>>);
}
TEST(MaterialPluginConstraints, General2dAssetRequiresTheNativeMaterialTrait) {
    EXPECT_FALSE(General2dAssetDeclaration<NoClone2d>);
    EXPECT_FALSE(General2dAssetDeclaration<WrongShader2d>);
    EXPECT_FALSE(Prepared2dRenderAsset<NoClone2d>);
    EXPECT_FALSE(Prepared2dRenderAsset<WrongShader2d>);
}
TEST(MaterialPluginConstraints, General2dAssetDeclarationRejectsInvalidSystemParameters) {
    EXPECT_FALSE(General2dAssetDeclaration<BadParam2d>);
}
TEST(MaterialPluginConstraints, General2dAssetDeclarationRejectsMissingBindingsAndUnrelatedTypes) {
    EXPECT_FALSE(General2dAssetDeclaration<Missing2d>);
    EXPECT_FALSE(General2dAssetDeclaration<int>);
    EXPECT_FALSE(General2dAssetDeclaration<Material3d<std::monostate>>);
}
TEST(MaterialPluginConstraints, General2dAssetRetainsDataWithoutPluginKeyBounds) {
    EXPECT_TRUE(General2dAssetDeclaration<Material2d<NoHashKey>>);
    EXPECT_TRUE(General2dAssetDeclaration<Material2d<NoEqualityKey>>);
    EXPECT_TRUE(General2dAssetDeclaration<Material2d<std::unique_ptr<int>>>);
    EXPECT_TRUE(General2dAssetDeclaration<Material2d<NonDefaultKey>>);
    EXPECT_TRUE(Prepared2dRenderAsset<Material2d<NoHashKey>>);
    EXPECT_TRUE(Prepared2dRenderAsset<Material2d<NoEqualityKey>>);
    EXPECT_TRUE(Prepared2dRenderAsset<Material2d<std::unique_ptr<int>>>);
    EXPECT_TRUE(Prepared2dRenderAsset<Material2d<NonDefaultKey>>);
}
TEST(MaterialPluginConstraints, MaterialKeyHashRequiresOnlyHashableData) {
    EXPECT_FALSE(Material2dKeyHash<Material2d<NoHashKey>>);
    EXPECT_TRUE(Material2dKeyHash<Material2d<NoEqualityKey>>);
    EXPECT_TRUE(Material2dKeyHash<Material2d<std::unique_ptr<int>>>);
    EXPECT_TRUE(Material2dKeyHash<Material2d<NonDefaultKey>>);
}
TEST(MaterialPluginConstraints, GeneralBindingsDoNotAcquirePluginKeyRequirements) {
    EXPECT_TRUE(rr::AsBindGroupImpl<Material3d<NoHashKey>>);
    EXPECT_TRUE(rr::AsBindGroupImpl<Material2d<NoEqualityKey>>);
    EXPECT_TRUE(rr::AsBindGroupImpl<Material3d<std::unique_ptr<int>>>);
}
TEST(MaterialPluginConstraints, PipelineSpecializationHasTheNativeKeyBounds) {
    EXPECT_FALSE(epix::render::SpecializedMeshPipeline<sr::Material2dPipeline<Material2d<NoHashKey>>>);
    EXPECT_FALSE(epix::render::SpecializedMeshPipeline<sr::Material2dPipeline<Material2d<NoEqualityKey>>>);
    EXPECT_FALSE(epix::render::SpecializedMeshPipeline<sr::Material2dPipeline<Material2d<std::unique_ptr<int>>>>);
    EXPECT_TRUE(epix::render::SpecializedMeshPipeline<sr::Material2dPipeline<Material2d<NonDefaultKey>>>);
}
TEST(MaterialPluginConstraints, SpecializationSystemHasTheNativeKeyBounds) {
    EXPECT_FALSE(Specialize2dSystemDeclaration<Material2d<NoHashKey>>);
    EXPECT_FALSE(Specialize2dSystemDeclaration<Material2d<NoEqualityKey>>);
    EXPECT_FALSE(Specialize2dSystemDeclaration<Material2d<std::unique_ptr<int>>>);
    EXPECT_TRUE(Specialize2dSystemDeclaration<Material2d<NonDefaultKey>>);
}
TEST(MaterialPluginConstraints, QueueSystemHasTheNativeKeyBounds) {
    EXPECT_FALSE(Queue2dSystemDeclaration<Material2d<NoHashKey>>);
    EXPECT_FALSE(Queue2dSystemDeclaration<Material2d<NoEqualityKey>>);
    EXPECT_FALSE(Queue2dSystemDeclaration<Material2d<std::unique_ptr<int>>>);
    EXPECT_TRUE(Queue2dSystemDeclaration<Material2d<NonDefaultKey>>);
}
TEST(MaterialPluginConstraints, KeysNeedNeitherDefaultConstructionNorNonthrowingHashing) {
    static_assert(!std::default_initializable<NonDefaultKey>);
    static_assert(!std::is_nothrow_invocable_v<std::hash<NonDefaultKey>, const NonDefaultKey&>);
    EXPECT_TRUE(AddablePbrPlugin<Material3d<NonDefaultKey>>);
    EXPECT_TRUE(AddableSpritePlugin<Material2d<NonDefaultKey>>);
}
TEST(MaterialPluginConstraints, MaterialOnlySystemsRejectInvalidMaterialsAtTheirDeclarations) {
    EXPECT_FALSE(Init2dSystemDeclaration<NoClone2d>);
    EXPECT_FALSE(Check2dSystemDeclaration<NoClone2d>);
    EXPECT_FALSE(Extract2dSystemDeclaration<NoClone2d>);
    EXPECT_FALSE(Extract2dTicksDeclaration<NoClone2d>);
    EXPECT_FALSE(Init2dSystemDeclaration<WrongShader2d>);
    EXPECT_FALSE(Check2dSystemDeclaration<WrongShader2d>);
    EXPECT_FALSE(Extract2dSystemDeclaration<WrongShader2d>);
    EXPECT_FALSE(Extract2dTicksDeclaration<WrongShader2d>);
}
TEST(MaterialPluginConstraints, MaterialOnlySystemsRetainDataWithoutPluginKeyBounds) {
    EXPECT_TRUE(Init2dSystemDeclaration<Material2d<NoHashKey>>);
    EXPECT_TRUE(Check2dSystemDeclaration<Material2d<NoHashKey>>);
    EXPECT_TRUE(Extract2dSystemDeclaration<Material2d<NoHashKey>>);
    EXPECT_TRUE(Extract2dTicksDeclaration<Material2d<NoHashKey>>);
    EXPECT_TRUE(Init2dSystemDeclaration<Material2d<std::unique_ptr<int>>>);
    EXPECT_TRUE(Check2dSystemDeclaration<Material2d<std::unique_ptr<int>>>);
    EXPECT_TRUE(Extract2dSystemDeclaration<Material2d<std::unique_ptr<int>>>);
    EXPECT_TRUE(Extract2dTicksDeclaration<Material2d<std::unique_ptr<int>>>);
}
TEST(MaterialPluginConstraints, DrawCommandsRequireOnlyTheNativeMaterialBounds) {
    EXPECT_FALSE(Material2dDrawCommand<NoClone2d>);
    EXPECT_FALSE(Material2dDrawCommand<WrongShader2d>);
    EXPECT_TRUE(Material2dDrawCommand<Material2d<NoHashKey>>);
    EXPECT_TRUE(Material2dDrawCommand<Material2d<std::unique_ptr<int>>>);
}
TEST(MaterialPluginConstraints, ValidPluginsInstantiateAndInstallTheRealRegistrationBodies) {
    epix::task::IoTaskPool::get_or_init(epix::task::TaskPoolBuilder{}.num_threads(2).build());
    auto app = epix::app::App::create();
    app.add_plugins(epix::assets::AssetPlugin{},
                    pbr::MaterialPlugin<Material3d<NonDefaultKey>>{},
                    sr::Material2dPlugin<Material2d<NonDefaultKey>>{});
    EXPECT_TRUE(app.world().get_resource<epix::assets::Assets<Material3d<NonDefaultKey>>>());
    EXPECT_TRUE(app.world().get_resource<epix::assets::Assets<Material2d<NonDefaultKey>>>());
    EXPECT_TRUE(app.world().get_resource<pbr::EntitiesNeedingSpecialization<Material3d<NonDefaultKey>>>());
    EXPECT_TRUE(app.world().get_resource<sr::EntitiesNeedingSpecialization<Material2d<NonDefaultKey>>>());
}
}
