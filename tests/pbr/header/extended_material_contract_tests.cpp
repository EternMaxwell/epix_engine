#include <epix/pbr/extended_material.hpp>
#include <epix/pbr/material_plugin.hpp>
#include <gtest/gtest.h>

#include <array>
#include <stdexcept>

namespace extended_contract {
namespace pbr = epix::pbr;
namespace rr = epix::render::render_resource;
namespace render = epix::render;
namespace mesh = epix::mesh;
namespace ecs = epix::ecs;
namespace shader = epix::shader;

struct State {
    std::optional<rr::BindlessSlabResourceLimit> slots;
    bool supported = true;
    std::optional<rr::BindlessDescriptor> descriptor;
    std::optional<rr::AsBindGroupError> error;
    std::vector<wgpu::BindGroupLayoutEntry> entries;
    std::vector<std::uint32_t> resources;
    std::vector<bool> preparation_force;
    std::vector<bool> layout_force;
    int descriptor_calls = 0;
    int slot_calls = 0;
    int support_calls = 0;
};
inline State base_state, extension_state;
inline std::vector<int> calls;
inline std::array<shader::ShaderRef, 6> base_shaders, extension_shaders;
inline std::array<int, 6> base_shader_calls{};
inline int base_alpha_calls = 0;
inline std::optional<render::AlphaMode> extension_alpha;
inline bool base_prepass = false, base_shadows = false, extension_prepass = true, extension_shadows = true;
inline bool fail_base = false, fail_extension = false;
inline int base_specialization_data = 0, extension_specialization_data = 0;
inline pbr::MeshPipelineKey base_key_seen{}, extension_key_seen{};
inline const mesh::MeshVertexBufferLayout* base_layout_seen = nullptr;
inline const mesh::MeshVertexBufferLayout* extension_layout_seen = nullptr;
inline const pbr::MaterialPipeline* base_pipeline_seen = nullptr;
inline epix::assets::AssetId<shader::Shader> extension_pipeline_shader;
inline std::vector<int> nested_values;
inline bool throw_specialization = false;

inline render::SpecializedMeshPipelineError failure(int id) {
    return mesh::MissingVertexAttributeError{.pipeline_type = "extended material contract",
        .id = mesh::MeshVertexAttributeId{static_cast<std::uint64_t>(id)}, .name = "deliberate failure"};
}

struct Base : pbr::Material<Base> {
    int data = 7;
    float bias = 2.5f;
    static shader::ShaderRef hook(std::size_t n) { ++base_shader_calls[n]; return base_shaders[n]; }
    static shader::ShaderRef vertex_shader() { return hook(0); }
    static shader::ShaderRef fragment_shader() { return hook(1); }
    static shader::ShaderRef prepass_vertex_shader() { return hook(2); }
    static shader::ShaderRef prepass_fragment_shader() { return hook(3); }
    static shader::ShaderRef deferred_vertex_shader() { return hook(4); }
    static shader::ShaderRef deferred_fragment_shader() { return hook(5); }
    render::AlphaMode alpha_mode() const { ++base_alpha_calls; return render::AlphaMode::mask(.37f); }
    pbr::OpaqueRendererMethod opaque_render_method() const { return pbr::OpaqueRendererMethod::Deferred; }
    float depth_bias() const { return bias; }
    bool reads_view_transmission_texture() const { return true; }
    static bool enable_prepass() { return base_prepass; }
    static bool enable_shadows() { return base_shadows; }
    static std::expected<void, render::SpecializedMeshPipelineError> specialize(
        const pbr::MaterialPipeline&, render::RenderPipelineDescriptor&,
        const mesh::MeshVertexBufferLayoutRef&, pbr::MaterialPipelineKey<Base>);
    void visit_dependencies(epix::utils::function_ref<void(epix::assets::UntypedAssetId)>) const {
        throw std::runtime_error("base dependency visitor must not be forwarded");
    }
};
struct Extension : pbr::MaterialExtension<Extension> {
    int data = 11;
    static shader::ShaderRef vertex_shader() { return extension_shaders[0]; }
    static shader::ShaderRef fragment_shader() { return extension_shaders[1]; }
    static shader::ShaderRef prepass_vertex_shader() { return extension_shaders[2]; }
    static shader::ShaderRef prepass_fragment_shader() { return extension_shaders[3]; }
    static shader::ShaderRef deferred_vertex_shader() { return extension_shaders[4]; }
    static shader::ShaderRef deferred_fragment_shader() { return extension_shaders[5]; }
    static std::optional<render::AlphaMode> alpha_mode() { return extension_alpha; }
    static bool enable_prepass() { return extension_prepass; }
    static bool enable_shadows() { return extension_shadows; }
    static std::expected<void, render::SpecializedMeshPipelineError> specialize(
        const pbr::MaterialExtensionPipeline&, render::RenderPipelineDescriptor&,
        const mesh::MeshVertexBufferLayoutRef&, pbr::MaterialExtensionKey<Extension>);
    void visit_dependencies(epix::utils::function_ref<void(epix::assets::UntypedAssetId)>) const {
        throw std::runtime_error("extension dependency visitor must not be forwarded");
    }
};
struct Plain : pbr::MaterialExtension<Plain> {};

template <typename C, typename D = int, typename P = std::tuple<>>
struct Binding : rr::AsBindGroupBase {
    using Data = D;
    using Param = P;
    static State& state() {
        if constexpr (std::same_as<C, Base>) return base_state;
        else return extension_state;
    }
    static std::string_view label() {
        if constexpr (std::same_as<C, Base>) return "base label";
        else return "extension label";
    }
    static std::optional<rr::BindlessSlabResourceLimit> bindless_slot_count() {
        ++state().slot_calls; return state().slots;
    }
    static bool bindless_supported(const wgpu::Device&) { ++state().support_calls; return state().supported; }
    static std::optional<rr::BindlessDescriptor> bindless_descriptor() {
        ++state().descriptor_calls; return state().descriptor;
    }
    static Data bind_group_data(const C& component) {
        if constexpr (requires { component.data; }) return Data{component.data};
        else return Data{19};
    }
    static std::vector<wgpu::BindGroupLayoutEntry> layout_entries(const wgpu::Device&, bool force) {
        state().layout_force.push_back(force); return state().entries;
    }
    static std::expected<rr::UnpreparedBindGroup, rr::AsBindGroupError> unprepared_bind_group(
        const wgpu::Device&, const wgpu::BindGroupLayout&, const C&, Param&, bool force) {
        state().preparation_force.push_back(force);
        calls.push_back(std::same_as<C, Base> ? 1 : 2);
        if (state().error) return std::unexpected(*state().error);
        rr::UnpreparedBindGroup result;
        for (auto binding : state().resources)
            result.bindings.push_back(binding, rr::OwnedData{std::vector<std::byte>{std::byte(binding & 255)}});
        return result;
    }
};

// Bad hooks are otherwise fully bind-group-compatible, isolating declaration constraints.
struct WrongShader : pbr::MaterialExtension<WrongShader> { static int fragment_shader() { return 0; } };
struct WrongAlpha : pbr::MaterialExtension<WrongAlpha> { static render::AlphaMode alpha_mode() { return {}; } };
struct MemberAlpha : pbr::MaterialExtension<MemberAlpha> { std::optional<render::AlphaMode> alpha_mode() const { return {}; } };
struct WrongFlag : pbr::MaterialExtension<WrongFlag> { static int enable_prepass() { return 1; } };
struct WrongShadows : pbr::MaterialExtension<WrongShadows> { static int enable_shadows() { return 1; } };
template <int N> struct WrongHook : pbr::MaterialExtension<WrongHook<N>> {
    static auto vertex_shader() { if constexpr (N == 0) return 0; else return shader::ShaderRef{}; }
    static auto fragment_shader() { if constexpr (N == 1) return 0; else return shader::ShaderRef{}; }
    static auto prepass_vertex_shader() { if constexpr (N == 2) return 0; else return shader::ShaderRef{}; }
    static auto prepass_fragment_shader() { if constexpr (N == 3) return 0; else return shader::ShaderRef{}; }
    static auto deferred_vertex_shader() { if constexpr (N == 4) return 0; else return shader::ShaderRef{}; }
    static auto deferred_fragment_shader() { if constexpr (N == 5) return 0; else return shader::ShaderRef{}; }
};
struct WrongSpecialize : pbr::MaterialExtension<WrongSpecialize> {
    static void specialize(const pbr::MaterialExtensionPipeline&, render::RenderPipelineDescriptor&,
                           const mesh::MeshVertexBufferLayoutRef&, pbr::MaterialExtensionKey<WrongSpecialize>);
};
struct NoBinding : pbr::MaterialExtension<NoBinding> {};
struct WrongParam : pbr::MaterialExtension<WrongParam> {};
struct WrongDataFactory : pbr::MaterialExtension<WrongDataFactory> {};
struct WrongPreparedFactory : pbr::MaterialExtension<WrongPreparedFactory> {};
struct NoTrait {};
struct MoveOnly : pbr::MaterialExtension<MoveOnly> {
    MoveOnly() = default;
    MoveOnly(MoveOnly&&) = default;
    MoveOnly& operator=(MoveOnly&&) = default;
    MoveOnly(const MoveOnly&) = delete;
};
struct NoKeyData { explicit NoKeyData(int n) : n(n) {} int n; };
struct NoKey : pbr::MaterialExtension<NoKey> {};
struct NonDefault : pbr::MaterialExtension<NonDefault> { explicit NonDefault(int) {} };
struct NestedBase : pbr::Material<NestedBase> {};
struct NestedExtension : pbr::MaterialExtension<NestedExtension> {};
struct Counter { int value = 0; };

struct ThrowingData {
    int value;
    static inline std::vector<int> order;
    static inline int throw_equal = -1, throw_hash = -1;
    bool operator==(const ThrowingData& other) const {
        order.push_back(value);
        if (value == throw_equal) throw std::runtime_error("equality");
        return value == other.value;
    }
};
}  // namespace extended_contract

template <> struct std::hash<extended_contract::ThrowingData> {
    std::size_t operator()(const extended_contract::ThrowingData& data) const {
        extended_contract::ThrowingData::order.push_back(data.value);
        if (data.value == extended_contract::ThrowingData::throw_hash) throw std::runtime_error("hash");
        return std::hash<int>{}(data.value);
    }
};

namespace epix::render::render_resource {
template <> struct AsBindGroup<extended_contract::Base> : extended_contract::Binding<extended_contract::Base> {};
template <> struct AsBindGroup<extended_contract::Extension> : extended_contract::Binding<extended_contract::Extension> {};
template <> struct AsBindGroup<extended_contract::Plain> : extended_contract::Binding<extended_contract::Plain> {};
template <> struct AsBindGroup<extended_contract::WrongShader> : extended_contract::Binding<extended_contract::WrongShader> {};
template <> struct AsBindGroup<extended_contract::WrongAlpha> : extended_contract::Binding<extended_contract::WrongAlpha> {};
template <> struct AsBindGroup<extended_contract::MemberAlpha> : extended_contract::Binding<extended_contract::MemberAlpha> {};
template <> struct AsBindGroup<extended_contract::WrongFlag> : extended_contract::Binding<extended_contract::WrongFlag> {};
template <> struct AsBindGroup<extended_contract::WrongShadows> : extended_contract::Binding<extended_contract::WrongShadows> {};
template <int N> struct AsBindGroup<extended_contract::WrongHook<N>> : extended_contract::Binding<extended_contract::WrongHook<N>> {};
template <> struct AsBindGroup<extended_contract::WrongSpecialize> : extended_contract::Binding<extended_contract::WrongSpecialize> {};
template <> struct AsBindGroup<extended_contract::NoTrait> : extended_contract::Binding<extended_contract::NoTrait> {};
template <> struct AsBindGroup<extended_contract::WrongParam> : extended_contract::Binding<extended_contract::WrongParam, int, int> {};
template <> struct AsBindGroup<extended_contract::WrongDataFactory> : extended_contract::Binding<extended_contract::WrongDataFactory> {
    static float bind_group_data(const extended_contract::WrongDataFactory&) { return 0; }
};
template <> struct AsBindGroup<extended_contract::WrongPreparedFactory> : extended_contract::Binding<extended_contract::WrongPreparedFactory> {
    static void as_bind_group(const wgpu::Device&, const wgpu::BindGroupLayout&,
                              const extended_contract::WrongPreparedFactory&, Param&) {}
};
template <> struct AsBindGroup<extended_contract::MoveOnly> : extended_contract::Binding<extended_contract::MoveOnly> {};
template <> struct AsBindGroup<extended_contract::NoKey> : extended_contract::Binding<extended_contract::NoKey, extended_contract::NoKeyData> {};
template <> struct AsBindGroup<extended_contract::NonDefault> : extended_contract::Binding<extended_contract::NonDefault> {};
template <> struct AsBindGroup<extended_contract::NestedBase>
    : extended_contract::Binding<extended_contract::NestedBase, int,
        std::tuple<ecs::Res<extended_contract::Counter>, ecs::Local<int>>> {
    static std::expected<UnpreparedBindGroup, AsBindGroupError> unprepared_bind_group(
        const wgpu::Device&, const wgpu::BindGroupLayout&, const extended_contract::NestedBase&, Param& param, bool) {
        auto& [counter, local] = param;
        extended_contract::nested_values.push_back(counter->value + ++*local);
        return UnpreparedBindGroup{};
    }
};
template <> struct AsBindGroup<extended_contract::NestedExtension>
    : extended_contract::Binding<extended_contract::NestedExtension, int, std::tuple<ecs::Local<unsigned>>> {
    static std::expected<UnpreparedBindGroup, AsBindGroupError> unprepared_bind_group(
        const wgpu::Device&, const wgpu::BindGroupLayout&, const extended_contract::NestedExtension&, Param& param, bool) {
        extended_contract::nested_values.push_back(100 + ++*std::get<0>(param));
        return UnpreparedBindGroup{};
    }
};
}  // namespace epix::render::render_resource

namespace extended_contract {
using Combined = pbr::ExtendedMaterial<Base, Extension>;
using Group = rr::AsBindGroup<Combined>;
using Nested = pbr::ExtendedMaterial<NestedBase, NestedExtension>;
using NestedParam = rr::AsBindGroup<Nested>::Param;
template <typename B, typename E>
concept CanExtend = requires { typename pbr::ExtendedMaterial<B, E>; };
template <typename M>
concept CanAttach = requires(pbr::MaterialPlugin<M> plugin, epix::app::App& app) { plugin.attach(app); };

static_assert(pbr::MaterialExtensionImpl<Plain>);
static_assert(pbr::MaterialExtensionImpl<Extension>);
static_assert(!pbr::MaterialExtensionImpl<Base>);
static_assert(!pbr::MaterialExtensionImpl<WrongShader>);
static_assert(!pbr::MaterialExtensionImpl<WrongAlpha>);
static_assert(!pbr::MaterialExtensionImpl<MemberAlpha>);
static_assert(!pbr::MaterialExtensionImpl<WrongFlag>);
static_assert(!pbr::MaterialExtensionImpl<WrongShadows>);
static_assert(!pbr::MaterialExtensionImpl<WrongHook<0>>);
static_assert(!pbr::MaterialExtensionImpl<WrongHook<1>>);
static_assert(!pbr::MaterialExtensionImpl<WrongHook<2>>);
static_assert(!pbr::MaterialExtensionImpl<WrongHook<3>>);
static_assert(!pbr::MaterialExtensionImpl<WrongHook<4>>);
static_assert(!pbr::MaterialExtensionImpl<WrongHook<5>>);
static_assert(!pbr::MaterialExtensionImpl<WrongSpecialize>);
static_assert(!pbr::MaterialExtensionImpl<NoBinding>);
static_assert(!pbr::MaterialExtensionImpl<NoTrait>);
static_assert(!pbr::MaterialExtensionImpl<MoveOnly>);
static_assert(!pbr::MaterialExtensionImpl<WrongParam>);
static_assert(!pbr::MaterialExtensionImpl<WrongDataFactory>);
static_assert(!pbr::MaterialExtensionImpl<WrongPreparedFactory>);
static_assert(CanExtend<Base, Extension>);
static_assert(!CanExtend<Base, WrongShader>);
static_assert(!CanExtend<Base, WrongAlpha>);
static_assert(!CanExtend<Base, MemberAlpha>);
static_assert(!CanExtend<Base, WrongFlag>);
static_assert(!CanExtend<Base, WrongShadows>);
static_assert(!CanExtend<Base, WrongParam>);
static_assert(!CanExtend<Base, WrongDataFactory>);
static_assert(!CanExtend<Base, WrongPreparedFactory>);
static_assert(!CanExtend<Base, WrongHook<0>>);
static_assert(!CanExtend<Base, WrongHook<1>>);
static_assert(!CanExtend<Base, WrongHook<2>>);
static_assert(!CanExtend<Base, WrongHook<3>>);
static_assert(!CanExtend<Base, WrongHook<4>>);
static_assert(!CanExtend<Base, WrongHook<5>>);
static_assert(!CanExtend<Base, WrongSpecialize>);
static_assert(!CanExtend<Base, NoBinding>);
static_assert(!CanExtend<NoTrait, Extension>);
static_assert(!CanExtend<Extension, Base>);
static_assert(pbr::MaterialImpl<Combined>);
static_assert(CanAttach<Combined>);
static_assert(pbr::MaterialExtensionImpl<NoKey>);
static_assert(pbr::MaterialImpl<pbr::ExtendedMaterial<Base, NoKey>>);
static_assert(!rr::AsBindGroupDataKey<pbr::ExtendedMaterial<Base, NoKey>>);
static_assert(!CanAttach<pbr::ExtendedMaterial<Base, NoKey>>);
static_assert(!std::default_initializable<pbr::ExtendedMaterial<Base, NonDefault>>);
static_assert(std::default_initializable<Combined>);
static_assert(std::same_as<Group::Param, std::tuple<std::tuple<>, std::tuple<>>>);
static_assert(ecs::system_param<NestedParam>);
static_assert(std::same_as<NestedParam, std::tuple<
    std::tuple<ecs::Res<Counter>, ecs::Local<int>>, std::tuple<ecs::Local<unsigned>>>>);
static_assert(epix::assets::VisitAssetDependencies<Combined>);
static_assert(pbr::MaterialImpl<pbr::ExtendedMaterial<Combined, Extension>>);
static_assert(rr::AsBindGroupDataKey<pbr::ExtendedMaterial<Combined, Extension>>);

std::expected<void, render::SpecializedMeshPipelineError> Base::specialize(
    const pbr::MaterialPipeline& pipeline, render::RenderPipelineDescriptor& descriptor,
    const mesh::MeshVertexBufferLayoutRef& layout, pbr::MaterialPipelineKey<Base> key) {
    calls.push_back(3); base_specialization_data = key.bind_group_data; base_key_seen = key.mesh_key;
    if (throw_specialization) throw std::runtime_error("base specialization");
    base_layout_seen = layout.value.get(); base_pipeline_seen = &pipeline;
    descriptor.label += "base";
    if (fail_base) return std::unexpected(failure(101));
    return {};
}
std::expected<void, render::SpecializedMeshPipelineError> Extension::specialize(
    const pbr::MaterialExtensionPipeline& pipeline, render::RenderPipelineDescriptor& descriptor,
    const mesh::MeshVertexBufferLayoutRef& layout, pbr::MaterialExtensionKey<Extension> key) {
    calls.push_back(4); extension_specialization_data = key.bind_group_data; extension_key_seen = key.mesh_key;
    extension_layout_seen = layout.value.get(); extension_pipeline_shader = pipeline.mesh_pipeline.shader.id();
    descriptor.label += ":extension";
    if (fail_extension) return std::unexpected(failure(202));
    return {};
}

class ExtendedMaterialContract : public testing::Test {
    void SetUp() override {
        base_state = {}; extension_state = {}; calls.clear();
        base_shaders = {}; extension_shaders = {}; base_shader_calls = {}; base_alpha_calls = 0;
        extension_alpha.reset(); base_prepass = base_shadows = false; extension_prepass = extension_shadows = true;
        fail_base = fail_extension = false;
        throw_specialization = false; nested_values.clear();
        ThrowingData::order.clear(); ThrowingData::throw_equal = ThrowingData::throw_hash = -1;
    }
};

TEST_F(ExtendedMaterialContract, ExtensionDefaultsMatchNative) {
    EXPECT_TRUE(Plain::vertex_shader().is_default());
    EXPECT_TRUE(Plain::fragment_shader().is_default());
    EXPECT_TRUE(Plain::prepass_vertex_shader().is_default());
    EXPECT_TRUE(Plain::prepass_fragment_shader().is_default());
    EXPECT_TRUE(Plain::deferred_vertex_shader().is_default());
    EXPECT_TRUE(Plain::deferred_fragment_shader().is_default());
    EXPECT_FALSE(Plain::alpha_mode());
    EXPECT_TRUE(Plain::enable_prepass()); EXPECT_TRUE(Plain::enable_shadows());
    render::RenderPipelineDescriptor descriptor;
    EXPECT_TRUE(Plain::specialize({}, descriptor, {}, { {}, 7 }));
}

TEST_F(ExtendedMaterialContract, AllSixShaderHooksSelectIndependentlyWithoutCallingUnusedBase) {
    using Hook = shader::ShaderRef (*)();
    const std::array<Hook, 6> hooks{Combined::vertex_shader, Combined::fragment_shader,
        Combined::prepass_vertex_shader, Combined::prepass_fragment_shader,
        Combined::deferred_vertex_shader, Combined::deferred_fragment_shader};
    for (std::size_t n = 0; n < hooks.size(); ++n) {
        const auto base_path = "base/" + std::to_string(n) + ".slang";
        base_shaders[n] = shader::ShaderRef::from_str(base_path);
        auto chosen = hooks[n]();
        ASSERT_TRUE(chosen.is_path());
        EXPECT_EQ(std::get<shader::ShaderRef::ByPath>(chosen.value).path, base_path);
        EXPECT_EQ(base_shader_calls[n], 1);
        auto handle = epix::assets::Handle<shader::Shader>{epix::assets::AssetId<shader::Shader>{}};
        extension_shaders[n] = shader::ShaderRef::from_handle(handle);
        chosen = hooks[n](); ASSERT_TRUE(chosen.is_handle());
        EXPECT_EQ(std::get<shader::ShaderRef::ByHandle>(chosen.value).handle.id(), handle.id());
        EXPECT_EQ(base_shader_calls[n], 1);
        extension_shaders[n] = shader::ShaderRef::from_str("extension/hook.slang");
        chosen = hooks[n](); ASSERT_TRUE(chosen.is_path());
        EXPECT_EQ(std::get<shader::ShaderRef::ByPath>(chosen.value).path, "extension/hook.slang");
        EXPECT_EQ(base_shader_calls[n], 1);
        base_shaders[n] = {}; extension_shaders[n] = {};
        EXPECT_TRUE(hooks[n]().is_default());
    }
}

TEST_F(ExtendedMaterialContract, AlphaOverrideIsLazyAndOtherValuesAlwaysComeFromBase) {
    Combined material{.base = Base{.bias = -13.5f}};
    EXPECT_EQ(material.alpha_mode(), render::AlphaMode::mask(.37f)); EXPECT_EQ(base_alpha_calls, 1);
    extension_alpha = render::AlphaMode::blend();
    EXPECT_EQ(material.alpha_mode(), render::AlphaMode::blend()); EXPECT_EQ(base_alpha_calls, 1);
    EXPECT_EQ(material.opaque_render_method(), pbr::OpaqueRendererMethod::Deferred);
    EXPECT_EQ(material.depth_bias(), -13.5f); EXPECT_TRUE(material.reads_view_transmission_texture());
}

TEST_F(ExtendedMaterialContract, PrepassAndShadowsBelongOnlyToExtension) {
    for (bool base : {false, true}) for (bool extension : {false, true}) {
        base_prepass = base_shadows = base; extension_prepass = extension_shadows = extension;
        EXPECT_EQ(Combined::enable_prepass(), extension); EXPECT_EQ(Combined::enable_shadows(), extension);
    }
}

TEST_F(ExtendedMaterialContract, SpecializationDelegatesBaseFirstWithSeparateDataAndSameMeshAndLayout) {
    pbr::MaterialPipeline pipeline;
    render::RenderPipelineDescriptor descriptor;
    const mesh::MeshVertexBufferLayoutRef layout{std::make_shared<const mesh::MeshVertexBufferLayout>(
        std::vector<mesh::MeshVertexAttributeId>{}, mesh::VertexBufferLayout{})};
    const auto mesh_key = pbr::MeshPipelineKey::from_bits_retain(0x12345678);
    auto result = Combined::specialize(pipeline, descriptor, layout, {mesh_key, {37, 91}});
    ASSERT_TRUE(result); EXPECT_EQ(calls, (std::vector<int>{3, 4}));
    EXPECT_EQ(base_specialization_data, 37); EXPECT_EQ(extension_specialization_data, 91);
    EXPECT_EQ(base_key_seen, mesh_key); EXPECT_EQ(extension_key_seen, mesh_key);
    EXPECT_EQ(base_layout_seen, layout.value.get()); EXPECT_EQ(extension_layout_seen, layout.value.get());
    EXPECT_EQ(base_pipeline_seen, &pipeline); EXPECT_EQ(extension_pipeline_shader, pipeline.mesh_pipeline.shader.id());
    EXPECT_EQ(descriptor.label, "base:extension");
}

TEST_F(ExtendedMaterialContract, BaseSpecializationErrorStopsExtensionAndKeepsPayload) {
    fail_base = true; pbr::MaterialPipeline pipeline; render::RenderPipelineDescriptor descriptor;
    auto result = Combined::specialize(pipeline, descriptor, {}, {{}, {1, 2}});
    ASSERT_FALSE(result); EXPECT_EQ(calls, (std::vector<int>{3})); EXPECT_EQ(descriptor.label, "base");
    EXPECT_EQ(std::get<mesh::MissingVertexAttributeError>(result.error()).id, mesh::MeshVertexAttributeId{101});
}

TEST_F(ExtendedMaterialContract, ExtensionSpecializationErrorIsReturnedAfterBaseChanges) {
    fail_extension = true; pbr::MaterialPipeline pipeline; render::RenderPipelineDescriptor descriptor;
    auto result = Combined::specialize(pipeline, descriptor, {}, {{}, {1, 2}});
    ASSERT_FALSE(result); EXPECT_EQ(calls, (std::vector<int>{3, 4})); EXPECT_EQ(descriptor.label, "base:extension");
    EXPECT_EQ(std::get<mesh::MissingVertexAttributeError>(result.error()).id, mesh::MeshVertexAttributeId{202});
}

TEST_F(ExtendedMaterialContract, SpecializationPropagatesUserExceptionWithoutCallingExtension) {
    throw_specialization = true; pbr::MaterialPipeline pipeline; render::RenderPipelineDescriptor descriptor;
    EXPECT_THROW((void)Combined::specialize(pipeline, descriptor, {}, {{}, {1, 2}}), std::runtime_error);
    EXPECT_EQ(calls, (std::vector<int>{3}));
}

TEST_F(ExtendedMaterialContract, NestedSystemParametersUseActualWorldResourcesAndIndependentPersistentLocals) {
    ecs::World world{2}; world.insert_resource(Counter{40});
    auto system = ecs::make_system_unique([](NestedParam params) {
        EXPECT_TRUE(rr::AsBindGroup<Nested>::unprepared_bind_group({}, {}, {}, params, false));
    });
    system->initialize(world);
    ASSERT_TRUE(system->run({}, world)); ASSERT_TRUE(system->run({}, world));
    world.resource_mut<Counter>().value = 90;
    ASSERT_TRUE(system->run({}, world));
    EXPECT_EQ(nested_values, (std::vector<int>{41, 101, 42, 102, 93, 103}));
}

TEST_F(ExtendedMaterialContract, NestedCompositionKeepsAssociatedDataStructureAndBothShaderFallbackLevels) {
    using Twice = pbr::ExtendedMaterial<Combined, Plain>;
    const Twice material{.base = Combined{.base = Base{.data = 41}, .extension = Extension{.data = 73}}};
    const auto data = rr::AsBindGroup<Twice>::bind_group_data(material);
    EXPECT_EQ(data.base.base, 41); EXPECT_EQ(data.base.extension, 73); EXPECT_EQ(data.extension, 19);
    base_shaders[1] = shader::ShaderRef::from_str("deep/base.slang");
    EXPECT_EQ(std::get<shader::ShaderRef::ByPath>(Twice::fragment_shader().value).path, "deep/base.slang");
    extension_shaders[1] = shader::ShaderRef::from_str("middle/extension.slang");
    EXPECT_EQ(std::get<shader::ShaderRef::ByPath>(Twice::fragment_shader().value).path, "middle/extension.slang");
}

TEST_F(ExtendedMaterialContract, DataAndLabelRetainComponentIdentity) {
    Combined material{.base = Base{.data = 17}, .extension = Extension{.data = 29}};
    auto data = Group::bind_group_data(material);
    EXPECT_EQ(data.base, 17); EXPECT_EQ(data.extension, 29); EXPECT_EQ(Group::label(), "extension label");
    EXPECT_TRUE((rr::AsBindGroup<pbr::ExtendedMaterial<Base, NoKey>>::bind_group_data({}).extension.n == 19));
}

TEST_F(ExtendedMaterialContract, DependencyVisitorDoesNotInventRecursiveDependencies) {
    const Combined material; unsigned visited = 0;
    EXPECT_NO_THROW(material.visit_dependencies([&](epix::assets::UntypedAssetId) { ++visited; }));
    EXPECT_EQ(visited, 0u);
}

TEST_F(ExtendedMaterialContract, BindlessRequiresBothAndPreservesAutoOrMinimumCustomLimit) {
    const std::array<std::optional<rr::BindlessSlabResourceLimit>, 5> limits{
        std::nullopt, rr::BindlessSlabResourceLimit{}, rr::BindlessSlabResourceLimit{0},
        rr::BindlessSlabResourceLimit{13}, rr::BindlessSlabResourceLimit{71}};
    for (const auto& base : limits) for (const auto& extension : limits) {
        base_state.slots = base; extension_state.slots = extension;
        const auto result = Group::bindless_slot_count();
        if (!base || !extension) EXPECT_FALSE(result);
        else {
            ASSERT_TRUE(result);
            const auto wanted = !base->custom ? extension->custom : !extension->custom ? base->custom
                : std::optional<std::uint32_t>{std::min(*base->custom, *extension->custom)};
            EXPECT_EQ(result->custom, wanted);
        }
    }
    base_state.slots.reset(); extension_state.slot_calls = 0;
    EXPECT_FALSE(Group::bindless_slot_count()); EXPECT_EQ(extension_state.slot_calls, 0);
}

TEST_F(ExtendedMaterialContract, BindlessSupportIsShortCircuitConjunctionAndPublicForwardingWorks) {
    const wgpu::Device device;
    base_state.supported = false;
    EXPECT_FALSE(Group::bindless_supported(device)); EXPECT_EQ(extension_state.support_calls, 0);
    base_state.supported = true; extension_state.supported = false;
    EXPECT_FALSE(Group::bindless_supported(device)); EXPECT_EQ(extension_state.support_calls, 1);
    extension_state.supported = true;
    EXPECT_TRUE(Group::bindless_supported(device));
    extension_state.slots = rr::BindlessSlabResourceLimit{23};
    ASSERT_TRUE(Extension::bindless_slot_count()); EXPECT_EQ(Extension::bindless_slot_count()->custom, 23u);
    EXPECT_TRUE(Extension::bindless_supported(device));
}

TEST_F(ExtendedMaterialContract, LayoutDeduplicatesEvenWithinBaseFirstBindingWinsWithoutSorting) {
    base_state.entries = {wgpu::BindGroupLayoutEntry().setBinding(7).setVisibility(wgpu::ShaderStage::eVertex),
        wgpu::BindGroupLayoutEntry().setBinding(2), wgpu::BindGroupLayoutEntry().setBinding(7)};
    extension_state.entries = {wgpu::BindGroupLayoutEntry().setBinding(7).setVisibility(wgpu::ShaderStage::eFragment),
        wgpu::BindGroupLayoutEntry().setBinding(11), wgpu::BindGroupLayoutEntry().setBinding(2),
        wgpu::BindGroupLayoutEntry().setBinding(11)};
    auto result = Group::layout_entries({}, false);
    ASSERT_EQ(result.size(), 3u);
    EXPECT_EQ(result[0].binding, 7u); EXPECT_EQ(result[1].binding, 2u); EXPECT_EQ(result[2].binding, 11u);
    EXPECT_EQ(result[0].visibility, wgpu::ShaderStage::eVertex);
}

TEST_F(ExtendedMaterialContract, LayoutAndPreparationForceBothComponentsScalarWithoutCompositeOptIn) {
    for (bool base : {false, true}) for (bool extension : {false, true}) for (bool force : {false, true}) {
        base_state = {}; extension_state = {};
        if (base) base_state.slots = rr::BindlessSlabResourceLimit{};
        if (extension) extension_state.slots = rr::BindlessSlabResourceLimit{};
        const bool expected = force || !(base && extension);
        EXPECT_TRUE(Group::layout_entries({}, force).empty());
        Group::Param params;
        EXPECT_TRUE(Group::unprepared_bind_group({}, {}, {}, params, force));
        EXPECT_EQ(base_state.layout_force, (std::vector<bool>{expected}));
        EXPECT_EQ(extension_state.layout_force, (std::vector<bool>{expected}));
        EXPECT_EQ(base_state.preparation_force, (std::vector<bool>{expected}));
        EXPECT_EQ(extension_state.preparation_force, (std::vector<bool>{expected}));
    }
}

TEST_F(ExtendedMaterialContract, UnpreparedResourcesConcatenateInOrderWithoutDeduplicating) {
    base_state.resources = {7, 2, 7}; extension_state.resources = {7, 11, 2};
    Group::Param params;
    auto result = Group::unprepared_bind_group({}, {}, {}, params, false);
    ASSERT_TRUE(result); EXPECT_EQ(calls, (std::vector<int>{1, 2}));
    auto resources = result->bindings.resources(); ASSERT_EQ(resources.size(), 6u);
    const std::array<std::uint32_t, 6> expected{7, 2, 7, 7, 11, 2};
    for (std::size_t n = 0; n < expected.size(); ++n) {
        EXPECT_EQ(resources[n].first, expected[n]);
        EXPECT_EQ(std::get<rr::OwnedData>(resources[n].second).bytes()[0], std::byte(expected[n]));
    }
}

TEST_F(ExtendedMaterialContract, PreparationErrorsShortCircuitAndPreserveVariantPayload) {
    Group::Param params;
    base_state.error = rr::InvalidSamplerType{27, "base-provided", "base-required"};
    extension_state.error = rr::RetryBindGroupNextUpdate{};
    auto result = Group::unprepared_bind_group({}, {}, {}, params, false);
    ASSERT_FALSE(result); EXPECT_EQ(calls, (std::vector<int>{1}));
    const auto& error = std::get<rr::InvalidSamplerType>(result.error());
    EXPECT_EQ(error.binding, 27u); EXPECT_EQ(error.provided_sampler_type, "base-provided");
    EXPECT_EQ(error.required_sampler_types, "base-required");
    base_state.error.reset(); calls.clear();
    result = Group::unprepared_bind_group({}, {}, {}, params, false);
    ASSERT_FALSE(result); EXPECT_EQ(calls, (std::vector<int>{1, 2}));
    EXPECT_TRUE(std::holds_alternative<rr::RetryBindGroupNextUpdate>(result.error()));
    extension_state.error = rr::CreateBindGroupDirectly{};
    result = Group::unprepared_bind_group({}, {}, {}, params, false);
    ASSERT_FALSE(result); EXPECT_TRUE(std::holds_alternative<rr::CreateBindGroupDirectly>(result.error()));
}

TEST_F(ExtendedMaterialContract, DescriptorRequiresBothWithShortCircuit) {
    EXPECT_FALSE(Group::bindless_descriptor()); EXPECT_EQ(extension_state.descriptor_calls, 0);
    base_state.descriptor = rr::BindlessDescriptor{};
    EXPECT_FALSE(Group::bindless_descriptor()); EXPECT_EQ(extension_state.descriptor_calls, 1);
    extension_state.descriptor = rr::BindlessDescriptor{};
    ASSERT_TRUE(Group::bindless_descriptor()); EXPECT_TRUE(Group::bindless_descriptor()->resources.empty());
}

TEST_F(ExtendedMaterialContract, DescriptorMergesResourceIndicesBaseWinsAndRetainsLongerTail) {
    using R = rr::BindlessResourceType;
    const std::vector<R> base{R::None, R::Buffer, R::None, R::Texture3d, R::None};
    const std::vector<R> extension{R::SamplerFiltering, R::Texture2d, R::None, R::TextureCube, R::DataBuffer, R::Texture1d};
    base_state.descriptor = rr::BindlessDescriptor{.resources = base};
    extension_state.descriptor = rr::BindlessDescriptor{.resources = extension};
    auto result = Group::bindless_descriptor(); ASSERT_TRUE(result);
    EXPECT_EQ(result->resources, (std::vector<R>{R::SamplerFiltering, R::Buffer, R::None, R::Texture3d, R::DataBuffer, R::Texture1d}));
    std::swap(base_state.descriptor, extension_state.descriptor);
    result = Group::bindless_descriptor(); ASSERT_TRUE(result);
    EXPECT_EQ(result->resources, (std::vector<R>{R::SamplerFiltering, R::Texture2d, R::None, R::TextureCube, R::DataBuffer, R::Texture1d}));
    EXPECT_EQ(base_state.descriptor->resources, extension); EXPECT_EQ(extension_state.descriptor->resources, base);
}

TEST_F(ExtendedMaterialContract, DescriptorConcatenatesBuffersAndTablesWithoutRenumberingOrSorting) {
    base_state.descriptor = rr::BindlessDescriptor{
        .buffers = {{{7}, {3}, 16}, {{2}, {1}, std::nullopt}},
        .index_tables = {rr::BindlessIndexTableDescriptor{{{9}, {12}}, {4}},
                         rr::BindlessIndexTableDescriptor{{{0}, {2}}, {0}}}};
    extension_state.descriptor = rr::BindlessDescriptor{
        .buffers = {{{7}, {3}, 32}}, .index_tables = {rr::BindlessIndexTableDescriptor{{{9}, {12}}, {4}}}};
    const auto result = Group::bindless_descriptor(); ASSERT_TRUE(result);
    ASSERT_EQ(result->buffers.size(), 3u); ASSERT_EQ(result->index_tables.size(), 3u);
    EXPECT_EQ(result->buffers[0].binding_number.number, 7u); EXPECT_EQ(result->buffers[0].size, 16u);
    EXPECT_EQ(result->buffers[1].binding_number.number, 2u); EXPECT_FALSE(result->buffers[1].size);
    EXPECT_EQ(result->buffers[2].binding_number.number, 7u); EXPECT_EQ(result->buffers[2].size, 32u);
    EXPECT_EQ(result->buffers[2].bindless_index.index, 3u);
    EXPECT_EQ(result->index_tables[0].indices.start.index, 9u);
    EXPECT_EQ(result->index_tables[1].indices.start.index, 0u);
    EXPECT_EQ(result->index_tables[2].indices.end.index, 12u);
    EXPECT_EQ(result->index_tables[2].binding_number.number, 4u);
}

TEST_F(ExtendedMaterialContract, AssociatedDataUsesMembersForHashAndEqualityAndPropagatesUserExceptions) {
    using Data = pbr::MaterialExtensionBindGroupData<ThrowingData, ThrowingData>;
    const Data a{{3}, {7}}, same{{3}, {7}}, first_other{{5}, {7}}, second_other{{3}, {9}};
    EXPECT_EQ(a, same); EXPECT_NE(a, first_other); EXPECT_NE(a, second_other);
    const auto hash = std::hash<Data>{}(a);
    EXPECT_EQ(hash, std::hash<Data>{}(same));
    EXPECT_NE(hash, std::hash<Data>{}(first_other)); EXPECT_NE(hash, std::hash<Data>{}(second_other));
    ThrowingData::order.clear(); ThrowingData::throw_equal = 3;
    EXPECT_THROW((void)(a == same), std::runtime_error); EXPECT_EQ(ThrowingData::order, (std::vector<int>{3}));
    ThrowingData::throw_equal = -1; ThrowingData::throw_hash = 7; ThrowingData::order.clear();
    EXPECT_THROW((void)std::hash<Data>{}(a), std::runtime_error);
    EXPECT_EQ(ThrowingData::order, (std::vector<int>{3, 7}));
    ThrowingData::throw_hash = -1;
    const pbr::ErasedMaterialKey erased{a};
    (void)erased;
}

}  // namespace extended_contract
