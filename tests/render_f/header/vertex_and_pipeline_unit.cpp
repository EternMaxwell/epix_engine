#include <slang-com-ptr.h>
#include <slang.h>

#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/render.hpp>
#include <epix/shader.hpp>
#include <epix/task.hpp>
#include <epix/time.hpp>
#include <epix/window.hpp>
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using namespace epix;
using namespace epix::render;

std::optional<shader::ShaderInterface> reflect_slang(const char* source) {
    Slang::ComPtr<slang::IGlobalSession> global_session;
    if (SLANG_FAILED(slang::createGlobalSession(global_session.writeRef()))) return std::nullopt;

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

    Slang::ComPtr<slang::ISession> session;
    if (SLANG_FAILED(global_session->createSession(session_desc, session.writeRef()))) return std::nullopt;
    Slang::ComPtr<slang::IBlob> diag;
    slang::IModule* mod = session->loadModuleFromSourceString("test_vu", "test_vu.slang", source, diag.writeRef());
    if (!mod) return std::nullopt;

    std::vector<slang::IComponentType*> components{mod};
    std::vector<Slang::ComPtr<slang::IEntryPoint>> owned_eps;
    for (SlangInt32 i = 0; i < mod->getDefinedEntryPointCount(); ++i) {
        Slang::ComPtr<slang::IEntryPoint> ep;
        if (SLANG_SUCCEEDED(mod->getDefinedEntryPoint(i, ep.writeRef())) && ep) {
            components.push_back(ep.get());
            owned_eps.push_back(std::move(ep));
        }
    }
    Slang::ComPtr<slang::IComponentType> composed;
    Slang::ComPtr<slang::IComponentType> linked;
    if (SLANG_FAILED(session->createCompositeComponentType(components.data(), static_cast<SlangInt>(components.size()),
                                                           composed.writeRef(), diag.writeRef()))) {
        return std::nullopt;
    }
    if (SLANG_FAILED(composed->link(linked.writeRef(), diag.writeRef()))) return std::nullopt;
    return shader::ShaderInterface::reflect(*linked);
}

struct TestSpecializerKey {
    std::uint32_t variant = 0;
    bool operator==(const TestSpecializerKey&) const noexcept = default;
};

}  // namespace

template <>
struct std::hash<TestSpecializerKey> {
    std::size_t operator()(const TestSpecializerKey& k) const noexcept {
        return std::hash<std::uint32_t>{}(k.variant);
    }
};

namespace {

struct TestRenderSpecializer {
    using Key = TestSpecializerKey;
    Key specialize(const Key& key, RenderPipelineDescriptor& desc) const {
        const Key canonical{key.variant % 2u};
        desc.set_label("var_" + std::to_string(canonical.variant));
        return canonical;
    }
};

struct TestComputeSpecializer {
    using Key = TestSpecializerKey;
    Key specialize(const Key& key, ComputePipelineDescriptor& desc) const {
        const Key canonical{key.variant % 2u};
        desc.set_label("cvar_" + std::to_string(canonical.variant));
        return canonical;
    }
};

struct TestSpecializedRenderPipe {
    using Key = std::uint32_t;
    RenderPipelineDescriptor specialize(std::uint32_t key) const {
        return RenderPipelineDescriptor{}.set_label("sr_" + std::to_string(key));
    }
};

struct TestSpecializedComputePipe {
    using Key = std::uint32_t;
    ComputePipelineDescriptor specialize(std::uint32_t key) const {
        return ComputePipelineDescriptor{}.set_label("sc_" + std::to_string(key));
    }
};

TEST(render_unit, vertex_buffer_layout_formats_builders_and_hashing) {
    const std::array<std::pair<wgpu::VertexFormat, std::size_t>, 31> format_cases{{
        {wgpu::VertexFormat::eUint8, 1},           {wgpu::VertexFormat::eSint8, 1},
        {wgpu::VertexFormat::eUnorm8, 1},          {wgpu::VertexFormat::eSnorm8, 1},
        {wgpu::VertexFormat::eUint8x2, 2},         {wgpu::VertexFormat::eSint8x2, 2},
        {wgpu::VertexFormat::eUnorm8x2, 2},        {wgpu::VertexFormat::eSnorm8x2, 2},
        {wgpu::VertexFormat::eUint16, 2},          {wgpu::VertexFormat::eSint16, 2},
        {wgpu::VertexFormat::eUnorm16, 2},         {wgpu::VertexFormat::eSnorm16, 2},
        {wgpu::VertexFormat::eFloat16, 2},         {wgpu::VertexFormat::eUint8x4, 4},
        {wgpu::VertexFormat::eSint8x4, 4},         {wgpu::VertexFormat::eUnorm8x4, 4},
        {wgpu::VertexFormat::eSnorm8x4, 4},        {wgpu::VertexFormat::eUint16x2, 4},
        {wgpu::VertexFormat::eSint16x2, 4},        {wgpu::VertexFormat::eUnorm16x2, 4},
        {wgpu::VertexFormat::eSnorm16x2, 4},       {wgpu::VertexFormat::eFloat16x2, 4},
        {wgpu::VertexFormat::eFloat32, 4},         {wgpu::VertexFormat::eUint32, 4},
        {wgpu::VertexFormat::eSint32, 4},          {wgpu::VertexFormat::eUnorm10_10_10_2, 4},
        {wgpu::VertexFormat::eUnorm8x4BGRA, 4},   {wgpu::VertexFormat::eFloat32x2, 8},
        {wgpu::VertexFormat::eFloat32x3, 12},      {wgpu::VertexFormat::eFloat32x4, 16},
        {static_cast<wgpu::VertexFormat>(0xFFFF), 0},
    }};
    for (const auto& [fmt, expected_bytes] : format_cases) {
        EXPECT_EQ(vertex_format_size(fmt), expected_bytes);
    }
    EXPECT_EQ(vertex_format_size(wgpu::VertexFormat::eUint16x4), 8u);
    EXPECT_EQ(vertex_format_size(wgpu::VertexFormat::eSint16x4), 8u);
    EXPECT_EQ(vertex_format_size(wgpu::VertexFormat::eUnorm16x4), 8u);
    EXPECT_EQ(vertex_format_size(wgpu::VertexFormat::eSnorm16x4), 8u);
    EXPECT_EQ(vertex_format_size(wgpu::VertexFormat::eFloat16x4), 8u);
    EXPECT_EQ(vertex_format_size(wgpu::VertexFormat::eUint32x2), 8u);
    EXPECT_EQ(vertex_format_size(wgpu::VertexFormat::eSint32x2), 8u);
    EXPECT_EQ(vertex_format_size(wgpu::VertexFormat::eUint32x3), 12u);
    EXPECT_EQ(vertex_format_size(wgpu::VertexFormat::eSint32x3), 12u);
    EXPECT_EQ(vertex_format_size(wgpu::VertexFormat::eUint32x4), 16u);
    EXPECT_EQ(vertex_format_size(wgpu::VertexFormat::eSint32x4), 16u);

    static_assert(std::is_aggregate_v<RawVertexBufferLayout>);
    static_assert(std::is_aggregate_v<VertexBufferAttribute>);
    static_assert(std::is_aggregate_v<VertexAttribute>);
    static_assert(std::is_aggregate_v<VertexAttributeDescriptor>);

    const std::array formats{wgpu::VertexFormat::eFloat32x3, wgpu::VertexFormat::eFloat32x2,
                             wgpu::VertexFormat::eUint32};
    auto layout = RawVertexBufferLayout::from_vertex_formats(wgpu::VertexStepMode::eVertex, formats)
                      .offset_locations_by(4);
    EXPECT_EQ(layout.array_stride, 24u);
    ASSERT_EQ(layout.attributes.size(), 3u);
    EXPECT_EQ(layout.attributes[0].offset, 0u);
    EXPECT_EQ(layout.attributes[0].shader_location, 4u);
    EXPECT_EQ(layout.attributes[1].offset, 12u);
    EXPECT_EQ(layout.attributes[1].shader_location, 5u);
    EXPECT_EQ(layout.attributes[2].offset, 20u);
    EXPECT_EQ(layout.attributes[2].shader_location, 6u);

    RawVertexBufferLayout manual =
        RawVertexBufferLayout{}
            .set_array_stride(24)
            .set_step_mode(wgpu::VertexStepMode::eVertex)
            .set_attributes(std::array{
                VertexBufferAttribute{}.set_offset(0).set_format(wgpu::VertexFormat::eFloat32x3).set_shader_location(4),
                VertexBufferAttribute{}.set_offset(12).set_format(wgpu::VertexFormat::eFloat32x2).set_shader_location(5),
                VertexBufferAttribute{}.set_offset(20).set_format(wgpu::VertexFormat::eUint32).set_shader_location(6),
            });
    EXPECT_EQ(layout, manual);
    EXPECT_EQ(std::hash<RawVertexBufferLayout>{}(layout), std::hash<RawVertexBufferLayout>{}(manual));

    manual.set_step_mode(wgpu::VertexStepMode::eInstance);
    EXPECT_NE(layout, manual);
    EXPECT_NE(std::hash<RawVertexBufferLayout>{}(layout), std::hash<RawVertexBufferLayout>{}(manual));
}

TEST(render_unit, vertex_attribute_layout_and_interned_vertex_buffer_layouts) {
    constexpr VertexAttributeId pos_id{0};
    constexpr VertexAttributeId nrm_id{1};
    constexpr VertexAttributeId uv_id{2};
    constexpr VertexAttributeId missing_id{99};
    EXPECT_LT(pos_id, nrm_id);

    constexpr VertexAttribute pos_attr{"Position", pos_id, wgpu::VertexFormat::eFloat32x3};
    constexpr VertexAttribute nrm_attr{"Normal", nrm_id, wgpu::VertexFormat::eFloat32x3};
    constexpr VertexAttribute uv_attr{"Uv", uv_id, wgpu::VertexFormat::eFloat32x2};
    constexpr VertexAttribute wrong_pos_fmt{"Position", pos_id, wgpu::VertexFormat::eFloat32x4};
    EXPECT_EQ(static_cast<VertexAttributeId>(pos_attr), pos_id);

    constexpr auto pos_desc_at_2 = pos_attr.at_shader_location(2);
    constexpr auto made_desc     = VertexAttributeDescriptor::make(2, pos_id, "Position");
    EXPECT_EQ(pos_desc_at_2, made_desc);

    VertexAttributeLayout attr_layout;
    EXPECT_EQ(attr_layout.primitive_type, wgpu::PrimitiveTopology::eTriangleList);
    attr_layout.add_attribute(pos_attr);
    attr_layout.add_attribute(nrm_attr);
    attr_layout.add_attribute(uv_attr);
    EXPECT_TRUE(attr_layout.contains_attribute(pos_attr));
    EXPECT_FALSE(attr_layout.contains_attribute(wrong_pos_fmt));
    EXPECT_FALSE(attr_layout.contains_attribute(VertexAttribute{"Other", missing_id, wgpu::VertexFormat::eFloat32}));

    ASSERT_TRUE(attr_layout.get_attribute(pos_attr).has_value());
    EXPECT_EQ(attr_layout.get_attribute(pos_attr)->get(), pos_attr);
    EXPECT_FALSE(attr_layout.get_attribute(wrong_pos_fmt).has_value());
    ASSERT_TRUE(attr_layout.get_attribute(nrm_id).has_value());
    EXPECT_EQ(attr_layout.get_attribute(nrm_id)->get(), nrm_attr);
    EXPECT_FALSE(attr_layout.get_attribute(missing_id).has_value());

    EXPECT_FALSE(attr_layout.get_attribute_mut(wrong_pos_fmt).has_value());
    EXPECT_FALSE(attr_layout.get_attribute_mut(missing_id).has_value());
    ASSERT_TRUE(attr_layout.get_attribute_mut(uv_attr).has_value());
    attr_layout.get_attribute_mut(uv_id)->get().name = "TexCoord0";
    EXPECT_EQ(attr_layout.get_attribute(uv_id)->get().name, "TexCoord0");

    VertexAttributeLayout attr_copy = attr_layout;
    EXPECT_EQ(attr_layout, attr_copy);
    attr_copy.primitive_type = wgpu::PrimitiveTopology::eLineList;
    EXPECT_NE(attr_layout, attr_copy);

    auto raw = RawVertexBufferLayout::from_vertex_formats(
        wgpu::VertexStepMode::eVertex,
        std::array{wgpu::VertexFormat::eFloat32x3, wgpu::VertexFormat::eFloat32x3, wgpu::VertexFormat::eFloat32x2});
    VertexBufferLayout semantic_layout({pos_id, nrm_id, uv_id}, raw);
    EXPECT_TRUE(semantic_layout.contains(pos_id));
    EXPECT_FALSE(semantic_layout.contains(missing_id));
    EXPECT_EQ(semantic_layout.attribute_ids().size(), 3u);
    EXPECT_EQ(semantic_layout.layout(), raw);

    // Remap subset in reversed order [uv -> loc 0, pos -> loc 3]
    const std::array requested{uv_attr.at_shader_location(0), pos_attr.at_shader_location(3)};
    const auto derived = semantic_layout.get_layout(requested);
    ASSERT_TRUE(derived.has_value());
    EXPECT_EQ(derived->array_stride, 32u);
    ASSERT_EQ(derived->attributes.size(), 2u);
    EXPECT_EQ(derived->attributes[0], (VertexBufferAttribute{24, wgpu::VertexFormat::eFloat32x2, 0}));
    EXPECT_EQ(derived->attributes[1], (VertexBufferAttribute{0, wgpu::VertexFormat::eFloat32x3, 3}));

    const std::array bad_req{VertexAttributeDescriptor::make(0, missing_id, "Tangent")};
    const auto missing = semantic_layout.get_layout(bad_req);
    ASSERT_FALSE(missing.has_value());
    EXPECT_EQ(missing.error(), (MissingVertexAttributeError{std::nullopt, missing_id, "Tangent"}));

    // Interning via VertexBufferLayouts & pointer-based equality/hash on VertexBufferLayoutRef
    VertexBufferLayouts pool;
    const auto ref1 = pool.insert(semantic_layout);
    const auto ref2 = pool.insert(VertexBufferLayout({pos_id, nrm_id, uv_id}, raw));
    const auto ref3 = pool.insert(VertexBufferLayout({pos_id, nrm_id}, raw));
    EXPECT_EQ(ref1, ref2);
    EXPECT_EQ(ref1.value.get(), ref2.value.get());
    EXPECT_EQ(std::hash<VertexBufferLayoutRef>{}(ref1), std::hash<VertexBufferLayoutRef>{}(ref2));
    EXPECT_NE(ref1, ref3);
    EXPECT_NE(ref1.value.get(), ref3.value.get());
}

TEST(render_unit, bind_group_layout_descriptor_equality_and_cache) {
    const auto entry_buf = wgpu::BindGroupLayoutEntry{}
                               .setBinding(0)
                               .setVisibility(wgpu::ShaderStage::eVertex)
                               .setBuffer(wgpu::BufferBindingLayout{}
                                              .setType(wgpu::BufferBindingType::eUniform)
                                              .setHasDynamicOffset(wgpu::Bool{false})
                                              .setMinBindingSize(16));
    const auto entry_tex = wgpu::BindGroupLayoutEntry{}
                               .setBinding(1)
                               .setVisibility(wgpu::ShaderStage::eFragment)
                               .setTexture(wgpu::TextureBindingLayout{}
                                               .setViewDimension(wgpu::TextureViewDimension::e2D)
                                               .setSampleType(wgpu::TextureSampleType::eFloat)
                                               .setMultisampled(wgpu::Bool{false}));
    const auto entry_smp = wgpu::BindGroupLayoutEntry{}
                               .setBinding(2)
                               .setVisibility(wgpu::ShaderStage::eFragment)
                               .setSampler(wgpu::SamplerBindingLayout{}.setType(wgpu::SamplerBindingType::eFiltering));
    const auto entry_st  = wgpu::BindGroupLayoutEntry{}
                              .setBinding(3)
                              .setVisibility(wgpu::ShaderStage::eCompute)
                              .setStorageTexture(wgpu::StorageTextureBindingLayout{}
                                                     .setViewDimension(wgpu::TextureViewDimension::e2D)
                                                     .setAccess(wgpu::StorageTextureAccess::eWriteOnly)
                                                     .setFormat(wgpu::TextureFormat::eRGBA8Unorm));

    const std::array span_entries{entry_buf, entry_tex, entry_smp, entry_st};
    const auto d1 = BindGroupLayoutDescriptor::create("l1", std::span<const wgpu::BindGroupLayoutEntry>{span_entries});
    auto d2       = BindGroupLayoutDescriptor{}.set_label("l1").set_entries(std::vector<wgpu::BindGroupLayoutEntry>(
        span_entries.begin(), span_entries.end()));
    EXPECT_EQ(d1, d2);
    EXPECT_EQ(BindGroupLayoutDescriptorHash{}(d1), BindGroupLayoutDescriptorHash{}(d2));

    auto d_span = BindGroupLayoutDescriptor{}.set_label("l1").set_entries(
        std::span<const wgpu::BindGroupLayoutEntry>{span_entries});
    EXPECT_EQ(d1, d_span);

    auto diff_label = d2;
    diff_label.set_label("other");
    EXPECT_NE(d1, diff_label);

    auto diff_len = d2;
    diff_len.entries.pop_back();
    EXPECT_NE(d1, diff_len);

    auto diff_binding = d2;
    diff_binding.entries[0].setBinding(9);
    EXPECT_NE(d1, diff_binding);

    auto diff_buf = d2;
    diff_buf.entries[0].buffer.setHasDynamicOffset(wgpu::Bool{true});
    EXPECT_NE(d1, diff_buf);

    auto diff_tex = d2;
    diff_tex.entries[1].texture.setMultisampled(wgpu::Bool{true});
    EXPECT_NE(d1, diff_tex);

    auto diff_smp = d2;
    diff_smp.entries[2].sampler.setType(wgpu::SamplerBindingType::eComparison);
    EXPECT_NE(d1, diff_smp);

    auto diff_st = d2;
    diff_st.entries[3].storageTexture.setFormat(wgpu::TextureFormat::eRGBA16Float);
    EXPECT_NE(d1, diff_st);
}

TEST(render_unit, pipeline_descriptors_and_specializers_and_schedule) {
    auto bgl0 = BindGroupLayoutDescriptor::create(
        "g0", std::vector{wgpu::BindGroupLayoutEntry{}
                              .setBinding(0)
                              .setVisibility(wgpu::ShaderStage::eVertex)
                              .setBuffer(wgpu::BufferBindingLayout{}
                                             .setType(wgpu::BufferBindingType::eUniform)
                                             .setMinBindingSize(16))});
    auto bgl2 = BindGroupLayoutDescriptor::create(
        "g2", std::vector{wgpu::BindGroupLayoutEntry{}
                              .setBinding(0)
                              .setVisibility(wgpu::ShaderStage::eFragment)
                              .setSampler(wgpu::SamplerBindingLayout{}.setType(wgpu::SamplerBindingType::eFiltering))});

    auto vb = RawVertexBufferLayout::from_vertex_formats(wgpu::VertexStepMode::eVertex,
                                                         std::array{wgpu::VertexFormat::eFloat32x3});
    RenderPipelineDescriptor rd1;
    rd1.set_label("rp")
        .set_layout_policy(PipelineLayoutPolicy::Reflected)
        .set_layout(0, bgl0)
        .set_layout(2, bgl2)
        .set_push_constant_ranges(std::array{PushConstantRange{wgpu::ShaderStage::eVertex, 0, 16}})
        .set_vertex(VertexState{}
                        .set_entry_point("vs_main")
                        .set_buffer(0, vb)
                        .set_specialization([](shader::ShaderSpecializations& s) {
                            s.add_define("MODE", shader::ShaderSpecialization::define(1));
                        })
                        .add_specialization(
                            shader::ShaderSpecializations{}.add_define("EXTRA", shader::ShaderSpecialization::define(true))))
        .set_primitive(wgpu::PrimitiveState{}.setTopology(wgpu::PrimitiveTopology::eTriangleList))
        .set_depth_stencil(wgpu::DepthStencilState{}.setFormat(wgpu::TextureFormat::eDepth24Plus))
        .set_multisample(wgpu::MultisampleState{}.setCount(1).setMask(~0u));
    EXPECT_FALSE(rd1.fragment_mut());
    rd1.set_fragment(FragmentState{}
                         .set_entry_point("fs_main")
                         .add_target(wgpu::ColorTargetState{}
                                         .setFormat(wgpu::TextureFormat::eRGBA8Unorm)
                                         .setBlend(wgpu::BlendState{}))
                         .set_specialization([](shader::ShaderSpecializations& s) {
                             s.add_define("F", shader::ShaderSpecialization::define(2));
                         })
                         .add_specialization(
                             shader::ShaderSpecializations{}.add_define("G", shader::ShaderSpecialization::define(3))));
    ASSERT_TRUE(rd1.fragment_mut());

    RenderPipelineDescriptor rd2 = rd1;
    EXPECT_EQ(rd1, rd2);
    rd2.fragment_mut().value()->targets[0].setFormat(wgpu::TextureFormat::eBGRA8Unorm);
    EXPECT_NE(rd1, rd2);

    rd2 = rd1;
    rd2.fragment_mut().value()->targets.clear();
    EXPECT_NE(rd1, rd2);

    rd2 = rd1;
    rd2.depth_stencil->setDepthCompare(wgpu::CompareFunction::eLess);
    EXPECT_NE(rd1, rd2);

    rd2 = rd1;
    rd2.vertex.set_buffers(std::array{vb});
    EXPECT_EQ(rd1, rd2);
    rd2.set_layouts(std::array<std::optional<BindGroupLayoutDescriptor>, 2>{bgl0, bgl2});
    EXPECT_NE(rd1, rd2);

    ComputePipelineDescriptor cd1 =
        ComputePipelineDescriptor{}
            .set_label("cp")
            .set_layout_policy(PipelineLayoutPolicy::Native)
            .add_layout(bgl0)
            .set_layout(2, bgl2)
            .set_push_constant_ranges(std::array{PushConstantRange{wgpu::ShaderStage::eCompute, 0, 8}})
            .set_specialization([](shader::ShaderSpecializations& s) {
                s.add_define("X", shader::ShaderSpecialization::define(4));
            })
            .add_specialization(
                shader::ShaderSpecializations{}.add_define("Y", shader::ShaderSpecialization::define(5)))
            .set_entry_point("cs_main");
    ComputePipelineDescriptor cd2 = cd1;
    EXPECT_EQ(cd1, cd2);
    cd2.set_entry_point("other");
    EXPECT_NE(cd1, cd2);

    std::optional<app::App> app_opt;
    try {
        task::IoTaskPool::get_or_init(task::TaskPoolBuilder{}.num_threads(4).build());
        auto app = app::App::create();
        app.add_events<window::WindowClosed>();
        app.add_plugins(assets::AssetPlugin{}, RenderPlugin{.synchronous_pipeline_compilation = true});
        app_opt.emplace(std::move(app));
    } catch (const std::runtime_error& e) {
        if (std::string_view(e.what()) != "Failed to request WebGPU adapter") throw;
        GTEST_SKIP() << e.what();
    }

    auto& server = app_opt->sub_app_mut(Render).world_mut().resource_mut<PipelineServer>();

    Variants<RenderPipeline, TestRenderSpecializer> rvar(TestRenderSpecializer{}, rd1);
    const auto r_k0 = rvar.specialize(server, {0});
    const auto r_k2 = rvar.specialize(server, {2});
    const auto r_k0_again = rvar.specialize(server, {0});
    EXPECT_EQ(r_k0, r_k2);
    EXPECT_EQ(r_k0, r_k0_again);
    server.block_on_render_pipeline(r_k0);
    EXPECT_EQ(Specializable<RenderPipeline>{}.get_descriptor(server, r_k0).label, "var_0");

    Variants<ComputePipeline, TestComputeSpecializer> cvar(TestComputeSpecializer{}, cd1);
    const auto c_k1 = cvar.specialize(server, {1});
    const auto c_k3 = cvar.specialize(server, {3});
    EXPECT_EQ(c_k1, c_k3);
    server.block_on_compute_pipeline(c_k1);
    EXPECT_EQ(Specializable<ComputePipeline>{}.get_descriptor(server, c_k1).label, "cvar_1");

    SpecializedRenderPipelines<TestSpecializedRenderPipe> sr;
    const auto sr_id = sr.specialize(server, TestSpecializedRenderPipe{}, 7);
    EXPECT_EQ(sr.specialize(server, TestSpecializedRenderPipe{}, 7), sr_id);

    SpecializedComputePipelines<TestSpecializedComputePipe> sc;
    const auto sc_id = sc.specialize(server, TestSpecializedComputePipe{}, 9);
    EXPECT_EQ(sc.specialize(server, TestSpecializedComputePipe{}, 9), sc_id);

    EXPECT_THROW(Specializable<RenderPipeline>{}.get_descriptor(server, CachedRenderPipelineId{99999}),
                 std::runtime_error);
    EXPECT_THROW(Specializable<ComputePipeline>{}.get_descriptor(server, CachedComputePipelineId{99999}),
                 std::runtime_error);

    // Server accessors, pending new_pipelines checks, and out-of-range lookups
    EXPECT_EQ(server.pipeline_count(), 2u);
    (void)server.waiting_pipeline_count();
    for (const auto waiting_id : server.waiting_pipelines()) {
        (void)waiting_id;
    }
    EXPECT_TRUE(server.get_render_pipeline_state(r_k0));
    EXPECT_FALSE(server.get_render_pipeline_state(CachedRenderPipelineId{99999}));
    EXPECT_TRUE(server.get_compute_pipeline_state(c_k1));
    EXPECT_FALSE(server.get_compute_pipeline_state(CachedComputePipelineId{99999}));
    EXPECT_FALSE(server.get_render_pipeline_descriptor(CachedRenderPipelineId{c_k1.get()}));
    EXPECT_FALSE(server.get_compute_pipeline_descriptor(CachedComputePipelineId{r_k0.get()}));

    const auto pending_r = server.queue_render_pipeline(rd1);
    const auto pending_c = server.queue_compute_pipeline(cd1);
    EXPECT_TRUE(std::holds_alternative<GetPipelineNotReady>(server.get_render_pipeline(pending_r).error()));
    EXPECT_TRUE(std::holds_alternative<GetPipelineNotReady>(server.get_compute_pipeline(pending_c).error()));
    server.block_on_render_pipeline(CachedRenderPipelineId{99999});
    server.block_on_compute_pipeline(CachedComputePipelineId{99999});

    // Direct BindGroupLayoutCache + LayoutCache with push constants + move-assign no-device PipelineServer
    const auto& dev = app_opt->sub_app_mut(Render).world().resource<wgpu::Device>();
    BindGroupLayoutCache bgl_cache;
    auto native_bgl0 = bgl_cache.get(dev, bgl0);
    EXPECT_EQ(bgl_cache.get(dev, bgl0).id(), native_bgl0.id());
    (void)bgl_cache.get(dev, bgl2);
    EXPECT_EQ(bgl_cache.size(), 2u);

    {
        dev.pushErrorScope(wgpu::ErrorFilter::eValidation);
        LayoutCache l_cache;
        const std::array push_ranges{PushConstantRange{wgpu::ShaderStage::eCompute, 0, 16}};
        const std::array bgl_arr{native_bgl0};
        auto pl1 = l_cache.get(dev, bgl_arr, push_ranges);
        auto pl2 = l_cache.get(dev, bgl_arr, push_ranges);
        if (pl1 && pl2) EXPECT_TRUE(pl1 == pl2);
        wgpu::PopErrorScopeCallbackInfo pop_cb{};
        pop_cb.setMode(wgpu::CallbackMode::eAllowProcessEvents)
            .setCallback([](wgpu::PopErrorScopeStatus, wgpu::ErrorType, wgpu::StringView) {});
        dev.popErrorScope(pop_cb);
        dev.poll(wgpu::Bool{true});
    }

    PipelineServer empty_srv1(wgpu::Device{}, true);
    PipelineServer empty_srv2(wgpu::Device{}, false);
    empty_srv2 = std::move(empty_srv1);
    EXPECT_EQ(empty_srv2.pipeline_count(), 0u);
}

TEST(render_unit, native_pipeline_with_sparse_layouts_and_push_constants_and_reflection_variants) {
    std::optional<app::App> app_opt;
    try {
        task::IoTaskPool::get_or_init(task::TaskPoolBuilder{}.num_threads(4).build());
        auto app = app::App::create();
        app.add_events<window::WindowClosed>();
        app.add_plugins(time::TimePlugin{}, assets::AssetPlugin{}, RenderPlugin{.synchronous_pipeline_compilation = true});
        app_opt.emplace(std::move(app));
    } catch (const std::runtime_error& e) {
        if (std::string_view(e.what()) != "Failed to request WebGPU adapter") throw;
        GTEST_SKIP() << e.what();
    }
    auto& app = *app_opt;

    auto wgsl_native = app.resource_mut<assets::Assets<shader::Shader>>().add(shader::Shader::from_wgsl(R"wgsl(
@group(1) @binding(0) var<storage, read_write> out_buf : array<u32>;
@compute @workgroup_size(1)
fn main(@builtin(global_invocation_id) id : vec3<u32>) {
    out_buf[id.x] = 42u;
}
)wgsl", "native_sparse.wgsl"));

    // Two disjointly written shaders that illegally share binding (0, 0) -> IncompatibleReflectedLayout
    auto& shaders = app.resource_mut<assets::Assets<shader::Shader>>();
    auto vs_conflict = shaders.add(shader::Shader::from_slang(R"slang(
struct U { float4 v; };
[[vk::binding(0, 0)]] ConstantBuffer<U> u_vs;
[shader("vertex")]
float4 vs_main(uint idx : SV_VulkanVertexID) : SV_Position { return u_vs.v; }
)slang", "conflict_vs.slang"));
    auto fs_conflict = shaders.add(shader::Shader::from_slang(R"slang(
struct U { float4 v; };
[[vk::binding(0, 0)]] ConstantBuffer<U> u_fs;
[shader("fragment")]
float4 fs_main() : SV_Target0 { return u_fs.v; }
)slang", "conflict_fs.slang"));

    const auto wgsl_render = shaders.add(shader::Shader::from_wgsl(R"wgsl(
@vertex fn vs_main() -> @builtin(position) vec4<f32> { return vec4<f32>(0.0, 0.0, 0.0, 1.0); }
@fragment fn fs_main() -> @location(0) vec4<f32> { return vec4<f32>(1.0); }
)wgsl", "native_min_render.wgsl"));

    app.update();
    auto& render_app = app.sub_app_mut(Render);
    render_app.extract(app);
    render_app.update();

    auto& server = render_app.world_mut().resource_mut<PipelineServer>();

    const auto native_render_id = server.queue_render_pipeline(
        RenderPipelineDescriptor{}
            .set_label("native_render_ok")
            .set_vertex(VertexState{}.set_shader(wgsl_render).set_entry_point("vs_main"))
            .set_fragment(FragmentState{}.set_shader(wgsl_render).set_entry_point("fs_main").add_target(
                wgpu::ColorTargetState{}.setFormat(wgpu::TextureFormat::eRGBA8Unorm))));
    server.block_on_render_pipeline(native_render_id);
    ASSERT_TRUE(server.get_render_pipeline(native_render_id));
    const auto wrong_c = server.get_compute_pipeline(CachedComputePipelineId{native_render_id.get()});
    ASSERT_FALSE(wrong_c);
    EXPECT_EQ(std::get<PipelineError>(std::get<PipelineServerError>(wrong_c.error())), PipelineError::CreationFailure);

    // Use Native sparse layout (gap at index 0 -> std::nullopt, explicit layout at set 1) + push constants
    auto set1_desc = BindGroupLayoutDescriptor::create(
        "native_set1",
        std::vector<wgpu::BindGroupLayoutEntry>{wgpu::BindGroupLayoutEntry{}
                                                   .setBinding(0)
                                                   .setVisibility(wgpu::ShaderStage::eCompute)
                                                   .setBuffer(wgpu::BufferBindingLayout{}
                                                                  .setType(wgpu::BufferBindingType::eStorage)
                                                                  .setMinBindingSize(4))});
    const auto native_id = server.queue_compute_pipeline(
        ComputePipelineDescriptor{}
            .set_label("native_sparse_test")
            .set_layout_policy(PipelineLayoutPolicy::Native)
            .set_layout(1, set1_desc)
            .set_shader(wgsl_native)
            .set_entry_point("main"));
    const auto bad_merge_id = server.queue_render_pipeline(
        RenderPipelineDescriptor{}
            .set_label("conflict_reflected")
            .set_layout_policy(PipelineLayoutPolicy::Reflected)
            .set_vertex(VertexState{}.set_shader(vs_conflict).set_entry_point("vs_main"))
            .set_fragment(FragmentState{}.set_shader(fs_conflict).set_entry_point("fs_main").add_target(
                wgpu::ColorTargetState{}.setFormat(wgpu::TextureFormat::eRGBA8Unorm))));
    server.block_on_compute_pipeline(native_id);
    server.block_on_render_pipeline(bad_merge_id);

    const auto native_res = server.get_compute_pipeline(native_id);
    ASSERT_TRUE(native_res);
    ASSERT_EQ(native_res->get().bind_group_layouts().size(), 2u);
    EXPECT_EQ(native_res->get().bind_group_layout(1)->id(), server.get_bind_group_layout(set1_desc).id());

    const auto bad_merge = server.get_render_pipeline(bad_merge_id);
    ASSERT_FALSE(bad_merge);
    EXPECT_EQ(std::get<PipelineError>(std::get<PipelineServerError>(bad_merge.error())),
              PipelineError::IncompatibleReflectedLayout);

    // Direct Slang reflection inspection covering all wgpu reflection fields & to_layout_entry branches
    const auto iface_opt = reflect_slang(R"slang(
[[vk::binding(0, 0)]] Texture2D<float4> tex_f;
[[vk::binding(1, 0)]] Texture2D<int4> tex_i;
[[vk::binding(2, 0)]] Texture2D<uint4> tex_u;
[[vk::binding(3, 0)]] Texture2DMS<float4> tex_ms;
[[vk::binding(4, 0)]] [format("rgba8")] WTexture2D<float4> tex_w;
[[vk::binding(5, 0)]] [format("rgba8")] RWTexture2D<float4> tex_rw;
[[vk::binding(6, 0)]] SamplerState smp_filt;
[[vk::binding(7, 0)]] SamplerComparisonState smp_cmp;
[[vk::binding(8, 0)]] StructuredBuffer<float4> ro_buf;
[[vk::binding(9, 0)]] RWStructuredBuffer<float4> rw_buf;
[[vk::binding(10, 0)]] Texture2D<float> shadow_tex;
[[vk::binding(11, 0)]] Texture2D<float4> bindless_arr[];
[shader("compute")] [numthreads(1, 1, 1)]
void cs_inspect(uint3 id : SV_DispatchThreadID) {
    float4 c = tex_f.Load(int3(0, 0, 0)) + float4(tex_i.Load(int3(0, 0, 0))) + float4(tex_u.Load(int3(0, 0, 0)));
    c += tex_ms.Load(int2(0, 0), 0);
    c += tex_f.SampleLevel(smp_filt, float2(0.5, 0.5), 0);
    c.x += shadow_tex.SampleCmpLevelZero(smp_cmp, float2(0.5, 0.5), 0.5);
    c += bindless_arr[0].Load(int3(0, 0, 0));
    tex_w.Store(uint2(0, 0), c);
    tex_rw[uint2(0, 0)] = c + ro_buf[0];
    rw_buf[0]           = c;
}
)slang");
    ASSERT_TRUE(iface_opt);
    const auto& iface = *iface_opt;

    const auto chk = [&](std::string_view name, auto pred) {
        const auto b = iface.binding(name);
        ASSERT_TRUE(b) << name;
        const auto entry = b->to_layout_entry();
        ASSERT_TRUE(entry) << name;
        pred(*b, *entry);
    };
    chk("tex_f", [](shader::BindingView b, const wgpu::BindGroupLayoutEntry& e) {
        EXPECT_EQ(b.texture_sample_type(), wgpu::TextureSampleType::eFloat);
        EXPECT_EQ(e.texture.sampleType, wgpu::TextureSampleType::eFloat);
    });
    chk("tex_i", [](shader::BindingView b, const wgpu::BindGroupLayoutEntry& e) {
        EXPECT_EQ(b.texture_sample_type(), wgpu::TextureSampleType::eSint);
        EXPECT_EQ(e.texture.sampleType, wgpu::TextureSampleType::eSint);
    });
    chk("tex_u", [](shader::BindingView b, const wgpu::BindGroupLayoutEntry& e) {
        EXPECT_EQ(b.texture_sample_type(), wgpu::TextureSampleType::eUint);
        EXPECT_EQ(e.texture.sampleType, wgpu::TextureSampleType::eUint);
    });
    chk("tex_w", [](shader::BindingView b, const wgpu::BindGroupLayoutEntry& e) {
        EXPECT_EQ(b.storage_texture_access(), wgpu::StorageTextureAccess::eWriteOnly);
        EXPECT_EQ(e.storageTexture.access, wgpu::StorageTextureAccess::eWriteOnly);
    });
    chk("tex_rw", [](shader::BindingView b, const wgpu::BindGroupLayoutEntry& e) {
        EXPECT_EQ(b.storage_texture_access(), wgpu::StorageTextureAccess::eReadWrite);
        EXPECT_EQ(e.storageTexture.format, wgpu::TextureFormat::eRGBA8Unorm);
    });
    chk("smp_filt", [](shader::BindingView b, const wgpu::BindGroupLayoutEntry& e) {
        EXPECT_EQ(b.sampler_type(), wgpu::SamplerBindingType::eFiltering);
        EXPECT_EQ(e.sampler.type, wgpu::SamplerBindingType::eFiltering);
    });
    chk("smp_cmp", [](shader::BindingView b, const wgpu::BindGroupLayoutEntry& e) {
        EXPECT_EQ(b.sampler_type(), wgpu::SamplerBindingType::eComparison);
        EXPECT_EQ(e.sampler.type, wgpu::SamplerBindingType::eComparison);
    });
    chk("ro_buf", [](shader::BindingView b, const wgpu::BindGroupLayoutEntry& e) {
        EXPECT_EQ(b.buffer_type(), wgpu::BufferBindingType::eReadOnlyStorage);
        EXPECT_EQ(e.buffer.type, wgpu::BufferBindingType::eReadOnlyStorage);
    });
    chk("rw_buf", [](shader::BindingView b, const wgpu::BindGroupLayoutEntry& e) {
        EXPECT_EQ(b.buffer_type(), wgpu::BufferBindingType::eStorage);
        EXPECT_EQ(e.buffer.type, wgpu::BufferBindingType::eStorage);
    });

    const auto arr = iface.binding("bindless_arr");
    ASSERT_TRUE(arr);
    EXPECT_FALSE(arr->to_layout_entry());
    EXPECT_EQ(iface.binding("ro_buf")->texture_sample_type(), wgpu::TextureSampleType::eUndefined);
    EXPECT_EQ(iface.binding("ro_buf")->sampler_type(), wgpu::SamplerBindingType::eUndefined);
}

}  // namespace
