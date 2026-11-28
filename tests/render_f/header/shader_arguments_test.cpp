#include <slang-com-ptr.h>
#include <slang.h>

#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/render.hpp>
#include <epix/shader.hpp>
#include <epix/task.hpp>
#include <epix/time.hpp>
#include <epix/window.hpp>
#include <glm/glm.hpp>
#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <expected>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <vector>

namespace {
using namespace epix;
using namespace epix::render;

std::shared_ptr<const shader::ShaderInterface> reflect_slang(const char* source) {
    Slang::ComPtr<slang::IGlobalSession> global_session;
    if (SLANG_FAILED(slang::createGlobalSession(global_session.writeRef()))) return nullptr;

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
    if (SLANG_FAILED(global_session->createSession(session_desc, session.writeRef()))) return nullptr;
    Slang::ComPtr<slang::IBlob> diag;
    slang::IModule* mod = session->loadModuleFromSourceString("test_sa", "test_sa.slang", source, diag.writeRef());
    if (!mod) return nullptr;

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
        return nullptr;
    }
    if (SLANG_FAILED(composed->link(linked.writeRef(), diag.writeRef()))) return nullptr;
    auto reflected = shader::ShaderInterface::reflect(*linked);
    if (!reflected) return nullptr;
    return std::make_shared<const shader::ShaderInterface>(std::move(*reflected));
}

app::App make_gpu_app() {
    task::IoTaskPool::get_or_init(task::TaskPoolBuilder{}.num_threads(4).build());
    auto app = app::App::create();
    app.add_events<window::WindowClosed>();
    app.add_plugins(time::TimePlugin{}, assets::AssetPlugin{}, RenderPlugin{.synchronous_pipeline_compilation = true});
    return app;
}

TEST(shader_arguments_test, multi_set_render_pipeline_and_inplace_uniform_writer_gpu) {
    std::optional<app::App> app_opt;
    try {
        app_opt.emplace(make_gpu_app());
    } catch (const std::runtime_error& e) {
        if (std::string_view(e.what()) != "Failed to request WebGPU adapter") throw;
        GTEST_SKIP() << e.what();
    }
    auto& app = *app_opt;

    auto shader_handle = app.resource_mut<assets::Assets<shader::Shader>>().add(shader::Shader::from_slang(R"slang(
struct ViewParams {
    float4 tint;
    bool2 mask;
};
struct MatParams {
    float weight[2];
    float2 uv_scale;
};
struct DrawItem {
    float4 add_color;
};

[[vk::binding(0, 0)]] ConstantBuffer<ViewParams> u_view;
[[vk::binding(0, 1)]] ConstantBuffer<MatParams> u_mat;
[[vk::binding(1, 1)]] Texture2D<float4> albedo_tex;
[[vk::binding(2, 1)]] SamplerState linear_smp;
[[vk::binding(0, 2)]] StructuredBuffer<DrawItem> draw_items;

struct VSIn {
    [[vk::location(0)]] float2 pos : POSITION;
};
struct VSOut {
    float4 pos : SV_Position;
};

[shader("vertex")]
VSOut vs_main(VSIn input) {
    VSOut o;
    o.pos = float4(input.pos, 0.0, 1.0);
    return o;
}

[shader("fragment")]
float4 fs_main() : SV_Target0 {
    float4 texel = albedo_tex.Sample(linear_smp, float2(0.5, 0.5) * u_mat.uv_scale);
    float w = u_mat.weight[0] + u_mat.weight[1];
    float4 base = texel * w + draw_items[0].add_color;
    return float4(u_view.mask.x ? base.r + u_view.tint.r : 0.0,
                  u_view.mask.y ? base.g + u_view.tint.g : 0.0,
                  base.b + u_view.tint.b,
                  1.0);
}
)slang", "multi_set_render.slang"));

    app.update();
    auto& render_app = app.sub_app_mut(Render);
    render_app.extract(app);
    render_app.update();

    const auto& server = render_app.world().resource<PipelineServer>();
    const auto vbl = RawVertexBufferLayout::from_vertex_formats(wgpu::VertexStepMode::eVertex,
                                                                 std::array{wgpu::VertexFormat::eFloat32x2});
    const auto draw_layout = BindGroupLayoutDescriptor::create(
        "shared draw layout",
        std::vector<wgpu::BindGroupLayoutEntry>{
            wgpu::BindGroupLayoutEntry{}.setBinding(0).setVisibility(wgpu::ShaderStage::eFragment).setBuffer(
                wgpu::BufferBindingLayout{}.setType(wgpu::BufferBindingType::eReadOnlyStorage)),
            wgpu::BindGroupLayoutEntry{}.setBinding(1).setVisibility(wgpu::ShaderStage::eFragment).setBuffer(
                wgpu::BufferBindingLayout{}.setMinBindingSize(16)),
        });
    const auto pid = server.queue_render_pipeline(
        RenderPipelineDescriptor{}
            .set_label("multi_set_quad")
            .set_layout_policy(PipelineLayoutPolicy::Reflected)
            .set_layout(2, draw_layout)
            .set_vertex(VertexState{}.set_shader(shader_handle).set_entry_point("vs_main").set_buffer(0, vbl))
            .set_primitive(wgpu::PrimitiveState{}.setTopology(wgpu::PrimitiveTopology::eTriangleList))
            .set_multisample(wgpu::MultisampleState{}.setCount(1).setMask(~0u))
            .set_fragment(FragmentState{}
                              .set_shader(shader_handle)
                              .set_entry_point("fs_main")
                              .add_target(wgpu::ColorTargetState{}
                                              .setFormat(wgpu::TextureFormat::eRGBA8Unorm)
                                              .setWriteMask(wgpu::ColorWriteMask::eAll))));

    std::optional<RenderPipeline> pipe_opt;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    while (std::chrono::steady_clock::now() < deadline) {
        app.update();
        render_app.extract(app);
        render_app.update();
        if (const auto res = server.get_render_pipeline(pid)) {
            pipe_opt = res->get();
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_TRUE(pipe_opt);
    const auto& pipe = *pipe_opt;
    const auto descriptor = server.get_render_pipeline_descriptor(pid);
    ASSERT_TRUE(descriptor);
    EXPECT_EQ(&pipe.descriptor(), &descriptor->get());
    ASSERT_EQ(pipe.bind_group_layouts().size(), 3u);

    const auto& device = render_app.world().resource<wgpu::Device>();
    const auto& queue  = render_app.world().resource<wgpu::Queue>();

    // Full-screen triangle vertex buffer using epix::render::VertexBufferLayout
    const std::array<glm::vec2, 3> tri{glm::vec2(-1.0f, -1.0f), glm::vec2(3.0f, -1.0f), glm::vec2(-1.0f, 3.0f)};
    const auto vb = device.createBuffer(wgpu::BufferDescriptor{}
                                            .setSize(sizeof(tri))
                                            .setUsage(wgpu::BufferUsage::eVertex | wgpu::BufferUsage::eCopyDst));
    queue.writeBuffer(vb, 0, tri.data(), sizeof(tri));

    // 1x1 RGBA8 texture (100, 120, 40, 255)
    const auto tex = device.createTexture(wgpu::TextureDescriptor{}
                                              .setDimension(wgpu::TextureDimension::e2D)
                                              .setSize({1, 1, 1})
                                              .setMipLevelCount(1)
                                              .setSampleCount(1)
                                              .setFormat(wgpu::TextureFormat::eRGBA8Unorm)
                                              .setUsage(wgpu::TextureUsage::eTextureBinding | wgpu::TextureUsage::eCopyDst));
    const std::array<std::uint8_t, 4> tex_pixel{50, 100, 20, 255};
    queue.writeTexture(wgpu::TexelCopyTextureInfo{}.setTexture(tex), tex_pixel.data(), 4,
                       wgpu::TexelCopyBufferLayout{}.setBytesPerRow(256).setRowsPerImage(1), {1, 1, 1});
    const auto smp = device.createSampler(wgpu::SamplerDescriptor{});

    // set 0: pipeline-free single-set with caller-owned persistent buffer + UniformWriter for frame 2 update
    const auto& iface = pipe.shared_interface();
    const auto u_view_bv = iface->binding("u_view");
    ASSERT_TRUE(u_view_bv);
    const std::uint64_t view_buf_size = (u_view_bv->size() + 3u) & ~std::size_t{3};
    const auto persistent_view_buf    = device.createBuffer(
        wgpu::BufferDescriptor{}.setSize(view_buf_size).setUsage(wgpu::BufferUsage::eUniform | wgpu::BufferUsage::eCopyDst));

    std::vector<std::byte> view_cpu(u_view_bv->size());
    std::vector<std::uint8_t> view_mask(u_view_bv->size());
    auto writer_exp = UniformWriter::create(*u_view_bv, view_cpu, view_mask);
    ASSERT_TRUE(writer_exp);
    EXPECT_EQ(writer_exp->byte_size(), u_view_bv->size());
    EXPECT_EQ(writer_exp->bytes().size(), u_view_bv->size());
    ASSERT_TRUE(writer_exp->set(*writer_exp->field("tint"), glm::vec4(0.1f, 0.2f, 0.3f, 0.0f)));
    ASSERT_TRUE(writer_exp->set(*writer_exp->field("mask"), std::array<bool, 2>{true, true}));
    ASSERT_TRUE(writer_exp->validate_complete());
    queue.writeBuffer(persistent_view_buf, 0, view_cpu.data(), view_cpu.size());

    auto set0_args = ShaderArguments::create(iface, *pipe.bind_group_layout(0), 0);
    ASSERT_TRUE(set0_args);
    EXPECT_TRUE(set0_args->is_single_set());
    EXPECT_EQ(set0_args->target_set(), 0u);
    ASSERT_TRUE(set0_args->uniform(*set0_args->binding("u_view"), BufferBinding{persistent_view_buf}));
    auto group0_res = set0_args->build_group(device);
    ASSERT_TRUE(group0_res);

    // set 1: pipeline single-set using custom UploadFn returning std::expected<BufferBinding, int> + texture(tex, desc)
    auto set1_args = ShaderArguments::create(pipe, 1);
    ASSERT_TRUE(set1_args);
    ASSERT_TRUE(set1_args->set(*set1_args->field("u_mat", "weight"), std::array<float, 2>{0.5f, 0.5f}));
    ASSERT_TRUE(set1_args->set(*set1_args->field("u_mat", "uv_scale"), glm::vec2(1.0f, 1.0f)));
    ASSERT_TRUE(set1_args->texture(*set1_args->binding("albedo_tex"), tex));
    ASSERT_TRUE(set1_args->sampler(*set1_args->binding("linear_smp"), smp));
    wgpu::Buffer uploaded_mat_buf;
    auto group1_res = set1_args->build_group(
        device, [&](shader::BindingId id, std::span<const std::byte> data) -> std::expected<BufferBinding, int> {
            EXPECT_EQ(id, (shader::BindingId{1, 0}));
            const auto aligned = std::max<std::uint64_t>(4u, (data.size() + 3u) & ~3u);
            uploaded_mat_buf   = device.createBuffer(wgpu::BufferDescriptor{}
                                                       .setSize(aligned)
                                                       .setUsage(wgpu::BufferUsage::eUniform | wgpu::BufferUsage::eCopyDst));
            queue.writeBuffer(uploaded_mat_buf, 0, data.data(), data.size());
            return BufferBinding{uploaded_mat_buf, 0, aligned};
        });
    ASSERT_TRUE(group1_res);

    // set 2: reflected draw data plus a uniform slot reserved by the shared layout
    const glm::vec4 add_c(0.1f, 0.0f, 0.2f, 0.0f);
    const auto draw_buf = device.createBuffer(wgpu::BufferDescriptor{}
                                                  .setSize(16)
                                                  .setUsage(wgpu::BufferUsage::eStorage | wgpu::BufferUsage::eCopyDst));
    queue.writeBuffer(draw_buf, 0, &add_c, sizeof(add_c));
    auto set2_args = ShaderArguments::create(pipe, 2);
    ASSERT_TRUE(set2_args);
    ASSERT_TRUE(set2_args->storage_buffer(*set2_args->binding("draw_items"), BufferBinding{draw_buf}));
    const auto extra_uniform = set2_args->binding(2, 1);
    ASSERT_TRUE(extra_uniform);
    const auto no_field = set2_args->field(*extra_uniform, "tint");
    ASSERT_FALSE(no_field);
    EXPECT_TRUE(no_field.error().is<ShaderArgLookupError::FieldNotFound>());
    ASSERT_TRUE(set2_args->uniform(*extra_uniform, BufferBinding{persistent_view_buf}));
    auto group2_res = set2_args->build_group(device);
    ASSERT_TRUE(group2_res);

    // Offscreen render target + readback
    const auto rt = device.createTexture(
        wgpu::TextureDescriptor{}
            .setDimension(wgpu::TextureDimension::e2D)
            .setSize({1, 1, 1})
            .setMipLevelCount(1)
            .setSampleCount(1)
            .setFormat(wgpu::TextureFormat::eRGBA8Unorm)
            .setUsage(wgpu::TextureUsage::eRenderAttachment | wgpu::TextureUsage::eCopySrc));
    const auto rt_view = rt.createView();
    const auto rb      = device.createBuffer(
        wgpu::BufferDescriptor{}.setSize(256).setUsage(wgpu::BufferUsage::eMapRead | wgpu::BufferUsage::eCopyDst));

    const auto draw_and_read = [&]() -> std::array<std::uint8_t, 4> {
        auto enc = device.createCommandEncoder();
        const auto color_att = wgpu::RenderPassColorAttachment{}
                                   .setView(rt_view)
                                   .setLoadOp(wgpu::LoadOp::eClear)
                                   .setStoreOp(wgpu::StoreOp::eStore);
        auto rp = enc.beginRenderPass(wgpu::RenderPassDescriptor{}.setColorAttachments(std::span{&color_att, 1}));
        rp.setPipeline(pipe.pipeline());
        rp.setBindGroup(0, *group0_res, std::span<const std::uint32_t>{});
        rp.setBindGroup(1, *group1_res, std::span<const std::uint32_t>{});
        rp.setBindGroup(2, *group2_res, std::span<const std::uint32_t>{});
        rp.setVertexBuffer(0, vb, 0, sizeof(tri));
        rp.draw(3, 1, 0, 0);
        rp.end();
        enc.copyTextureToBuffer(wgpu::TexelCopyTextureInfo{}.setTexture(rt),
                                wgpu::TexelCopyBufferInfo{}.setBuffer(rb).setLayout(
                                    wgpu::TexelCopyBufferLayout{}.setBytesPerRow(256).setRowsPerImage(1)),
                                {1, 1, 1});
        queue.submit(enc.finish());

        bool done = false;
        bool ok   = false;
        std::array<std::uint8_t, 4> px{};
        rb.mapAsync(wgpu::MapMode::eRead, 0, 4,
                    wgpu::BufferMapCallbackInfo{}
                        .setMode(wgpu::CallbackMode::eAllowProcessEvents)
                        .setCallback([&](wgpu::MapAsyncStatus st, wgpu::StringView) {
                            ok = (st == wgpu::MapAsyncStatus::eSuccess);
                            if (ok) {
                                std::memcpy(px.data(), rb.getConstMappedRange(0, 4), 4);
                                rb.unmap();
                            }
                            done = true;
                        }));
        for (int i = 0; i < 1000 && !done; ++i) {
            device.poll(wgpu::Bool{true});
            if (!done) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EXPECT_TRUE(done && ok);
        return px;
    };

    const auto px1 = draw_and_read();
    // texel ~ (50/255, 100/255, 20/255) + add_c(0.1, 0.0, 0.2) + tint(0.1, 0.2, 0.3) -> ~ (0.396, 0.592, 0.578)
    EXPECT_NEAR(px1[0], 101, 4);
    EXPECT_NEAR(px1[1], 151, 4);
    EXPECT_NEAR(px1[2], 148, 4);
    EXPECT_EQ(px1[3], 255);

    // Frame 2: in-place partial UniformWriter update (without leaf_mask, zero createBindGroup!) turning mask.x = false
    auto inplace_writer = UniformWriter::create(*u_view_bv, view_cpu);
    ASSERT_TRUE(inplace_writer);
    ASSERT_TRUE(inplace_writer->set(*inplace_writer->field("mask"), std::array<bool, 2>{false, true}));
    queue.writeBuffer(persistent_view_buf, 0, view_cpu.data(), view_cpu.size());

    const auto px2 = draw_and_read();
    EXPECT_EQ(px2[0], 0);
    EXPECT_NEAR(px2[1], 151, 4);
    EXPECT_NEAR(px2[2], 148, 4);
    EXPECT_EQ(px2[3], 255);
}

TEST(shader_arguments_test, uniform_writer_arrays_matrices_and_error_tree) {
    std::optional<app::App> app_opt;
    try {
        app_opt.emplace(make_gpu_app());
    } catch (const std::runtime_error& e) {
        if (std::string_view(e.what()) != "Failed to request WebGPU adapter") throw;
        GTEST_SKIP() << e.what();
    }
    auto& app = *app_opt;

    auto& shaders = app.resource_mut<assets::Assets<shader::Shader>>();
    auto h1       = shaders.add(shader::Shader::from_slang(R"slang(
struct ComplexCB {
    float2 mats_vec[2];
    float2x2 mat_arr[2];
    float4 scalar_or_vec;
    int flag;
};
struct OtherCB { float4 x; };
[[vk::binding(0, 0)]] ConstantBuffer<ComplexCB> cb;
[[vk::binding(1, 0)]] ConstantBuffer<OtherCB> other_cb;
[[vk::binding(0, 1)]] RWStructuredBuffer<float4> rw_out;
[[vk::binding(1, 1)]] Texture2D<float4> tex_in;
[[vk::binding(2, 1)]] SamplerState smp_in;
[shader("compute")] [numthreads(1, 1, 1)]
void cs_ok(uint3 id : SV_DispatchThreadID) {
    rw_out[0] = cb.scalar_or_vec + float4(cb.mats_vec[0], cb.mats_vec[1]) + other_cb.x +
                tex_in.Load(int3(0, 0, 0)) + float4(cb.flag, cb.mat_arr[1][0].x, 0, 0);
    float s = tex_in.SampleLevel(smp_in, float2(0.0, 0.0), 0).x;
    rw_out[0].w += s;
}
[shader("compute")] [numthreads(1, 1, 1)]
void cs_partial(uint3 id : SV_DispatchThreadID) { rw_out[0] = other_cb.x; }
)slang", "complex_cb.slang"));

    auto unbound_iface = reflect_slang(R"slang(
struct UnboundStructCB { float4 arr[2]; float4 bad; };
[[vk::binding(0, 0)]] ConstantBuffer<UnboundStructCB> ucb;
[[vk::binding(1, 0)]] Texture2D<float4> bindless[];
[[vk::binding(2, 0)]] RWStructuredBuffer<float4> out_u;
[shader("compute")] [numthreads(1, 1, 1)]
void cs_unbound(uint3 id : SV_DispatchThreadID) {
    out_u[0] = ucb.arr[0] + ucb.bad + bindless[0].Load(int3(0, 0, 0));
}
)slang");
    ASSERT_TRUE(unbound_iface);

    app.update();
    auto& render_app = app.sub_app_mut(Render);
    render_app.extract(app);
    render_app.update();

    auto& server = render_app.world_mut().resource_mut<PipelineServer>();
    const auto pid_ok = server.queue_compute_pipeline({.label         = "complex_ok",
                                                       .layout_policy = PipelineLayoutPolicy::Reflected,
                                                       .shader        = h1,
                                                       .entry_point   = "cs_ok"});
    const auto pid_partial = server.queue_compute_pipeline({.label         = "partial",
                                                            .layout_policy = PipelineLayoutPolicy::Reflected,
                                                            .shader        = h1,
                                                            .entry_point   = "cs_partial"});
    server.block_on_compute_pipeline(pid_ok);
    server.block_on_compute_pipeline(pid_partial);

    auto pipe_ok      = server.get_compute_pipeline(pid_ok);
    auto pipe_partial = server.get_compute_pipeline(pid_partial);
    ASSERT_TRUE(pipe_ok);
    ASSERT_TRUE(pipe_partial);

    const auto& device = render_app.world().resource<wgpu::Device>();

    // Init errors
    EXPECT_TRUE(ShaderArguments::create(nullptr, *pipe_ok->get().bind_group_layout(0), 0)
                    .error().is<ShaderArgInitError::MissingInterface>());
    EXPECT_TRUE(ShaderArguments::create(pipe_ok->get().shared_interface(), wgpu::BindGroupLayout{}, 0)
                    .error().is<ShaderArgInitError::MissingLayout>());
    EXPECT_TRUE(ShaderArguments::create(pipe_ok->get(), "no_such_entry")
                    .error().is<ShaderArgInitError::EntryPointNotFound>());
    EXPECT_TRUE(ShaderArguments::create(pipe_ok->get(), 9)
                    .error().is<ShaderArgInitError::SetOutOfRange>());
    EXPECT_TRUE(ShaderArguments::create(unbound_iface, *pipe_ok->get().bind_group_layout(0), 0)
                    .error().is<ShaderArgInitError::UnsupportedBinding>());

    const auto cb_bv = pipe_ok->get().shared_interface()->binding("cb");
    ASSERT_TRUE(cb_bv);
    std::array<std::byte, 4> tiny{};
    EXPECT_TRUE(UniformWriter::create(*cb_bv, tiny).error().is<ShaderArgInitError::BufferTooSmall>());
    std::vector<std::byte> cb_bytes(cb_bv->size());
    std::array<std::uint8_t, 2> tiny_mask{};
    EXPECT_TRUE(UniformWriter::create(*cb_bv, cb_bytes, tiny_mask).error().is<ShaderArgInitError::BufferTooSmall>());
    EXPECT_TRUE(UniformWriter::create(*pipe_ok->get().shared_interface()->binding("rw_out"), cb_bytes)
                    .error().is<ShaderArgInitError::UnsupportedBinding>());

    // UniformWriter array / matrix / lookup errors
    std::vector<std::uint8_t> cb_mask(cb_bv->size());
    auto uw = UniformWriter::create(*cb_bv, cb_bytes, cb_mask);
    ASSERT_TRUE(uw);
    EXPECT_TRUE(uw->field("missing").error().is<ShaderArgLookupError::FieldNotFound>());
    EXPECT_TRUE(uw->set(*pipe_ok->get().shared_interface()->binding("other_cb")->field("x"), glm::vec4(1.0f))
                    .error().is<UniformWriteError::ForeignField>());
    EXPECT_TRUE(uw->set(*uw->field("scalar_or_vec"), std::int32_t{1})
                    .error().is<UniformWriteError::TypeMismatch>());
    EXPECT_TRUE(uw->set(*uw->field("scalar_or_vec"), std::array<float, 3>{1.f, 2.f, 3.f})
                    .error().is<UniformWriteError::LengthMismatch>());
    EXPECT_TRUE(uw->set(*uw->field("mats_vec"), std::array<glm::vec2, 1>{glm::vec2(1.f)})
                    .error().is<UniformWriteError::LengthMismatch>());
    EXPECT_TRUE(uw->set(*uw->field("flag"), std::array<std::int32_t, 2>{1, 2})
                    .error().is<UniformWriteError::TypeMismatch>());
    EXPECT_TRUE(uw->set(*uw->field("mats_vec"), std::array<glm::vec2, 2>{glm::vec2(1.f, 2.f), glm::vec2(3.f, 4.f)}));
    EXPECT_TRUE(uw->set(*uw->field("mats_vec"), std::array<glm::vec2, 2>{glm::vec2(0.f), glm::vec2(0.f)})
                    .error().is<UniformWriteError::DuplicateFieldWrite>());
    EXPECT_TRUE(uw->validate_complete().error().is<UniformWriteError::IncompleteWrite>());
    EXPECT_TRUE(uw->set(*uw->field("mat_arr"), std::array<glm::mat2, 2>{glm::mat2(1.f), glm::mat2(2.f)}));
    EXPECT_TRUE(uw->set(*uw->field("scalar_or_vec"), std::array<float, 4>{1.f, 2.f, 3.f, 4.f}));
    EXPECT_TRUE(uw->set(*uw->field("flag"), std::int32_t{7}));
    EXPECT_TRUE(uw->validate_complete());

    // Foreign field check using larger-offset field from a different struct / offset
    const auto other_bv = unbound_iface->binding("ucb");
    ASSERT_TRUE(other_bv);
    std::vector<std::byte> other_bytes(other_bv->size());
    auto other_uw = UniformWriter::create(*other_bv, other_bytes);
    ASSERT_TRUE(other_uw);
    EXPECT_TRUE(other_uw->set(*uw->field("flag"), std::int32_t{1}).error().is<UniformWriteError::ForeignField>());

    // ShaderArguments Lookup / Resource / Build error tree checks
    auto args = ShaderArguments::create(*pipe_ok);
    ASSERT_TRUE(args);
    EXPECT_TRUE(args->binding("no_such_binding").error().is<ShaderArgLookupError::BindingNotFound>());
    EXPECT_TRUE(args->binding(shader::BindingId{0, 99}).error().is<ShaderArgLookupError::BindingNotFound>());
    EXPECT_TRUE(args->binding(*unbound_iface->binding("ucb"))
                    .error().is<ShaderArgLookupError::ForeignBinding>());
    EXPECT_TRUE(args->field("rw_out", "x").error().is<ShaderArgLookupError::NotUniformBinding>());
    EXPECT_TRUE(args->field("cb", "missing").error().is<ShaderArgLookupError::FieldNotFound>());

    // NotActive check
    auto partial_args = ShaderArguments::create(*pipe_partial);
    ASSERT_TRUE(partial_args);
    EXPECT_TRUE(partial_args->binding("cb").error().is<ShaderArgLookupError::BindingNotActive>());

    // Build errors
    EXPECT_TRUE(args->build_group(device).error().is<ShaderArgBuildError::NotSingleSetMode>());
    EXPECT_TRUE(args->build_group(99, device).error().is<ShaderArgBuildError::LayoutUnavailable>());
    EXPECT_TRUE(args->build(device).error().is<ShaderArgBuildError::MissingBinding>());

    auto s_args = ShaderArguments::create(*pipe_ok, 0);
    ASSERT_TRUE(s_args);
    EXPECT_TRUE(s_args->build_group(1, device).error().is<ShaderArgBuildError::SetMismatch>());

    // Whole-buffer vs field-staging conflict & duplicate resource checks
    const auto dummy_buf = device.createBuffer(
        wgpu::BufferDescriptor{}.setSize(256).setUsage(wgpu::BufferUsage::eUniform | wgpu::BufferUsage::eStorage));
    const auto dummy_tex = device.createTexture(wgpu::TextureDescriptor{}
                                                    .setDimension(wgpu::TextureDimension::e2D)
                                                    .setSize({1, 1, 1})
                                                    .setFormat(wgpu::TextureFormat::eRGBA8Unorm)
                                                    .setUsage(wgpu::TextureUsage::eTextureBinding));
    const auto dummy_view = dummy_tex.createView();
    const auto dummy_smp  = device.createSampler(wgpu::SamplerDescriptor{});

    const auto null_u = args->uniform(*args->binding("other_cb"), BufferBinding{});
    ASSERT_FALSE(null_u);
    EXPECT_TRUE(null_u.error().get_if<ShaderArgumentError::ResourceError>()->cause.is<ResourceBindError::NullResource>());

    const auto wrong_cat = args->texture(*args->binding("cb"), dummy_view);
    ASSERT_FALSE(wrong_cat);
    EXPECT_TRUE(wrong_cat.error().get_if<ShaderArgumentError::ResourceError>()->cause.is<ResourceBindError::CategoryMismatch>());

    ASSERT_TRUE(args->uniform(*args->binding("other_cb"), BufferBinding{dummy_buf}));
    const auto dup_res = args->uniform(*args->binding("other_cb"), BufferBinding{dummy_buf});
    ASSERT_FALSE(dup_res);
    EXPECT_TRUE(dup_res.error().get_if<ShaderArgumentError::ResourceError>()->cause.is<ResourceBindError::DuplicateBinding>());

    const auto whole_first = args->set(*args->field("other_cb", "x"), glm::vec4(1.0f));
    ASSERT_FALSE(whole_first);
    EXPECT_TRUE(whole_first.error().get_if<ShaderArgumentError::UniformError>()->cause.is<UniformWriteError::WholeBufferAlreadyBound>());

    ASSERT_TRUE(args->set(*args->field("cb", "flag"), std::int32_t{3}));
    const auto field_first = args->uniform(*args->binding("cb"), BufferBinding{dummy_buf});
    ASSERT_FALSE(field_first);
    EXPECT_TRUE(field_first.error().get_if<ShaderArgumentError::ResourceError>()->cause.is<ResourceBindError::DuplicateBinding>());

    const auto incomplete_res = args->build_group(0, device);
    ASSERT_FALSE(incomplete_res);
    EXPECT_TRUE(incomplete_res.error().is<ShaderArgBuildError::IncompleteUniform>());

    // Upload failure via custom UploadFn returning nullopt
    ASSERT_TRUE(args->set(*args->field("cb", "mats_vec"), std::array<glm::vec2, 2>{glm::vec2(1.f), glm::vec2(2.f)}));
    ASSERT_TRUE(args->set(*args->field("cb", "mat_arr"), std::array<glm::mat2, 2>{glm::mat2(1.f), glm::mat2(2.f)}));
    ASSERT_TRUE(args->set(*args->field("cb", "scalar_or_vec"), glm::vec4(1.0f)));
    const auto fail_upload = args->build_group(
        0, device, [](shader::BindingId, std::span<const std::byte>) -> std::optional<BufferBinding> { return std::nullopt; });
    ASSERT_FALSE(fail_upload);
    EXPECT_TRUE(fail_upload.error().is<ShaderArgBuildError::UniformUploadFailed>());

    // Valid custom UploadFn returning BufferBinding directly works on single set 0
    const auto ok_set0 = args->build_group(0, device, [&](shader::BindingId, std::span<const std::byte>) {
        return BufferBinding{dummy_buf, 0, cb_bv->size()};
    });
    ASSERT_TRUE(ok_set0);

    // Texture view and sampler bindings on set 1
    ASSERT_TRUE(args->storage_buffer(*args->binding("rw_out"), BufferBinding{dummy_buf}));
    ASSERT_TRUE(args->texture(*args->binding("tex_in"), dummy_view));
    ASSERT_TRUE(args->sampler(*args->binding("smp_in"), dummy_smp));
    const auto ok_set1 = args->build_group(1, device);
    ASSERT_TRUE(ok_set1);

    // Additional edge cases for nested struct / struct array / half unsupported leaf / FallbackPipeline / TextureView fail / accessors
    EXPECT_EQ(&args->interface(), pipe_ok->get().shared_interface().get());
    EXPECT_TRUE(args->binding(*pipe_ok->get().shared_interface()->binding("cb")));
    EXPECT_TRUE(ShaderArguments::create(*pipe_ok, "cs_ok"));
    EXPECT_EQ(ShaderArguments::create(*pipe_ok, "cs_ok")->workgroup(), (std::array<std::uint32_t, 3>{1, 1, 1}));

    // Wrong SetMismatch with UploadFn & single-set build(device)
    EXPECT_TRUE(s_args->build_group(1, device, [&](shader::BindingId, std::span<const std::byte>) {
        return BufferBinding{dummy_buf};
    }).error().is<ShaderArgBuildError::SetMismatch>());
    EXPECT_TRUE(s_args->set(*s_args->field("cb", "flag"), std::int32_t{1}));
    EXPECT_TRUE(s_args->set(*s_args->field("cb", "mats_vec"), std::array<glm::vec2, 2>{glm::vec2(1.f), glm::vec2(2.f)}));
    EXPECT_TRUE(s_args->set(*s_args->field("cb", "mat_arr"), std::array<glm::mat2, 2>{glm::mat2(1.f), glm::mat2(2.f)}));
    EXPECT_TRUE(s_args->set(*s_args->field("cb", "scalar_or_vec"), glm::vec4(1.f)));
    EXPECT_TRUE(s_args->uniform(*s_args->binding("other_cb"), BufferBinding{dummy_buf}));
    const auto s_built = s_args->build(device);
    ASSERT_TRUE(s_built);
    ASSERT_EQ(s_built->size(), 1u);

    // Foreign binding handle & NotUniformBinding via set()
    const ShaderArguments::Binding foreign_b{unbound_iface.get(), {0, 0}};
    EXPECT_TRUE(args->field(foreign_b, "flag").error().is<ShaderArgLookupError::ForeignBinding>());
    const auto set_foreign_err = args->set(ShaderArguments::Field{foreign_b, *cb_bv->field("flag")}, std::int32_t{1});
    ASSERT_FALSE(set_foreign_err);
    ASSERT_TRUE(set_foreign_err.error().is<ShaderArgLookupError>());
    EXPECT_TRUE(set_foreign_err.error().get_if<ShaderArgLookupError>()->is<ShaderArgLookupError::ForeignBinding>());

    const auto set_non_unif_err =
        args->set(ShaderArguments::Field{*args->binding("rw_out"), *cb_bv->field("flag")}, std::int32_t{1});
    ASSERT_FALSE(set_non_unif_err);
    ASSERT_TRUE(set_non_unif_err.error().is<ShaderArgLookupError>());
    EXPECT_TRUE(set_non_unif_err.error().get_if<ShaderArgLookupError>()->is<ShaderArgLookupError::NotUniformBinding>());

    const auto unif_foreign_err = args->uniform(foreign_b, BufferBinding{dummy_buf});
    ASSERT_FALSE(unif_foreign_err);
    ASSERT_TRUE(unif_foreign_err.error().is<ShaderArgLookupError>());
    EXPECT_TRUE(unif_foreign_err.error().get_if<ShaderArgLookupError>()->is<ShaderArgLookupError::ForeignBinding>());

    // EntryPoint errors on render pipeline & custom entries span
    auto render_handle = shaders.add(shader::Shader::from_slang(R"slang(
struct U { float4 c; };
[[vk::binding(0, 0)]] ConstantBuffer<U> u_c;
[shader("vertex")] float4 vs_r(uint i : SV_VulkanVertexID) : SV_Position { return float4(0, 0, 0, 1); }
[shader("fragment")] float4 fs_r() : SV_Target0 { return u_c.c; }
)slang", "render_entry_check.slang"));
    app.update();
    render_app.extract(app);
    render_app.update();
    const auto rpid = server.queue_render_pipeline(
        RenderPipelineDescriptor{}
            .set_label("render_entry_check")
            .set_layout_policy(PipelineLayoutPolicy::Reflected)
            .set_vertex(VertexState{}.set_shader(render_handle).set_entry_point("vs_r"))
            .set_fragment(FragmentState{}.set_shader(render_handle).set_entry_point("fs_r").add_target(
                wgpu::ColorTargetState{}.setFormat(wgpu::TextureFormat::eRGBA8Unorm))));
    const auto native_comp_id = server.queue_compute_pipeline({
        .label         = "native_auto_slang",
        .layout_policy = PipelineLayoutPolicy::Native,
        .shader        = h1,
        .entry_point   = "cs_partial",
    });
    server.block_on_render_pipeline(rpid);
    server.block_on_compute_pipeline(native_comp_id);
    pipe_ok      = server.get_compute_pipeline(pid_ok);
    pipe_partial = server.get_compute_pipeline(pid_partial);
    ASSERT_TRUE(pipe_ok);
    ASSERT_TRUE(pipe_partial);
    const auto rpipe = server.get_render_pipeline(rpid);
    const auto ncpipe = server.get_compute_pipeline(native_comp_id);
    ASSERT_TRUE(rpipe);
    ASSERT_TRUE(ncpipe);

    EXPECT_TRUE(ShaderArguments::create(rpipe->get(), "vs_r", "fs_r"));
    EXPECT_TRUE(ShaderArguments::create(rpipe->get(), "vs_r", "bad_fs").error().is<ShaderArgInitError::EntryPointNotFound>());
    EXPECT_TRUE(ShaderArguments::create(rpipe->get(), 99).error().is<ShaderArgInitError::SetOutOfRange>());
    const std::array<shader::EntryPointId, 1> bad_eps{shader::EntryPointId{99}};
    EXPECT_TRUE(ShaderArguments::create(rpipe->get().shared_interface(), *rpipe->get().bind_group_layout(0), 0, bad_eps)
                    .error().is<ShaderArgInitError::EntryPointNotFound>());

    // FallbackPipeline (Native auto layout with empty bind_group_layouts_)
    auto nc_whole = ShaderArguments::create(ncpipe->get());
    auto nc_single = ShaderArguments::create(ncpipe->get(), 0);
    ASSERT_TRUE(nc_whole);
    ASSERT_TRUE(nc_single);
    ASSERT_TRUE(nc_single->uniform(*nc_single->binding("other_cb"), BufferBinding{dummy_buf}));
    EXPECT_TRUE(nc_single->build_group(device));

    // Nested struct + struct array + half unsupported scalar via reflect_slang
    auto nested_iface = reflect_slang(R"slang(
struct Inner { float4 a; };
struct NestedCB {
    Inner single;
    Inner items[2];
    half unsupported_h;
};
struct CleanNested {
    Inner single;
    Inner items[2];
};
[[vk::binding(0, 0)]] ConstantBuffer<NestedCB> n_bad;
[[vk::binding(1, 0)]] ConstantBuffer<CleanNested> n_clean;
[shader("compute")] [numthreads(1, 1, 1)]
void cs_n(uint3 id : SV_DispatchThreadID) {
    (void)n_bad.single.a;
    (void)n_bad.items[0].a;
    (void)n_bad.unsupported_h;
    (void)n_clean.single.a;
    (void)n_clean.items[0].a;
}
)slang");
    ASSERT_TRUE(nested_iface);
    const auto clean_bv = nested_iface->binding("n_clean");
    const auto bad_bv   = nested_iface->binding("n_bad");
    ASSERT_TRUE(clean_bv);
    ASSERT_TRUE(bad_bv);
    std::vector<std::byte> n_clean_bytes(clean_bv->size());
    std::vector<std::uint8_t> n_clean_mask(clean_bv->size());
    auto uw_clean = UniformWriter::create(*clean_bv, n_clean_bytes, n_clean_mask);
    ASSERT_TRUE(uw_clean);
    EXPECT_EQ(uw_clean->layout().name(), clean_bv->as_struct()->name());
    EXPECT_TRUE(uw_clean->set(*uw_clean->field("single.a"), glm::vec4(1.f)));
    EXPECT_TRUE(uw_clean->set(*uw_clean->field("items[0].a"), glm::vec4(2.f)));
    EXPECT_TRUE(uw_clean->set(*uw_clean->field("items[1].a"), glm::vec4(3.f)));
    EXPECT_TRUE(uw_clean->validate_complete());

    std::vector<std::byte> n_bad_bytes(bad_bv->size());
    std::vector<std::uint8_t> n_bad_mask(bad_bv->size());
    auto uw_bad = UniformWriter::create(*bad_bv, n_bad_bytes, n_bad_mask);
    ASSERT_TRUE(uw_bad);
    EXPECT_TRUE(uw_bad->set(*uw_bad->field("unsupported_h"), 1.0f).error().is<UniformWriteError::UnsupportedFieldLayout>());
    EXPECT_TRUE(uw_bad->validate_complete().error().is<UniformWriteError::UnsupportedFieldLayout>());

    auto nested_args = ShaderArguments::create(nested_iface, *pipe_ok->get().bind_group_layout(0), 0);
    ASSERT_TRUE(nested_args);
    ASSERT_TRUE(nested_args->set(*nested_args->field("n_bad", "single.a"), glm::vec4(1.f)));
    ASSERT_TRUE(nested_args->set(*nested_args->field("n_bad", "items[0].a"), glm::vec4(1.f)));
    ASSERT_TRUE(nested_args->set(*nested_args->field("n_bad", "items[1].a"), glm::vec4(1.f)));
    ASSERT_TRUE(nested_args->uniform(*nested_args->binding("n_clean"), BufferBinding{dummy_buf}));
    const auto unsup_build = nested_args->build(device);
    ASSERT_FALSE(unsup_build);
    EXPECT_TRUE(unsup_build.error().is<ShaderArgBuildError::IncompleteUniform>());

    // Null wgpu::Device failure paths & default TextureViewDescriptor creation from Texture
    EXPECT_TRUE(s_args->build(wgpu::Device{}).error().is<ShaderArgBuildError::UniformUploadFailed>());
    auto tv_args = ShaderArguments::create(*pipe_ok, 1);
    ASSERT_TRUE(tv_args);
    ASSERT_TRUE(tv_args->storage_buffer(*tv_args->binding("rw_out"), BufferBinding{dummy_buf}));
    ASSERT_TRUE(tv_args->texture(*tv_args->binding("tex_in"), dummy_tex));
    ASSERT_TRUE(tv_args->sampler(*tv_args->binding("smp_in"), dummy_smp));
    EXPECT_TRUE(tv_args->build_group(wgpu::Device{}).error().is<ShaderArgBuildError::BindGroupCreationFailed>());
    EXPECT_TRUE(tv_args->build_group(device));
}

}  // namespace
