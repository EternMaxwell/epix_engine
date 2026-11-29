#include <gtest/gtest.h>
#include <slang-com-ptr.h>

#include <epix/shader.hpp>

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {
using namespace epix::shader;

static_assert(sizeof(FieldView) == 16);
static_assert(sizeof(StructView) == 16);
static_assert(sizeof(BindingView) == 16);
static_assert(sizeof(EntryPointView) == 16);

using BindingsRange       = decltype(std::declval<const ShaderInterface&>().bindings());
using StructsRange        = decltype(std::declval<const ShaderInterface&>().structs());
using EntriesRange        = decltype(std::declval<const ShaderInterface&>().entries());
using FieldsRange         = decltype(std::declval<const StructView&>().fields());
using ActiveBindingsRange = decltype(std::declval<const EntryPointView&>().active_bindings());

static_assert(std::ranges::random_access_range<BindingsRange>);
static_assert(std::ranges::sized_range<BindingsRange>);
static_assert(std::ranges::view<BindingsRange>);
static_assert(std::ranges::random_access_range<StructsRange>);
static_assert(std::ranges::sized_range<StructsRange>);
static_assert(std::ranges::view<StructsRange>);
static_assert(std::ranges::random_access_range<EntriesRange>);
static_assert(std::ranges::sized_range<EntriesRange>);
static_assert(std::ranges::view<EntriesRange>);
static_assert(std::ranges::random_access_range<FieldsRange>);
static_assert(std::ranges::sized_range<FieldsRange>);
static_assert(std::ranges::view<FieldsRange>);
static_assert(std::ranges::random_access_range<ActiveBindingsRange>);
static_assert(std::ranges::sized_range<ActiveBindingsRange>);
static_assert(std::ranges::view<ActiveBindingsRange>);

struct CompiledReflection {
    Slang::ComPtr<slang::IGlobalSession> global_session;
    Slang::ComPtr<slang::ISession> session;
    Slang::ComPtr<slang::IComponentType> linked;
    std::optional<ShaderInterface> interface;
};

CompiledReflection reflect_slang_source(const char* source, std::span<const char* const> entry_names = {}) {
    CompiledReflection res;
    if (SLANG_FAILED(slang::createGlobalSession(res.global_session.writeRef()))) return res;

    slang::TargetDesc target_desc{};
    target_desc.format = SLANG_SPIRV;

    slang::CompilerOptionEntry opt{};
    opt.name            = slang::CompilerOptionName::VulkanUseEntryPointName;
    opt.value.kind      = slang::CompilerOptionValueKind::Int;
    opt.value.intValue0 = 1;

    slang::SessionDesc session_desc{};
    session_desc.targets                  = &target_desc;
    session_desc.targetCount              = 1;
    session_desc.defaultMatrixLayoutMode  = SLANG_MATRIX_LAYOUT_COLUMN_MAJOR;
    session_desc.compilerOptionEntries    = &opt;
    session_desc.compilerOptionEntryCount = 1;

    if (SLANG_FAILED(res.global_session->createSession(session_desc, res.session.writeRef()))) return res;

    Slang::ComPtr<slang::IBlob> diag;
    slang::IModule* mod =
        res.session->loadModuleFromSourceString("test_mod", "test_mod.slang", source, diag.writeRef());
    if (!mod) {
        if (diag) ADD_FAILURE() << static_cast<const char*>(diag->getBufferPointer());
        return res;
    }

    std::vector<slang::IComponentType*> components{mod};
    std::vector<Slang::ComPtr<slang::IEntryPoint>> owned_entries;
    if (entry_names.empty()) {
        const SlangInt32 count = mod->getDefinedEntryPointCount();
        for (SlangInt32 i = 0; i < count; ++i) {
            Slang::ComPtr<slang::IEntryPoint> ep;
            if (SLANG_SUCCEEDED(mod->getDefinedEntryPoint(i, ep.writeRef())) && ep) {
                components.push_back(ep.get());
                owned_entries.push_back(std::move(ep));
            }
        }
    } else {
        for (const char* ename : entry_names) {
            Slang::ComPtr<slang::IEntryPoint> ep;
            if (SLANG_FAILED(mod->findEntryPointByName(ename, ep.writeRef())) || !ep) {
                ADD_FAILURE() << "Missing entry point: " << ename;
                return res;
            }
            components.push_back(ep.get());
            owned_entries.push_back(std::move(ep));
        }
    }

    Slang::ComPtr<slang::IComponentType> composed;
    if (SLANG_FAILED(res.session->createCompositeComponentType(
            components.data(), static_cast<SlangInt>(components.size()), composed.writeRef(), diag.writeRef()))) {
        if (diag) ADD_FAILURE() << static_cast<const char*>(diag->getBufferPointer());
        return res;
    }
    if (SLANG_FAILED(composed->link(res.linked.writeRef(), diag.writeRef()))) {
        if (diag) ADD_FAILURE() << static_cast<const char*>(diag->getBufferPointer());
        return res;
    }
    res.interface = ShaderInterface::reflect(*res.linked);
    return res;
}

TEST(ShaderReflectionValueTypes, EnumsAndValueWrappersBehaveConsistently) {
    EXPECT_EQ(scalar_byte_size(ScalarType::Int8), 1u);
    EXPECT_EQ(scalar_byte_size(ScalarType::UInt8), 1u);
    EXPECT_EQ(scalar_byte_size(ScalarType::FloatE4M3), 1u);
    EXPECT_EQ(scalar_byte_size(ScalarType::FloatE5M2), 1u);
    EXPECT_EQ(scalar_byte_size(ScalarType::Int16), 2u);
    EXPECT_EQ(scalar_byte_size(ScalarType::UInt16), 2u);
    EXPECT_EQ(scalar_byte_size(ScalarType::Float16), 2u);
    EXPECT_EQ(scalar_byte_size(ScalarType::BFloat16), 2u);
    EXPECT_EQ(scalar_byte_size(ScalarType::Bool), 4u);
    EXPECT_EQ(scalar_byte_size(ScalarType::Int32), 4u);
    EXPECT_EQ(scalar_byte_size(ScalarType::UInt32), 4u);
    EXPECT_EQ(scalar_byte_size(ScalarType::Float32), 4u);
    EXPECT_EQ(scalar_byte_size(ScalarType::Int64), 8u);
    EXPECT_EQ(scalar_byte_size(ScalarType::UInt64), 8u);
    EXPECT_EQ(scalar_byte_size(ScalarType::Float64), 8u);
    EXPECT_EQ(scalar_byte_size(ScalarType::IntPtr), sizeof(std::uintptr_t));
    EXPECT_EQ(scalar_byte_size(ScalarType::UIntPtr), sizeof(std::uintptr_t));
    EXPECT_EQ(scalar_byte_size(ScalarType::None), 0u);
    EXPECT_EQ(scalar_byte_size(ScalarType::Void), 0u);

    constexpr wgpu::ShaderStage empty_stages = wgpu::ShaderStage::eNone;
    static_assert(!empty_stages);
    EXPECT_TRUE(!empty_stages);
    EXPECT_EQ(empty_stages & wgpu::ShaderStage::eVertex, wgpu::ShaderStage::eNone);

    constexpr auto vs_fs = wgpu::ShaderStage::eVertex | wgpu::ShaderStage::eFragment;
    static_assert((vs_fs & wgpu::ShaderStage::eVertex) == wgpu::ShaderStage::eVertex);
    static_assert((vs_fs ^ wgpu::ShaderStage::eVertex) == wgpu::ShaderStage::eFragment);
    static_assert((vs_fs & ~wgpu::ShaderStage::eVertex) == wgpu::ShaderStage::eFragment);
    EXPECT_NE(vs_fs & wgpu::ShaderStage::eVertex, wgpu::ShaderStage::eNone);
    EXPECT_NE(vs_fs & wgpu::ShaderStage::eFragment, wgpu::ShaderStage::eNone);
    EXPECT_TRUE(!(vs_fs & wgpu::ShaderStage::eCompute));

    auto runtime_stages = vs_fs;
    runtime_stages |= wgpu::ShaderStage::eCompute;
    EXPECT_NE(runtime_stages & wgpu::ShaderStage::eCompute, wgpu::ShaderStage::eNone);
    runtime_stages ^= wgpu::ShaderStage::eFragment;
    EXPECT_TRUE(!(runtime_stages & wgpu::ShaderStage::eFragment));
    runtime_stages &= wgpu::ShaderStage::eCompute;
    EXPECT_EQ(runtime_stages, wgpu::ShaderStage::eCompute);

    constexpr NumericLayout scalar_num{ScalarType::Float32, MatrixLayout::Unknown, 1, 1, 0};
    constexpr NumericLayout vec_num{ScalarType::Float32, MatrixLayout::Unknown, 1, 4, 0};
    constexpr NumericLayout mat_num{ScalarType::Float32, MatrixLayout::ColumnMajor, 3, 4, 16};
    EXPECT_TRUE(scalar_num.is_scalar() && !scalar_num.is_vector() && !scalar_num.is_matrix());
    EXPECT_TRUE(!vec_num.is_scalar() && vec_num.is_vector() && !vec_num.is_matrix());
    EXPECT_TRUE(!mat_num.is_scalar() && !mat_num.is_vector() && mat_num.is_matrix());

    std::unordered_set<BindingId> id_set;
    id_set.insert(BindingId{0, 1});
    id_set.insert(BindingId{1, 0});
    EXPECT_TRUE(id_set.contains(BindingId{0, 1}));
    EXPECT_LT((BindingId{0, 2}), (BindingId{1, 0}));
    EXPECT_NE((StructId{0}), (StructId{1}));
    EXPECT_NE((EntryPointId{0}), (EntryPointId{1}));
}

TEST(ShaderReflectionSlang, ReflectsUniformsMatricesNestedStructsAndFixedArrays) {
    const auto compiled = reflect_slang_source(R"slang(
struct Light {
    float3 color;
    float power;
};
struct SceneParams {
    float3x3 basis;
    row_major float3x4 affine;
    Light sun;
    Light lights[2];
    float weights[3];
    int4 counts;
    bool enabled;
};
[[vk::binding(0, 0)]] ConstantBuffer<SceneParams> scene;
[[vk::binding(1, 0)]] ConstantBuffer<float4> tint;
[[vk::binding(2, 0)]] RWStructuredBuffer<float4> out_buf;
[shader("compute")] [numthreads(8, 2, 1)]
void cs_main(uint3 tid : SV_DispatchThreadID) {
    float3 r = mul(scene.basis, scene.sun.color) + mul(scene.affine, float4(scene.lights[1].color, 1.0));
    float s  = scene.weights[2] + float(scene.counts.x) + (scene.enabled ? scene.lights[0].power : 0.0);
    out_buf[tid.x] = float4(r + tint.rgb, s);
}
)slang");
    ASSERT_TRUE(compiled.interface);
    const auto& iface = *compiled.interface;
    EXPECT_EQ(iface.binding_count(), 3u);
    EXPECT_EQ(iface.entry_count(), 1u);
    EXPECT_GE(iface.struct_count(), 3u);

    const auto ep = iface.entry("cs_main");
    ASSERT_TRUE(ep);
    EXPECT_EQ(*ep, iface[ep->id()]);
    EXPECT_EQ(ep->stage(), wgpu::ShaderStage::eCompute);
    EXPECT_EQ(ep->workgroup_size(), (std::array<std::uint32_t, 3>{8u, 2u, 1u}));
    EXPECT_EQ(ep->active_bindings().size(), 3u);
    EXPECT_TRUE(ep->uses(BindingId{0u, 0u}));
    EXPECT_TRUE(ep->binding("scene").has_value());
    EXPECT_TRUE(ep->binding(0u, 1u).has_value());
    EXPECT_FALSE(ep->uses(BindingId{9u, 9u}));
    EXPECT_FALSE(ep->binding("missing").has_value());

    const auto scene = iface.binding(BindingId{0u, 0u});
    ASSERT_TRUE(scene);
    EXPECT_EQ(scene->category(), BindingCategory::Uniform);
    EXPECT_EQ(scene->buffer_type(), wgpu::BufferBindingType::eUniform);
    EXPECT_TRUE(scene->is_uniform());
    EXPECT_TRUE(scene->is_supported());
    EXPECT_FALSE(scene->is_buffer());
    EXPECT_FALSE(scene->is_texture());
    EXPECT_FALSE(scene->is_sampler());
    EXPECT_EQ(scene->set(), 0u);
    EXPECT_EQ(scene->index(), 0u);
    EXPECT_GT(scene->size(), 0u);
    EXPECT_GE(scene->alignment(), 4u);
    EXPECT_EQ(scene->stages(), wgpu::ShaderStage::eCompute);
    const auto scene_entry = scene->to_layout_entry();
    ASSERT_TRUE(scene_entry);
    EXPECT_EQ(scene_entry->binding, 0u);
    EXPECT_EQ(scene_entry->visibility, wgpu::ShaderStage::eCompute);
    EXPECT_EQ(scene_entry->buffer.type, wgpu::BufferBindingType::eUniform);
    EXPECT_EQ(scene_entry->buffer.minBindingSize, scene->size());
    EXPECT_FALSE(scene->to_layout_entry(wgpu::ShaderStage::eNone));

    const auto st = scene->as_struct();
    ASSERT_TRUE(st);
    EXPECT_EQ(*st, iface[st->id()]);
    EXPECT_EQ(st->name(), "SceneParams");
    EXPECT_EQ(st->base_offset(), 0u);
    EXPECT_FALSE(st->has_unbounded_array());
    EXPECT_EQ(st->field_count(), 7u);
    EXPECT_EQ(st->stride(), st->stride());

    const auto basis = st->field("basis");
    ASSERT_TRUE(basis);
    EXPECT_TRUE(basis->is_matrix());
    EXPECT_FALSE(basis->is_scalar());
    EXPECT_EQ(basis->numeric().rows, 3u);
    EXPECT_EQ(basis->numeric().columns, 3u);
    EXPECT_EQ(basis->numeric().matrix_layout, MatrixLayout::ColumnMajor);
    EXPECT_EQ(basis->numeric().matrix_stride, 16u);
    EXPECT_EQ(basis->alignment(), 16u);

    const auto affine = st->field("affine");
    ASSERT_TRUE(affine);
    EXPECT_TRUE(affine->is_matrix());
    EXPECT_EQ(affine->numeric().rows, 3u);
    EXPECT_EQ(affine->numeric().columns, 4u);
    EXPECT_EQ(affine->numeric().matrix_layout, MatrixLayout::RowMajor);
    EXPECT_EQ(affine->numeric().matrix_stride, 16u);

    const auto sun = st->field("sun");
    ASSERT_TRUE(sun);
    EXPECT_TRUE(sun->is_struct());
    EXPECT_FALSE(sun->struct_element(0).has_value());
    const auto sun_st = sun->as_struct();
    ASSERT_TRUE(sun_st);
    EXPECT_EQ(sun_st->base_offset(), sun->offset());
    const auto sun_power = scene->field("sun.power");
    ASSERT_TRUE(sun_power);
    EXPECT_TRUE(sun_power->is_scalar());
    EXPECT_EQ(sun_power->offset(), sun->offset() + sun_power->local_offset());
    EXPECT_EQ(sun_power->stride(), sun_power->stride());

    const auto lights = st->field("lights");
    ASSERT_TRUE(lights);
    EXPECT_TRUE(lights->is_array());
    EXPECT_FALSE(lights->is_unbounded_array());
    EXPECT_EQ(lights->array_count(), 2u);
    EXPECT_GE(lights->array_stride(), 16u);
    EXPECT_EQ(lights->element_kind(), TypeKind::Struct);
    EXPECT_GT(lights->element_size(), 0u);
    EXPECT_FALSE(lights->as_struct().has_value());
    EXPECT_FALSE(lights->struct_element(2).has_value());
    const auto light1_view = lights->struct_element(1);
    ASSERT_TRUE(light1_view);
    EXPECT_EQ(light1_view->base_offset(), lights->offset() + lights->array_stride());
    const auto light1_color = scene->field("lights[1].color");
    ASSERT_TRUE(light1_color);
    EXPECT_TRUE(light1_color->is_vector());
    EXPECT_EQ(light1_color->numeric().columns, 3u);
    EXPECT_EQ(light1_color->offset(), lights->offset() + lights->array_stride() + light1_color->local_offset());

    const auto weights = st->field("weights");
    ASSERT_TRUE(weights);
    EXPECT_TRUE(weights->is_array());
    EXPECT_EQ(weights->array_count(), 3u);
    EXPECT_EQ(weights->array_stride(), 16u);
    EXPECT_EQ(weights->element_kind(), TypeKind::Scalar);
    EXPECT_EQ(weights->element_size(), 4u);

    const auto counts = st->field("counts");
    ASSERT_TRUE(counts);
    EXPECT_TRUE(counts->is_vector());
    EXPECT_EQ(counts->numeric().scalar, ScalarType::Int32);
    EXPECT_EQ(counts->numeric().columns, 4u);

    const auto enabled = st->field("enabled");
    ASSERT_TRUE(enabled);
    EXPECT_TRUE(enabled->is_scalar());
    EXPECT_EQ(enabled->numeric().scalar, ScalarType::Bool);

    // Invalid path forms must fail cleanly.
    for (std::string_view bad : {"", ".", "missing", "sun.", "sun..power", "lights[", "lights[]", "lights[abc]",
                                 "lights[0]extra", "lights[0][1]", "lights]0[", "lights[9].color", "lights[0]",
                                 "weights[1]", "basis.x", "enabled.sub", "[0]"}) {
        EXPECT_FALSE(scene->field(bad).has_value()) << "Expected nullopt for path: " << bad;
    }

    // Non-struct ConstantBuffer<float4> synthesizes a single "value" field.
    const auto tint = iface.binding("tint");
    ASSERT_TRUE(tint);
    EXPECT_TRUE(tint->is_uniform());
    const auto tint_val = tint->field("value");
    ASSERT_TRUE(tint_val);
    EXPECT_TRUE(tint_val->is_vector());
    EXPECT_EQ(tint_val->numeric().columns, 4u);
    EXPECT_FALSE(iface.binding("out_buf")->field("x").has_value());
}

TEST(ShaderReflectionSlang, ReflectsBuffersTexturesSamplersAndParameterBlock) {
    const auto compiled = reflect_slang_source(R"slang(
struct Particle {
    float3 pos;
    float life;
};
struct Material {
    float4 albedo_tint;
    Texture2D<float4> albedo_tex;
    SamplerState albedo_samp;
};
[[vk::binding(0, 0)]] StructuredBuffer<Particle> particles_in;
[[vk::binding(1, 0)]] RWStructuredBuffer<float4> vecs_rw;
[[vk::binding(2, 0)]] ByteAddressBuffer raw_in;
[[vk::binding(3, 0)]] RWByteAddressBuffer raw_rw;
[[vk::binding(4, 0)]] Texture1D<float4> tex1d;
[[vk::binding(5, 0)]] Texture2DArray<uint4> tex2d_arr;
[[vk::binding(6, 0)]] Texture3D<int4> tex3d;
[[vk::binding(7, 0)]] TextureCube<float4> tex_cube;
[[vk::binding(8, 0)]] TextureCubeArray<float4> tex_cube_arr;
[[vk::binding(9, 0)]] Texture2DMS<float4> tex2d_ms;
[[vk::binding(10, 0)]] Texture2D<float> shadow_map;
[[vk::binding(11, 0)]] [format("rgba8")] WTexture2D<float4> img_write;
[[vk::binding(12, 0)]] [format("r32ui")] RWTexture2D<uint> img_rw;
[[vk::binding(13, 0)]] SamplerComparisonState cmp_samp;
[[vk::binding(14, 0)]] Texture2D<float4> tex_array[4];
[[vk::binding(15, 0)]] Texture2D<float4> tex_unbounded[];
[[vk::binding(0, 1)]] ParameterBlock<Material> material;

[shader("compute")] [numthreads(1, 1, 1)]
void inspect_all(uint3 tid : SV_DispatchThreadID) {
    Particle p = particles_in[tid.x];
    uint rawv = raw_in.Load(0);
    float shadow = shadow_map.SampleCmpLevelZero(cmp_samp, float2(0.5, 0.5), 0.5);
    float4 sample2d = material.albedo_tex.SampleLevel(material.albedo_samp, float2(0.5, 0.5), 0.0);
    float4 t1 = tex1d.SampleLevel(material.albedo_samp, 0.5, 0.0);
    uint4 t2a = tex2d_arr.Load(int4(0, 0, 0, 0));
    int4 t3 = tex3d.Load(int4(0, 0, 0, 0));
    float4 tc = tex_cube.SampleLevel(material.albedo_samp, float3(0.0, 1.0, 0.0), 0.0);
    float4 tca = tex_cube_arr.SampleLevel(material.albedo_samp, float4(0.0, 1.0, 0.0, 0.0), 0.0);
    float4 tms = tex2d_ms.Load(int2(0, 0), 0);
    float4 tu1 = tex_array[0].Load(int3(0, 0, 0));
    float4 tu2 = tex_unbounded[0].Load(int3(0, 0, 0));
    img_write.Store(tid.xy, sample2d * material.albedo_tint + t1 + tc + tca + tms + tu1 + tu2 + shadow);
    img_rw[tid.xy] = rawv + t2a.x + uint(t3.x);
    vecs_rw[tid.x] = float4(p.pos, p.life);
    raw_rw.Store(0, rawv);
}
)slang");
    ASSERT_TRUE(compiled.interface);
    const auto& iface = *compiled.interface;

    // Buffers
    const auto pin = iface.binding("particles_in");
    ASSERT_TRUE(pin);
    EXPECT_TRUE(pin->is_buffer());
    EXPECT_TRUE(pin->is_buffer_read_only());
    EXPECT_FALSE(pin->is_buffer_read_write());
    EXPECT_FALSE(pin->is_buffer_byte_address());
    EXPECT_EQ(pin->element_stride(), 16u);
    EXPECT_EQ(pin->element_kind(), TypeKind::Struct);
    EXPECT_FALSE(pin->element_numeric().has_value());
    ASSERT_TRUE(pin->as_struct().has_value());
    EXPECT_EQ(pin->as_struct()->name(), "Particle");

    const auto vrw = iface.binding("vecs_rw");
    ASSERT_TRUE(vrw);
    EXPECT_TRUE(vrw->is_buffer());
    EXPECT_TRUE(vrw->is_buffer_read_write());
    ASSERT_TRUE(vrw->element_numeric().has_value());
    EXPECT_EQ(vrw->element_numeric()->columns, 4u);

    const auto rin = iface.binding("raw_in");
    ASSERT_TRUE(rin);
    EXPECT_TRUE(rin->is_buffer() && rin->is_buffer_read_only() && rin->is_buffer_byte_address());
    EXPECT_FALSE(rin->as_struct().has_value());

    const auto rrw = iface.binding("raw_rw");
    ASSERT_TRUE(rrw);
    EXPECT_TRUE(rrw->is_buffer() && rrw->is_buffer_read_write() && rrw->is_buffer_byte_address());

    // Textures
    const auto t1 = iface.binding("tex1d");
    ASSERT_TRUE(t1);
    EXPECT_TRUE(t1->is_texture_sampled());
    EXPECT_EQ(t1->texture_dimensions(), 1u);
    EXPECT_FALSE(t1->is_texture_array());

    const auto t2a = iface.binding("tex2d_arr");
    ASSERT_TRUE(t2a);
    EXPECT_EQ(t2a->texture_dimensions(), 2u);
    EXPECT_TRUE(t2a->is_texture_array());
    EXPECT_EQ(t2a->sample_scalar(), ScalarType::UInt32);

    const auto t3 = iface.binding("tex3d");
    ASSERT_TRUE(t3);
    EXPECT_EQ(t3->texture_dimensions(), 3u);
    EXPECT_EQ(t3->sample_scalar(), ScalarType::Int32);

    const auto tms = iface.binding("tex2d_ms");
    ASSERT_TRUE(tms);
    EXPECT_TRUE(tms->is_texture_multisample());

    const auto iw = iface.binding("img_write");
    ASSERT_TRUE(iw);
    EXPECT_TRUE(iw->is_texture());
    EXPECT_TRUE(iw->is_texture_storage());
    EXPECT_EQ(iw->category(), BindingCategory::StorageTexture);
    EXPECT_EQ(iw->storage_texture_access(), wgpu::StorageTextureAccess::eWriteOnly);
    EXPECT_EQ(iw->texture_format(), wgpu::TextureFormat::eRGBA8Unorm);

    const auto irw = iface.binding("img_rw");
    ASSERT_TRUE(irw);
    EXPECT_TRUE(irw->is_texture_storage());
    EXPECT_EQ(irw->storage_texture_access(), wgpu::StorageTextureAccess::eReadWrite);
    EXPECT_EQ(irw->texture_format(), wgpu::TextureFormat::eR32Uint);
    EXPECT_EQ(irw->sample_scalar(), ScalarType::UInt32);
    const auto irw_entry = irw->to_layout_entry();
    ASSERT_TRUE(irw_entry);
    EXPECT_EQ(irw_entry->storageTexture.access, wgpu::StorageTextureAccess::eReadWrite);
    EXPECT_EQ(irw_entry->storageTexture.format, wgpu::TextureFormat::eR32Uint);

    // Samplers
    const auto csamp = iface.binding("cmp_samp");
    ASSERT_TRUE(csamp);
    EXPECT_TRUE(csamp->is_sampler() && csamp->is_sampler_comparison() && !csamp->is_sampler_filtering());
    EXPECT_EQ(csamp->sampler_type(), wgpu::SamplerBindingType::eComparison);
    const auto csamp_entry = csamp->to_layout_entry(wgpu::ShaderStage::eFragment);
    ASSERT_TRUE(csamp_entry);
    EXPECT_EQ(csamp_entry->visibility, wgpu::ShaderStage::eFragment);
    EXPECT_EQ(csamp_entry->sampler.type, wgpu::SamplerBindingType::eComparison);

    // Unsupported descriptor arrays
    const auto tarr = iface.binding("tex_array");
    ASSERT_TRUE(tarr);
    EXPECT_FALSE(tarr->is_supported());
    EXPECT_EQ(tarr->category(), BindingCategory::Unsupported);
    EXPECT_EQ(tarr->descriptor_count(), 4u);
    EXPECT_FALSE(tarr->is_unbounded_array());
    EXPECT_FALSE(tarr->to_layout_entry());

    const auto tunb = iface.binding("tex_unbounded");
    ASSERT_TRUE(tunb);
    EXPECT_FALSE(tunb->is_supported());
    EXPECT_TRUE(tunb->is_unbounded_array());
    EXPECT_FALSE(tunb->to_layout_entry());

    // Flattened ParameterBlock<Material>
    const auto mat_u = iface.binding("material");
    ASSERT_TRUE(mat_u);
    EXPECT_TRUE(mat_u->is_uniform());
    EXPECT_EQ(mat_u->set(), 1u);
    EXPECT_EQ(mat_u->index(), 0u);
    EXPECT_TRUE(mat_u->field("albedo_tint").has_value());

    const auto mat_tex = iface.binding("material.albedo_tex");
    ASSERT_TRUE(mat_tex);
    EXPECT_TRUE(mat_tex->is_texture());
    EXPECT_TRUE(mat_tex->is_texture_sampled());
    EXPECT_EQ(mat_tex->set(), 1u);
    EXPECT_EQ(mat_tex->texture_view_dimension(), wgpu::TextureViewDimension::e2D);
    EXPECT_EQ(mat_tex->texture_sample_type(), wgpu::TextureSampleType::eFloat);

    const auto mat_samp = iface.binding("material.albedo_samp");
    ASSERT_TRUE(mat_samp);
    EXPECT_TRUE(mat_samp->is_sampler_filtering());
    EXPECT_EQ(mat_samp->sampler_type(), wgpu::SamplerBindingType::eFiltering);
    EXPECT_EQ(mat_samp->set(), 1u);

    EXPECT_EQ(t1->type_kind(), TypeKind::Resource);
    EXPECT_EQ(t1->texture_view_dimension(), wgpu::TextureViewDimension::e1D);
    EXPECT_EQ(t2a->texture_view_dimension(), wgpu::TextureViewDimension::e2DArray);
    EXPECT_EQ(t2a->texture_sample_type(), wgpu::TextureSampleType::eUint);
    EXPECT_EQ(t3->texture_view_dimension(), wgpu::TextureViewDimension::e3D);
    EXPECT_EQ(t3->texture_sample_type(), wgpu::TextureSampleType::eSint);
    EXPECT_EQ(iface.binding("tex_cube")->texture_view_dimension(), wgpu::TextureViewDimension::eCube);
    EXPECT_EQ(iface.binding("tex_cube_arr")->texture_view_dimension(), wgpu::TextureViewDimension::eCubeArray);
    EXPECT_EQ(iface.binding("tex_cube")->texture_dimensions(), 2u);
    EXPECT_TRUE(iface.binding("tex_cube_arr")->is_texture_array());
    EXPECT_EQ(pin->buffer_type(), wgpu::BufferBindingType::eReadOnlyStorage);
    EXPECT_EQ(vrw->buffer_type(), wgpu::BufferBindingType::eStorage);
    EXPECT_EQ(pin->to_layout_entry()->buffer.type, wgpu::BufferBindingType::eReadOnlyStorage);
    EXPECT_EQ(tms->to_layout_entry()->texture.multisampled, wgpu::Bool{true});
    EXPECT_FALSE(t1->is_texture_shadow());

    const auto sm = iface.binding("shadow_map");
    ASSERT_TRUE(sm);
    EXPECT_TRUE(sm->is_texture_sampled());
    EXPECT_FALSE(sm->is_texture_shadow());

    // Storage texture without [format(...)], Texture1DArray -> eUndefined, and struct field skipping resource handle
    const auto unfmt_storage = reflect_slang_source(R"slang(
struct WithRes { float k; Texture2D<float4> t; };
[[vk::binding(0, 0)]] RWTexture2D<float4> raw_img;
[[vk::binding(1, 0)]] ConstantBuffer<WithRes> with_res;
[[vk::binding(2, 0)]] Texture1DArray<float4> tex1d_arr;
[shader("compute")] [numthreads(1, 1, 1)]
void cs_unfmt(uint3 tid : SV_DispatchThreadID) {
    raw_img[tid.xy] = tex1d_arr.Load(int3(0, 0, 0)) + with_res.t.Load(int3(0, 0, 0)) * with_res.k;
}
)slang");
    ASSERT_TRUE(unfmt_storage.interface);
    const auto raw_img = unfmt_storage.interface->binding("raw_img");
    ASSERT_TRUE(raw_img);
    EXPECT_EQ(raw_img->texture_format(), wgpu::TextureFormat::eUndefined);
    EXPECT_EQ(raw_img->storage_texture_access(), wgpu::StorageTextureAccess::eReadWrite);
    EXPECT_EQ(raw_img->texture_dimensions(), 2u);
    EXPECT_FALSE(raw_img->to_layout_entry());

    const auto with_res_u = unfmt_storage.interface->binding("with_res");
    ASSERT_TRUE(with_res_u);
    EXPECT_TRUE(with_res_u->is_uniform());
    EXPECT_TRUE(with_res_u->field("k").has_value());
    EXPECT_FALSE(with_res_u->field("t").has_value());

    const auto tex1d_arr = unfmt_storage.interface->binding("tex1d_arr");
    ASSERT_TRUE(tex1d_arr);
    EXPECT_EQ(tex1d_arr->texture_view_dimension(), wgpu::TextureViewDimension::eUndefined);
    EXPECT_EQ(tex1d_arr->texture_dimensions(), 0u);
    EXPECT_FALSE(tex1d_arr->to_layout_entry());

    EXPECT_FALSE(iface.binding("does_not_exist").has_value());
    EXPECT_FALSE(iface.binding(BindingId{99u, 99u}).has_value());
    EXPECT_FALSE(iface.entry("does_not_exist").has_value());
}

TEST(ShaderReflectionSlang, MultiEntryPruningStageAggregationSortingAndMergeDisjoint) {
    // Declare bindings out of (set, index) order and share one uniform across vertex & fragment.
    const auto multi = reflect_slang_source(R"slang(
struct Shared { float4 view_proj; };
struct FragOnly { float4 color; };
[[vk::binding(2, 1)]] ConstantBuffer<FragOnly> frag_only;
[[vk::binding(1, 0)]] RWStructuredBuffer<float4> comp_only;
[[vk::binding(0, 0)]] ConstantBuffer<Shared> shared_cb;

[shader("vertex")]
float4 vs_main(uint idx : SV_VulkanVertexID) : SV_Position {
    return shared_cb.view_proj + float4(float(idx), 0.0, 0.0, 1.0);
}
[shader("fragment")]
float4 fs_main() : SV_Target0 {
    return shared_cb.view_proj * frag_only.color;
}
[shader("compute")] [numthreads(1, 1, 1)]
void cs_only(uint3 tid : SV_DispatchThreadID) {
    comp_only[tid.x] = float4(1.0, 2.0, 3.0, 4.0);
}
)slang");
    ASSERT_TRUE(multi.interface);
    const auto& iface = *multi.interface;
    ASSERT_EQ(iface.binding_count(), 3u);
    EXPECT_EQ(iface.bindings()[0].id(), (BindingId{0u, 0u}));
    EXPECT_EQ(iface.bindings()[1].id(), (BindingId{0u, 1u}));
    EXPECT_EQ(iface.bindings()[2].id(), (BindingId{1u, 2u}));

    const auto shared_b = iface.binding(0u, 0u);
    ASSERT_TRUE(shared_b);
    EXPECT_EQ(shared_b->stages() & wgpu::ShaderStage::eVertex, wgpu::ShaderStage::eVertex);
    EXPECT_EQ(shared_b->stages() & wgpu::ShaderStage::eFragment, wgpu::ShaderStage::eFragment);
    EXPECT_TRUE(!(shared_b->stages() & wgpu::ShaderStage::eCompute));

    const auto vs = iface.entry("vs_main");
    const auto fs = iface.entry("fs_main");
    const auto cs = iface.entry("cs_only");
    ASSERT_TRUE(vs && fs && cs);
    EXPECT_EQ(vs->active_bindings().size(), 1u);
    EXPECT_TRUE(vs->uses({0u, 0u}));
    EXPECT_FALSE(vs->uses({1u, 2u}));
    EXPECT_EQ(fs->active_bindings().size(), 2u);
    EXPECT_TRUE(fs->uses({1u, 2u}));
    EXPECT_EQ(cs->active_bindings().size(), 1u);
    EXPECT_TRUE(cs->uses({0u, 1u}));

    // Merge disjoint entries (vs from one shader at set 1, fs from another shader at set 0) -> re-sorted cleanly.
    const auto vs_only = reflect_slang_source(R"slang(
struct Nest { float2 xy; };
struct VParams { Nest single; Nest inner[2]; };
[[vk::binding(0, 1)]] ConstantBuffer<VParams> v_params;
[shader("vertex")]
float4 vs_entry() : SV_Position { return float4(v_params.single.xy + v_params.inner[1].xy, 0.0, 1.0); }
)slang");
    const auto fs_only = reflect_slang_source(R"slang(
struct FParams { float4 tint; };
[[vk::binding(0, 0)]] ConstantBuffer<FParams> f_params;
[shader("fragment")]
float4 fs_entry() : SV_Target0 { return f_params.tint; }
)slang");
    ASSERT_TRUE(vs_only.interface && fs_only.interface);

    const auto merged = ShaderInterface::merge_disjoint(*vs_only.interface, "vs_entry", *fs_only.interface, "fs_entry");
    ASSERT_TRUE(merged);
    ASSERT_EQ(merged->binding_count(), 2u);
    EXPECT_EQ(merged->bindings()[0].id(), (BindingId{0u, 0u}));
    EXPECT_EQ(merged->bindings()[0].name(), "f_params");
    EXPECT_EQ(merged->bindings()[1].id(), (BindingId{1u, 0u}));
    EXPECT_EQ(merged->bindings()[1].name(), "v_params");
    EXPECT_TRUE(merged->bindings()[1].field("single.xy").has_value());
    EXPECT_TRUE(merged->bindings()[1].field("inner[1].xy").has_value());
    EXPECT_EQ((*merged)[merged->entries()[0].id()].name(), "vs_entry");

    // Failure cases for merge_disjoint:
    EXPECT_FALSE(ShaderInterface::merge_disjoint(*vs_only.interface, "vs_entry", *vs_only.interface, "vs_entry"));
    EXPECT_FALSE(ShaderInterface::merge_disjoint(*vs_only.interface, "nope", *fs_only.interface, "fs_entry"));
    EXPECT_FALSE(ShaderInterface::merge_disjoint(*vs_only.interface, "vs_entry", *fs_only.interface, "nope"));

    // Colliding binding slot across separate shaders must fail.
    const auto collide_slot = reflect_slang_source(R"slang(
struct FParams { float4 tint; };
[[vk::binding(0, 1)]] ConstantBuffer<FParams> other_name;
[shader("fragment")]
float4 fs_entry() : SV_Target0 { return other_name.tint; }
)slang");
    ASSERT_TRUE(collide_slot.interface);
    EXPECT_FALSE(ShaderInterface::merge_disjoint(*vs_only.interface, "vs_entry", *collide_slot.interface, "fs_entry"));

    // Colliding binding name at different slot must fail.
    const auto collide_name = reflect_slang_source(R"slang(
struct FParams { float4 tint; };
[[vk::binding(5, 0)]] ConstantBuffer<FParams> v_params;
[shader("fragment")]
float4 fs_entry() : SV_Target0 { return v_params.tint; }
)slang");
    ASSERT_TRUE(collide_name.interface);
    EXPECT_FALSE(ShaderInterface::merge_disjoint(*vs_only.interface, "vs_entry", *collide_name.interface, "fs_entry"));
}

TEST(ShaderReflectionSlang, UnboundedStorageArrayReflectsFixedHeaderPrefixAndUnboundedField) {
    // Check Slang GLSL/storage block with trailing runtime-sized array if supported, or StructuredBuffer of struct w/ matrix.
    const auto compiled = reflect_slang_source(R"slang(
struct Item {
    float4x4 model;
    float3 color;
    float pad;
};
struct StorageBlock {
    uint count;
    Item items[];
};
[[vk::binding(0, 0)]] GLSLShaderStorageBuffer<StorageBlock> storage_buf;
[shader("compute")] [numthreads(1, 1, 1)]
void cs_storage(uint3 tid : SV_DispatchThreadID) {
    if (tid.x < storage_buf.count) {
        storage_buf.items[tid.x].color = float3(1.0, 0.5, 0.25);
    }
}
)slang");
    ASSERT_TRUE(compiled.interface);
    const auto b = compiled.interface->binding("storage_buf");
    ASSERT_TRUE(b);
    EXPECT_TRUE(b->is_buffer());
    EXPECT_TRUE(b->is_buffer_storage_block());
    EXPECT_TRUE(b->is_buffer_read_write());
    const auto st = b->as_struct();
    ASSERT_TRUE(st);
    EXPECT_TRUE(st->has_unbounded_array());
    const auto items = st->field("items");
    ASSERT_TRUE(items);
    EXPECT_TRUE(items->is_array());
    EXPECT_TRUE(items->is_unbounded_array());
    EXPECT_TRUE(items->struct_element(4).has_value());
    const auto color4 = st->resolve_field("items[4].color");
    ASSERT_TRUE(color4);
    EXPECT_EQ(color4->offset(), items->offset() + 4u * items->array_stride() + color4->local_offset());
}

TEST(ShaderReflectionSlang, TopLevelResourceStructSharedTypesAndUnsupportedArrays) {
    const auto compiled = reflect_slang_source(R"slang(
struct Bundle {
    Texture2D<float4> tex;
    SamplerState samp;
};
struct SharedData {
    float4 v;
};
struct PairHolder {
    SharedData first;
    SharedData second;
};
struct StorageBlock {
    uint count;
    float values[];
};
[[vk::binding(0, 0)]] Bundle bundle;
[[vk::binding(2, 0)]] SamplerState samp_arr[2];
[[vk::binding(3, 0)]] GLSLShaderStorageBuffer<StorageBlock> ssbo_arr[2];
[[vk::binding(0, 1)]] ConstantBuffer<SharedData> cb_a;
[[vk::binding(1, 1)]] ConstantBuffer<SharedData> cb_b;
[[vk::binding(2, 1)]] ConstantBuffer<PairHolder> pair_cb;
[[vk::binding(3, 1)]] RWStructuredBuffer<SharedData> rw_out;
[shader("compute")] [numthreads(1, 1, 1)]
void cs_edge(uint3 tid : SV_DispatchThreadID) {
    float4 c = bundle.tex.SampleLevel(bundle.samp, float2(0.5, 0.5), 0.0);
    float4 s = bundle.tex.SampleLevel(samp_arr[0], float2(0.5, 0.5), 0.0);
    rw_out[tid.x].v = c + s + cb_a.v + cb_b.v + pair_cb.first.v + pair_cb.second.v + float(ssbo_arr[0].count);
}
)slang");
    ASSERT_TRUE(compiled.interface);
    const auto& iface = *compiled.interface;

    const auto b_tex = iface.binding("bundle.tex");
    ASSERT_TRUE(b_tex);
    EXPECT_TRUE(b_tex->is_texture_sampled());
    EXPECT_EQ(b_tex->id(), (BindingId{0u, 0u}));

    const auto b_samp = iface.binding("bundle.samp");
    ASSERT_TRUE(b_samp);
    EXPECT_TRUE(b_samp->is_sampler_filtering());
    EXPECT_EQ(b_samp->id(), (BindingId{0u, 1u}));

    const auto sarr = iface.binding("samp_arr");
    ASSERT_TRUE(sarr);
    EXPECT_FALSE(sarr->is_supported());
    EXPECT_EQ(sarr->descriptor_count(), 2u);

    const auto ssarr = iface.binding("ssbo_arr");
    ASSERT_TRUE(ssarr);
    EXPECT_FALSE(ssarr->is_supported());
    EXPECT_EQ(ssarr->descriptor_count(), 2u);

    const auto ca = iface.binding("cb_a");
    const auto cb = iface.binding("cb_b");
    const auto pc = iface.binding("pair_cb");
    ASSERT_TRUE(ca && cb && pc);
    ASSERT_TRUE(ca->as_struct() && cb->as_struct() && pc->as_struct());
    EXPECT_EQ(ca->as_struct()->name(), "SharedData");
    EXPECT_EQ(cb->as_struct()->name(), "SharedData");
    const auto p_first  = pc->field("first");
    const auto p_second = pc->field("second");
    ASSERT_TRUE(p_first && p_second);
    ASSERT_TRUE(p_first->as_struct() && p_second->as_struct());
    EXPECT_EQ(p_first->as_struct()->name(), "SharedData");
    EXPECT_EQ(p_second->as_struct()->name(), "SharedData");
    EXPECT_EQ(p_first->as_struct()->base_offset(), 0u);
    EXPECT_EQ(p_second->as_struct()->base_offset(), 16u);

    const auto ep = iface.entry("cs_edge");
    ASSERT_TRUE(ep);
    EXPECT_TRUE(ep->binding(1u, 0u).has_value());
    EXPECT_FALSE(ep->binding(9u, 9u).has_value());
}

}  // namespace
