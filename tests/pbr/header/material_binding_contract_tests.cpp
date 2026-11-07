#include <gtest/gtest.h>

#include <epix/app.hpp>
#include <epix/pbr/material.hpp>
#include <memory>
#include <tuple>

namespace rr  = epix::render::render_resource;
namespace pbr = epix::pbr;
namespace {
int support_queries = 0;
struct TraitOptInMaterial : pbr::Material<TraitOptInMaterial> {};
struct DeviceAwareBinding {};
struct BadParamBinding {};
struct WrongLayoutBinding {};
struct WrongFactoryBinding {};
struct MissingModeBinding {};
struct MissingDeviceBinding {};
struct ResourceParamBinding {};
struct MoveOnlyDataBinding {};
struct NoTraitMaterial : pbr::Material<NoTraitMaterial> {};
}  // namespace

template <>
struct epix::render::render_resource::AsBindGroup<TraitOptInMaterial> : AsBindGroupBase {
    using Data  = std::monostate;
    using Param = std::tuple<>;
    static constexpr std::string_view label() { return "trait-only-bindless-opt-in"; }
    static std::vector<wgpu::BindGroupLayoutEntry> layout_entries(const wgpu::Device&, bool) { return {}; }
    static Data bind_group_data(const TraitOptInMaterial&) { return {}; }
    static std::expected<UnpreparedBindGroup, AsBindGroupError> unprepared_bind_group(
        const wgpu::Device&, const wgpu::BindGroupLayout&, const TraitOptInMaterial&, Param&, bool) {
        return UnpreparedBindGroup{};
    }
    static std::optional<BindlessSlabResourceLimit> bindless_slot_count() {
        return BindlessSlabResourceLimit{.custom = 2};
    }
    static bool bindless_supported(const wgpu::Device&) {
        ++support_queries;
        return true;
    }
    static std::optional<BindlessDescriptor> bindless_descriptor() { return BindlessDescriptor{}; }
};

template <>
struct epix::render::render_resource::AsBindGroup<DeviceAwareBinding> : AsBindGroupBase {
    using Data  = std::monostate;
    using Param = std::tuple<>;
    static constexpr std::string_view label() { return "device-aware-native-shape"; }
    static std::vector<wgpu::BindGroupLayoutEntry> layout_entries(const wgpu::Device&, bool) { return {}; }
    static Data bind_group_data(const DeviceAwareBinding&) { return {}; }
    static std::expected<UnpreparedBindGroup, AsBindGroupError> unprepared_bind_group(
        const wgpu::Device&, const wgpu::BindGroupLayout&, const DeviceAwareBinding&, Param&, bool) {
        return UnpreparedBindGroup{};
    }
};

namespace {
static_assert(rr::AsBindGroupImpl<TraitOptInMaterial>);

TEST(AsBindGroupContractRepro, TraitOnlyOptInIsTheMaterialSelectorsSource) {
    support_queries = 0;
    // No GPU API is called: this specialization records the selector's dispatch.
    EXPECT_TRUE(pbr::material_uses_bindless_resources<TraitOptInMaterial>(wgpu::Device{}));
    EXPECT_EQ(support_queries, 1);
    ASSERT_TRUE(TraitOptInMaterial::bindless_slot_count());
    EXPECT_EQ(TraitOptInMaterial::bindless_slot_count()->resolve(), 2u);
    EXPECT_TRUE(TraitOptInMaterial::bindless_supported(wgpu::Device{}));
    EXPECT_EQ(support_queries, 2);
}

TEST(AsBindGroupContractRepro, NativeDeviceAndForceFlagSignaturesSatisfyTheConcept) {
    EXPECT_TRUE(rr::AsBindGroupImpl<DeviceAwareBinding>);
}
}  // namespace

template <typename C, typename P = std::tuple<>, typename D = std::monostate>
struct NativeBindingShape : rr::AsBindGroupBase {
    using Data  = D;
    using Param = P;
    static constexpr std::string_view label() { return "native-binding-shape"; }
    static std::vector<wgpu::BindGroupLayoutEntry> layout_entries(const wgpu::Device&, bool) { return {}; }
    static Data bind_group_data(const C&) { return {}; }
    static std::expected<rr::UnpreparedBindGroup, rr::AsBindGroupError> unprepared_bind_group(
        const wgpu::Device&, const wgpu::BindGroupLayout&, const C&, Param&, bool) {
        return rr::UnpreparedBindGroup{};
    }
};

template <>
struct epix::render::render_resource::AsBindGroup<BadParamBinding>
    : NativeBindingShape<BadParamBinding, std::tuple<int>> {};
template <>
struct epix::render::render_resource::AsBindGroup<ResourceParamBinding>
    : NativeBindingShape<ResourceParamBinding, std::tuple<epix::ecs::Res<int>>> {};
template <>
struct epix::render::render_resource::AsBindGroup<MoveOnlyDataBinding>
    : NativeBindingShape<MoveOnlyDataBinding, std::tuple<>, std::unique_ptr<int>> {};
template <>
struct epix::render::render_resource::AsBindGroup<WrongLayoutBinding> : NativeBindingShape<WrongLayoutBinding> {
    static int layout_entries(const wgpu::Device&, bool) { return 0; }
};
template <>
struct epix::render::render_resource::AsBindGroup<WrongFactoryBinding> : NativeBindingShape<WrongFactoryBinding> {
    static int unprepared_bind_group(
        const wgpu::Device&, const wgpu::BindGroupLayout&, const WrongFactoryBinding&, Param&, bool) {
        return 0;
    }
};
template <>
struct epix::render::render_resource::AsBindGroup<MissingModeBinding> : NativeBindingShape<MissingModeBinding> {
    static std::expected<rr::UnpreparedBindGroup, rr::AsBindGroupError> unprepared_bind_group(
        const wgpu::Device&, const wgpu::BindGroupLayout&, const MissingModeBinding&, Param&) {
        return rr::UnpreparedBindGroup{};
    }
};
template <>
struct epix::render::render_resource::AsBindGroup<MissingDeviceBinding> : NativeBindingShape<MissingDeviceBinding> {
    static std::vector<wgpu::BindGroupLayoutEntry> layout_entries() { return {}; }
};

template <typename M>
concept SelectableMaterial = requires(const wgpu::Device& device) {
    { pbr::material_uses_bindless_resources<M>(device) } -> std::same_as<bool>;
};
static_assert(rr::AsBindGroupImpl<DeviceAwareBinding>);
static_assert(rr::AsBindGroupImpl<ResourceParamBinding>);
static_assert(rr::AsBindGroupImpl<MoveOnlyDataBinding>);
static_assert(!rr::AsBindGroupImpl<BadParamBinding>);
static_assert(!rr::AsBindGroupImpl<WrongLayoutBinding>);
static_assert(!rr::AsBindGroupImpl<WrongFactoryBinding>);
static_assert(!rr::AsBindGroupImpl<MissingModeBinding>);
static_assert(!rr::AsBindGroupImpl<MissingDeviceBinding>);
static_assert(SelectableMaterial<TraitOptInMaterial>);
static_assert(!SelectableMaterial<NoTraitMaterial>);
static_assert(!SelectableMaterial<DeviceAwareBinding>);

namespace {
template <unsigned Slots, bool Supported>
struct PolicyMaterial : pbr::Material<PolicyMaterial<Slots, Supported>> {
    static inline unsigned support_queries = 0;
    static inline unsigned descriptor_queries = 0;
    static inline unsigned layout_queries = 0;
    static inline bool last_force_no_bindless = true;
    static inline const wgpu::Device* last_layout_device = nullptr;

    static void reset() {
        support_queries = descriptor_queries = layout_queries = 0;
        last_force_no_bindless = true;
        last_layout_device = nullptr;
    }
};

struct InheritedSupportMaterial : pbr::Material<InheritedSupportMaterial> {};

struct ConflictingClassMaterial : pbr::Material<ConflictingClassMaterial> {
    static inline unsigned class_queries = 0;
    static std::optional<rr::BindlessSlabResourceLimit> bindless_slot_count() {
        ++class_queries;
        return std::nullopt;
    }
    static bool bindless_supported(const wgpu::Device&) {
        ++class_queries;
        return false;
    }
    static std::optional<rr::BindlessDescriptor> bindless_descriptor() {
        ++class_queries;
        return std::nullopt;
    }
};
}  // namespace

template <unsigned Slots, bool Supported>
struct epix::render::render_resource::AsBindGroup<PolicyMaterial<Slots, Supported>>
    : NativeBindingShape<PolicyMaterial<Slots, Supported>> {
    using Material = PolicyMaterial<Slots, Supported>;
    static std::optional<BindlessSlabResourceLimit> bindless_slot_count() {
        if constexpr (Slots == 0) return std::nullopt;
        return BindlessSlabResourceLimit{.custom = Slots};
    }
    static bool bindless_supported(const wgpu::Device&) {
        ++Material::support_queries;
        return Supported;
    }
    static std::optional<BindlessDescriptor> bindless_descriptor() {
        ++Material::descriptor_queries;
        // No buffers or other GPU resources: registration is entirely CPU-side.
        return BindlessDescriptor{};
    }
    static std::vector<wgpu::BindGroupLayoutEntry> layout_entries(const wgpu::Device& device, bool force) {
        ++Material::layout_queries;
        Material::last_layout_device = &device;
        Material::last_force_no_bindless = force;
        return {};
    }
};

template <>
struct epix::render::render_resource::AsBindGroup<InheritedSupportMaterial>
    : NativeBindingShape<InheritedSupportMaterial> {
    static std::optional<BindlessSlabResourceLimit> bindless_slot_count() {
        return BindlessSlabResourceLimit{.custom = 3};
    }
    static std::optional<BindlessDescriptor> bindless_descriptor() { return BindlessDescriptor{}; }
};

template <>
struct epix::render::render_resource::AsBindGroup<ConflictingClassMaterial>
    : NativeBindingShape<ConflictingClassMaterial> {
    static std::optional<BindlessSlabResourceLimit> bindless_slot_count() {
        return BindlessSlabResourceLimit{.custom = 2};
    }
    static bool bindless_supported(const wgpu::Device&) { return true; }
    static std::optional<BindlessDescriptor> bindless_descriptor() { return BindlessDescriptor{}; }
};

namespace {
template <typename M>
concept AllocatorRegistrable = requires { &pbr::add_material_bind_group_allocator<M>; };
static_assert(AllocatorRegistrable<TraitOptInMaterial>);
static_assert(!AllocatorRegistrable<NoTraitMaterial>);
static_assert(!AllocatorRegistrable<DeviceAwareBinding>);

template <typename M>
void register_allocator(epix::app::App& app) {
    app.world_mut().init_resource<wgpu::Device>();
    app.world_mut().init_resource<pbr::MaterialBindGroupAllocators>();
    app.add_systems(epix::app::Startup, epix::ecs::into(pbr::add_material_bind_group_allocator<M>));
    ASSERT_TRUE(app.run_schedule(epix::app::Startup));
}

TEST(MaterialBindingContracts, NoOptInDoesNotQuerySupport) {
    using M = PolicyMaterial<0, true>;
    M::reset();
    EXPECT_FALSE(pbr::material_uses_bindless_resources<M>(wgpu::Device{}));
    EXPECT_EQ(M::support_queries, 0u);
}

TEST(MaterialBindingContracts, OneSlotQueriesSupportButDoesNotSelectBindless) {
    using M = PolicyMaterial<1, true>;
    M::reset();
    EXPECT_FALSE(pbr::material_uses_bindless_resources<M>(wgpu::Device{}));
    EXPECT_EQ(M::support_queries, 1u);
}

TEST(MaterialBindingContracts, UnsupportedOptInDoesNotSelectBindless) {
    using M = PolicyMaterial<2, false>;
    M::reset();
    EXPECT_FALSE(pbr::material_uses_bindless_resources<M>(wgpu::Device{}));
    EXPECT_EQ(M::support_queries, 1u);
}

TEST(MaterialBindingContracts, ConflictingClassMembersCannotOverrideTheBindingTrait) {
    ConflictingClassMaterial::class_queries = 0;
    EXPECT_TRUE(pbr::material_uses_bindless_resources<ConflictingClassMaterial>(wgpu::Device{}));
    EXPECT_EQ(ConflictingClassMaterial::class_queries, 0u);
}

TEST(MaterialBindingContracts, AllocatorRegistrationUsesTheRealSystemAndTraitMetadata) {
    using M = PolicyMaterial<2, true>;
    M::reset();
    auto app = epix::app::App::create();
    register_allocator<M>(app);
    const auto* allocator = app.world().resource<pbr::MaterialBindGroupAllocators>().get(epix::meta::type_id<M>());
    ASSERT_NE(allocator, nullptr);
    const auto* bindless = std::get_if<pbr::MaterialBindGroupBindlessAllocator>(&allocator->value);
    ASSERT_NE(bindless, nullptr);
    EXPECT_EQ(bindless->slab_capacity, 2u);
    EXPECT_TRUE(bindless->fallback_buffers.empty());
    EXPECT_TRUE(bindless->slabs.empty());
    EXPECT_EQ(M::descriptor_queries, 1u);
    EXPECT_EQ(M::layout_queries, 1u);
    EXPECT_FALSE(M::last_force_no_bindless);
    EXPECT_EQ(M::last_layout_device, &app.world().resource<wgpu::Device>());
}

TEST(MaterialBindingContracts, AllocatorRegistrationRetainsTheInheritedNativeSupportDefault) {
    auto app = epix::app::App::create();
    register_allocator<InheritedSupportMaterial>(app);
    const auto* allocator = app.world().resource<pbr::MaterialBindGroupAllocators>()
                                .get(epix::meta::type_id<InheritedSupportMaterial>());
    ASSERT_NE(allocator, nullptr);
    const auto* bindless = std::get_if<pbr::MaterialBindGroupBindlessAllocator>(&allocator->value);
    ASSERT_NE(bindless, nullptr);
    EXPECT_EQ(bindless->slab_capacity, 3u);
}

TEST(MaterialBindingContracts, AllocatorRegistrationIgnoresConflictingClassDefaults) {
    ConflictingClassMaterial::class_queries = 0;
    auto app = epix::app::App::create();
    register_allocator<ConflictingClassMaterial>(app);
    const auto* allocator = app.world().resource<pbr::MaterialBindGroupAllocators>()
                                .get(epix::meta::type_id<ConflictingClassMaterial>());
    ASSERT_NE(allocator, nullptr);
    const auto* bindless = std::get_if<pbr::MaterialBindGroupBindlessAllocator>(&allocator->value);
    ASSERT_NE(bindless, nullptr);
    EXPECT_EQ(bindless->slab_capacity, 2u);
    EXPECT_EQ(ConflictingClassMaterial::class_queries, 0u);
}

TEST(MaterialBindingContracts, NonBindlessRegistrationsDoNotRequestDescriptorsOrReplaceOtherTypes) {
    using NoOptIn = PolicyMaterial<0, true>;
    using Single = PolicyMaterial<1, true>;
    using Unsupported = PolicyMaterial<2, false>;
    NoOptIn::reset();
    Single::reset();
    Unsupported::reset();
    auto app = epix::app::App::create();
    register_allocator<NoOptIn>(app);
    register_allocator<Single>(app);
    register_allocator<Unsupported>(app);
    const auto& registry = app.world().resource<pbr::MaterialBindGroupAllocators>();
    EXPECT_EQ(registry.allocators.size(), 3u);
    const auto non_bindless = [&]<typename M> {
        const auto* allocator = registry.get(epix::meta::type_id<M>());
        ASSERT_NE(allocator, nullptr);
        EXPECT_TRUE(std::holds_alternative<pbr::MaterialBindGroupNonBindlessAllocator>(allocator->value));
        EXPECT_EQ(M::descriptor_queries, 0u);
        EXPECT_FALSE(M::last_force_no_bindless);
        EXPECT_EQ(M::last_layout_device, &app.world().resource<wgpu::Device>());
    };
    non_bindless.template operator()<NoOptIn>();
    non_bindless.template operator()<Single>();
    non_bindless.template operator()<Unsupported>();
}
}  // namespace
