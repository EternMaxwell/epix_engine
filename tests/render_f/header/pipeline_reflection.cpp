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
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>

namespace {
using namespace epix;
using namespace epix::render;

shader::Shader compute_shader(std::uint32_t width, std::string_view output, std::uint32_t binding) {
    const std::string source = "[[vk::binding(" + std::to_string(binding) + ", 0)]] RWStructuredBuffer<uint> " +
                               std::string(output) + ";\n[shader(\"compute\")] [numthreads(" + std::to_string(width) +
                               ", 1, 1)]\nvoid write_output(uint3 id : SV_DispatchThreadID) { " + std::string(output) +
                               "[id.x] = id.x; }\n";
    return shader::Shader::from_slang(source, "reflection_reload.slang");
}

app::App make_render_test_app(bool synchronous) {
    task::IoTaskPool::get_or_init(task::TaskPoolBuilder{}.num_threads(4).build());
    auto app = app::App::create();
    app.add_events<window::WindowClosed>();
    app.add_plugins(time::TimePlugin{}, assets::AssetPlugin{}, RenderPlugin{.synchronous_pipeline_compilation = synchronous});
    return app;
}

template <typename WaitFn>
bool pump_until(app::App& app, WaitFn&& done) {
    auto& render_app    = app.sub_app_mut(Render);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
    do {
        app.update();
        render_app.extract(app);
        render_app.update();
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}

TEST(pipeline_reflection, async_reload_keeps_old_pipeline_layout) {
    std::optional<app::App> app_opt;
    try {
        app_opt.emplace(make_render_test_app(false));
    } catch (const std::runtime_error& e) {
        if (std::string_view(e.what()) != "Failed to request WebGPU adapter") throw;
        GTEST_SKIP() << e.what();
    }
    auto& app          = *app_opt;
    using Shaders      = assets::Assets<shader::Shader>;
    auto handle        = app.resource_mut<Shaders>().add(compute_shader(2, "old_output", 0));
    auto& render_app   = app.sub_app_mut(Render);
    const auto& server = render_app.world().resource<PipelineServer>();
    const auto id      = server.queue_compute_pipeline({.label         = "reflected reload",
                                                       .layout_policy = PipelineLayoutPolicy::Reflected,
                                                       .shader        = handle,
                                                       .entry_point   = "write_output"});

    const auto wait = [&](std::optional<ComputePipelineId> previous) -> std::optional<ComputePipeline> {
        std::optional<ComputePipeline> out;
        pump_until(app, [&] {
            const auto current = server.get_compute_pipeline(id);
            if (current && (!previous || current->get().id() != *previous)) {
                out = current->get();
                return true;
            }
            if (!current && !std::holds_alternative<GetPipelineNotReady>(current.error())) {
                const auto* error        = std::get_if<PipelineServerError>(&current.error());
                const auto* shader_error = error ? std::get_if<shader::ShaderCacheError>(error) : nullptr;
                ADD_FAILURE() << (shader_error ? shader_error->message() : "compute pipeline creation failed");
                return true;
            }
            return false;
        });
        return out;
    };

    const auto old = wait(std::nullopt);
    ASSERT_TRUE(old);
    ASSERT_TRUE(old->interface());
    ASSERT_TRUE(old->entry());
    ASSERT_EQ(old->bind_group_layouts().size(), 1u);
    ASSERT_TRUE(old->bind_group_layout(0));
    EXPECT_FALSE(old->bind_group_layout(1));

    ASSERT_TRUE(app.resource_mut<Shaders>().insert(handle.id(), compute_shader(4, "new_output", 1)));
    const auto replacement = wait(old->id());
    ASSERT_TRUE(replacement);
    ASSERT_TRUE(replacement->interface());
    EXPECT_NE(&replacement->interface()->get(), &old->interface()->get());
    EXPECT_EQ(old->workgroup_size(), (std::array<std::uint32_t, 3>{2, 1, 1}));
    EXPECT_EQ(replacement->workgroup_size(), (std::array<std::uint32_t, 3>{4, 1, 1}));

    auto old_args = ShaderArguments::create(*old);
    auto new_args = ShaderArguments::create(*replacement);
    ASSERT_TRUE(old_args);
    ASSERT_TRUE(new_args);
    EXPECT_EQ(old_args->workgroup(), (std::array<std::uint32_t, 3>{2, 1, 1}));
    EXPECT_EQ(new_args->workgroup(), (std::array<std::uint32_t, 3>{4, 1, 1}));

    const auto old_b = old_args->binding("old_output");
    const auto new_b = new_args->binding("new_output");
    ASSERT_TRUE(old_b);
    ASSERT_TRUE(new_b);
    const auto old_output = old->interface()->get().binding(old_b->id);
    const auto new_output = replacement->interface()->get().binding(new_b->id);
    ASSERT_TRUE(old_output);
    ASSERT_TRUE(new_output);
    EXPECT_EQ(old_output->set(), 0u);
    EXPECT_EQ(old_output->index(), 0u);
    EXPECT_EQ(new_output->set(), 0u);
    EXPECT_EQ(new_output->index(), 1u);
}

TEST(pipeline_reflection, qualified_render_entries_and_stage_visibility_isolation) {
    std::optional<app::App> app_opt;
    try {
        app_opt.emplace(make_render_test_app(true));
    } catch (const std::runtime_error& e) {
        if (std::string_view(e.what()) != "Failed to request WebGPU adapter") throw;
        GTEST_SKIP() << e.what();
    }
    auto& app = *app_opt;

    auto handle = app.resource_mut<assets::Assets<shader::Shader>>().add(shader::Shader::from_slang(R"slang(
struct Parameters { float4 value; }
[[vk::binding(0, 0)]] ConstantBuffer<Parameters> geometry_params;
[[vk::binding(1, 0)]] ConstantBuffer<Parameters> surface_params;
namespace Geometry {
    [shader("vertex")]
    float4 shade(uint index : SV_VulkanVertexID) : SV_Position {
        return float4(float(index & 1u), float((index >> 1u) & 1u), 0.5, 1.0) + geometry_params.value;
    }
}
namespace Surface {
    [shader("fragment")]
    float4 shade() : SV_Target0 { return surface_params.value; }
}
)slang", "qualified_render.slang"));

    auto& render_app   = app.sub_app_mut(Render);
    const auto& server = render_app.world().resource<PipelineServer>();
    const auto id      = server.queue_render_pipeline({
             .label         = "qualified reflected stages",
             .layout_policy = PipelineLayoutPolicy::Reflected,
             .vertex        = {.shader = handle, .entry_point = "Geometry::shade"},
             .primitive     = wgpu::PrimitiveState{}.setTopology(wgpu::PrimitiveTopology::eTriangleList),
             .multisample   = wgpu::MultisampleState{}.setCount(1).setMask(~0u),
             .fragment      = FragmentState{
                      .shader      = handle,
                      .entry_point = "Surface::shade",
                      .targets     = {wgpu::ColorTargetState{}
                                          .setFormat(wgpu::TextureFormat::eRGBA8Unorm)
                                          .setWriteMask(wgpu::ColorWriteMask::eAll)},
        },
    });

    std::optional<RenderPipeline> pipe;
    ASSERT_TRUE(pump_until(app, [&] {
        if (const auto res = server.get_render_pipeline(id)) {
            pipe = res->get();
            return true;
        }
        EXPECT_TRUE(std::holds_alternative<GetPipelineNotReady>(server.get_render_pipeline(id).error()));
        return false;
    }));
    ASSERT_TRUE(pipe);
    ASSERT_TRUE(pipe->interface());
    ASSERT_TRUE(pipe->vertex_entry());
    ASSERT_TRUE(pipe->fragment_entry());
    ASSERT_EQ(pipe->bind_group_layouts().size(), 1u);
    ASSERT_TRUE(pipe->bind_group_layout(0));
    EXPECT_FALSE(pipe->bind_group_layout(1));

    const auto& interface = pipe->interface()->get();
    EXPECT_EQ(interface.entry_count(), 2u);
    EXPECT_EQ(interface.binding_count(), 2u);
    auto render_args = ShaderArguments::create(*pipe);
    ASSERT_TRUE(render_args);
    EXPECT_EQ(render_args->binding(0u, 0u)->id, (shader::BindingId{0u, 0u}));
    EXPECT_EQ(render_args->binding("surface_params")->id, (shader::BindingId{0u, 1u}));

    // Selecting only Geometry::shade leaves surface_params in the interface but inactive in this argument view
    auto vs_only_args = ShaderArguments::create(*pipe, "Geometry::shade");
    ASSERT_TRUE(vs_only_args);
    EXPECT_TRUE(vs_only_args->binding("geometry_params"));
    const auto inactive = vs_only_args->binding("surface_params");
    ASSERT_FALSE(inactive);
    EXPECT_TRUE(inactive.error().is<ShaderArgLookupError::BindingNotActive>());
}

TEST(pipeline_reflection, reflected_dedup_sparse_sets_and_per_set_override) {
    std::optional<app::App> app_opt;
    try {
        app_opt.emplace(make_render_test_app(false));
    } catch (const std::runtime_error& e) {
        if (std::string_view(e.what()) != "Failed to request WebGPU adapter") throw;
        GTEST_SKIP() << e.what();
    }
    auto& app = *app_opt;
    app.update();

    auto& shaders   = app.resource_mut<assets::Assets<shader::Shader>>();
    auto shader_a   = shaders.add(shader::Shader::from_slang(R"slang(
struct ViewBlock { float4 tint; };
[[vk::binding(0, 0)]] ConstantBuffer<ViewBlock> view_buf;
[[vk::binding(0, 2)]] RWStructuredBuffer<float4> out_buf;
[shader("compute")] [numthreads(1, 1, 1)]
void cs_a(uint3 id : SV_DispatchThreadID) { out_buf[0] = view_buf.tint; }
)slang", "sparse_a.slang"));
    auto shader_b   = shaders.add(shader::Shader::from_slang(R"slang(
struct CameraBlock { float4 color; };
[[vk::binding(0, 0)]] ConstantBuffer<CameraBlock> cam_buf;
[[vk::binding(0, 2)]] RWStructuredBuffer<float4> dst_buf;
[shader("compute")] [numthreads(1, 1, 1)]
void cs_b(uint3 id : SV_DispatchThreadID) { dst_buf[0] = cam_buf.color * 2.0; }
)slang", "sparse_b.slang"));

    app.update();
    auto& render_app = app.sub_app_mut(Render);
    render_app.extract(app);
    render_app.update();

    auto& server = render_app.world_mut().resource_mut<PipelineServer>();

    // Two distinct shaders with structurally identical set 0 and sparse gap set 1
    const auto id_a = server.queue_compute_pipeline({
        .label         = "sparse_a",
        .layout_policy = PipelineLayoutPolicy::Reflected,
        .shader        = shader_a,
        .entry_point   = "cs_a",
    });
    const auto id_b = server.queue_compute_pipeline({
        .label         = "sparse_b",
        .layout_policy = PipelineLayoutPolicy::Reflected,
        .shader        = shader_b,
        .entry_point   = "cs_b",
    });

    // Per-set manual override on set 0 (adding dynamic offset), while set 2 stays reflected
    BindGroupLayoutDescriptor dynamic_set0 = BindGroupLayoutDescriptor::create(
        "dynamic_set0",
        std::vector<wgpu::BindGroupLayoutEntry>{wgpu::BindGroupLayoutEntry{}
                                                   .setBinding(0)
                                                   .setVisibility(wgpu::ShaderStage::eCompute)
                                                   .setBuffer(wgpu::BufferBindingLayout{}
                                                                  .setType(wgpu::BufferBindingType::eUniform)
                                                                  .setHasDynamicOffset(wgpu::Bool{true})
                                                                  .setMinBindingSize(16))});
    const auto id_override = server.queue_compute_pipeline(
        ComputePipelineDescriptor{}
            .set_label("sparse_override")
            .set_layout_policy(PipelineLayoutPolicy::Reflected)
            .set_layout(0, dynamic_set0)
            .set_shader(shader_a)
            .set_entry_point("cs_a"));

    server.block_on_compute_pipeline(id_a);
    server.block_on_compute_pipeline(id_b);
    server.block_on_compute_pipeline(id_override);

    const auto pipe_a        = server.get_compute_pipeline(id_a);
    const auto pipe_b        = server.get_compute_pipeline(id_b);
    const auto pipe_override = server.get_compute_pipeline(id_override);
    ASSERT_TRUE(pipe_a);
    ASSERT_TRUE(pipe_b);
    ASSERT_TRUE(pipe_override);

    ASSERT_EQ(pipe_a->get().bind_group_layouts().size(), 3u);
    ASSERT_EQ(pipe_b->get().bind_group_layouts().size(), 3u);
    ASSERT_EQ(pipe_override->get().bind_group_layouts().size(), 3u);

    // Identical reflected set 0 and gap set 1 share cached native wgpu::BindGroupLayout ids across distinct shaders
    EXPECT_EQ(pipe_a->get().bind_group_layout(0)->id(), pipe_b->get().bind_group_layout(0)->id());
    EXPECT_EQ(pipe_a->get().bind_group_layout(1)->id(), pipe_b->get().bind_group_layout(1)->id());
    // Overridden set 0 gets the manual layout (dynamic offset), while non-overridden set 2 still shares reflected cache
    EXPECT_EQ(pipe_override->get().bind_group_layout(0)->id(), server.get_bind_group_layout(dynamic_set0).id());
    EXPECT_NE(pipe_override->get().bind_group_layout(0)->id(), pipe_a->get().bind_group_layout(0)->id());
    EXPECT_EQ(pipe_override->get().bind_group_layout(2)->id(), pipe_a->get().bind_group_layout(2)->id());

    // Error checks on invalid ids and mismatched pipeline types
    const auto invalid_c = server.get_compute_pipeline(CachedComputePipelineId{9999});
    ASSERT_FALSE(invalid_c);
    EXPECT_TRUE(std::holds_alternative<GetPipelineInvalidId>(invalid_c.error()));
    const auto invalid_r = server.get_render_pipeline(CachedRenderPipelineId{9999});
    ASSERT_FALSE(invalid_r);
    EXPECT_TRUE(std::holds_alternative<GetPipelineInvalidId>(invalid_r.error()));

    // Query compute id through get_render_pipeline -> CreationFailure wrong type error
    const auto wrong_type = server.get_render_pipeline(CachedRenderPipelineId{id_a.get()});
    ASSERT_FALSE(wrong_type);
    ASSERT_TRUE(std::holds_alternative<PipelineServerError>(wrong_type.error()));
    EXPECT_EQ(std::get<PipelineError>(std::get<PipelineServerError>(wrong_type.error())), PipelineError::CreationFailure);

    // Reflected WGSL pipeline (no Slang ShaderInterface) -> IncompatibleReflectedLayout
    auto wgsl_handle = shaders.add(shader::Shader::from_wgsl(R"wgsl(
@compute @workgroup_size(1) fn main() {}
)wgsl", "reflected_wgsl_err.wgsl"));
    // Both VS and FS read binding (0, 0) in same shader + Native WGSL workgroup_size check + invalid WGSL check + remove shader
    auto shared_vs_fs = shaders.add(shader::Shader::from_slang(R"slang(
struct SharedParams { float4 color; };
[[vk::binding(0, 0)]] ConstantBuffer<SharedParams> shared_params;
[shader("vertex")]
float4 vs_shared(uint index : SV_VulkanVertexID) : SV_Position {
    return float4(float(index & 1u), float((index >> 1u) & 1u), 0.5, 1.0) + shared_params.color;
}
[shader("fragment")]
float4 fs_shared() : SV_Target0 { return shared_params.color; }
)slang", "shared_vs_fs.slang"));
    auto wgsl_ok_compute = shaders.add(shader::Shader::from_wgsl(R"wgsl(
@compute @workgroup_size(1) fn main() {}
)wgsl", "wgsl_ok_compute.wgsl"));
    auto wgsl_bad_syntax = shaders.add(shader::Shader::from_wgsl("not valid wgsl syntax !!!", "bad_syntax.wgsl"));
    auto removed_handle  = shaders.add(compute_shader(1, "rm_out", 0));

    app.update();
    render_app.extract(app);
    render_app.update();

    const auto bad_reflected = server.queue_compute_pipeline({
        .label         = "bad_reflected",
        .layout_policy = PipelineLayoutPolicy::Reflected,
        .shader        = wgsl_handle,
        .entry_point   = "main",
    });
    const auto shared_rp_id = server.queue_render_pipeline({
        .label         = "shared_vs_fs_pipe",
        .layout_policy = PipelineLayoutPolicy::Reflected,
        .vertex        = {.shader = shared_vs_fs, .entry_point = "vs_shared"},
        .primitive     = wgpu::PrimitiveState{}.setTopology(wgpu::PrimitiveTopology::eTriangleList),
        .multisample   = wgpu::MultisampleState{}.setCount(1).setMask(~0u),
        .fragment      = FragmentState{
            .shader      = shared_vs_fs,
            .entry_point = "fs_shared",
            .targets     = {wgpu::ColorTargetState{}.setFormat(wgpu::TextureFormat::eRGBA8Unorm)},
        },
    });
    const auto wgsl_native_id = server.queue_compute_pipeline({
        .label         = "wgsl_native_ok",
        .layout_policy = PipelineLayoutPolicy::Native,
        .shader        = wgsl_ok_compute,
        .entry_point   = "main",
    });
    const auto wgsl_bad_id = server.queue_compute_pipeline({
        .label         = "wgsl_bad_syntax",
        .layout_policy = PipelineLayoutPolicy::Native,
        .shader        = wgsl_bad_syntax,
        .entry_point   = "main",
    });
    const auto removed_cp_id = server.queue_compute_pipeline({
        .label         = "removed_shader_pipe",
        .layout_policy = PipelineLayoutPolicy::Reflected,
        .shader        = removed_handle,
        .entry_point   = "write_output",
    });
    // Missing asset handle -> recoverable shader error
    auto unloaded_handle     = assets::Handle<shader::Shader>{};
    const auto missing_cp_id = server.queue_compute_pipeline({
        .label         = "missing_shader_retry",
        .layout_policy = PipelineLayoutPolicy::Reflected,
        .shader        = unloaded_handle,
        .entry_point   = "main",
    });

    server.block_on_compute_pipeline(bad_reflected);
    const auto bad_res = server.get_compute_pipeline(bad_reflected);
    ASSERT_FALSE(bad_res);
    ASSERT_TRUE(std::holds_alternative<PipelineServerError>(bad_res.error()));
    EXPECT_EQ(std::get<PipelineError>(std::get<PipelineServerError>(bad_res.error())),
              PipelineError::IncompatibleReflectedLayout);

    server.block_on_render_pipeline(shared_rp_id);
    EXPECT_TRUE(server.get_render_pipeline(shared_rp_id));

    server.block_on_compute_pipeline(wgsl_native_id);
    const auto wgsl_ok_pipe = server.get_compute_pipeline(wgsl_native_id);
    ASSERT_TRUE(wgsl_ok_pipe);
    EXPECT_FALSE(wgsl_ok_pipe->get().workgroup_size());

    server.block_on_compute_pipeline(removed_cp_id);
    EXPECT_TRUE(server.get_compute_pipeline(removed_cp_id));
    ASSERT_TRUE(shaders.remove(removed_handle.id()));

    // Pump >120 ticks so recoverable missing-shader retry counter triggers log_once branch,
    // removed shader event runs remove_shader(), and async wgsl_bad_syntax finishes with failure.
    for (int i = 0; i < 125; ++i) {
        app.update();
        render_app.extract(app);
        render_app.update();
    }
    const auto missing_res = server.get_compute_pipeline(missing_cp_id);
    ASSERT_FALSE(missing_res);
    EXPECT_TRUE(std::holds_alternative<GetPipelineNotReady>(missing_res.error()));

    server.block_on_compute_pipeline(wgsl_bad_id);
    const auto bad_wgsl_res = server.get_compute_pipeline(wgsl_bad_id);
    ASSERT_FALSE(bad_wgsl_res);
    EXPECT_TRUE(std::holds_alternative<PipelineServerError>(bad_wgsl_res.error()));
}

TEST(pipeline_reflection, schedule_processes_queued_pipeline_before_encode) {
    std::optional<app::App> app_opt;
    try {
        app_opt.emplace(make_render_test_app(true));
    } catch (const std::runtime_error& e) {
        if (std::string_view(e.what()) != "Failed to request WebGPU adapter") throw;
        GTEST_SKIP() << e.what();
    }
    auto& app = *app_opt;
    auto handle = app.resource_mut<assets::Assets<shader::Shader>>().add(compute_shader(1, "out_buf", 0));

    std::optional<CachedComputePipelineId> pipeline_id;
    bool ready_in_encode = false;

    auto& render_app = app.sub_app_mut(Render);
    render_app
        .add_systems(Render, ecs::into([handle, &pipeline_id](ecs::Res<PipelineServer> server) {
                         if (!pipeline_id) {
                             pipeline_id = server->queue_compute_pipeline({
                                 .label         = "same frame pipeline",
                                 .layout_policy = PipelineLayoutPolicy::Reflected,
                                 .shader        = handle,
                                 .entry_point   = "write_output",
                             });
                         }
                     }).in_set(RenderSystems::Queue))
        .add_systems(Render, ecs::into([&pipeline_id, &ready_in_encode](ecs::Res<PipelineServer> server) {
                         if (pipeline_id && server->get_compute_pipeline(*pipeline_id)) {
                             ready_in_encode = true;
                         }
                     }).in_set(RenderSystems::Encode));

    app.update();
    render_app.extract(app);
    render_app.update();
    EXPECT_TRUE(ready_in_encode);
}

TEST(pipeline_reflection, shader_arguments_mix_reflection_and_manual_layout_on_gpu) {
    std::optional<app::App> app_opt;
    try {
        app_opt.emplace(make_render_test_app(true));
    } catch (const std::runtime_error& e) {
        if (std::string_view(e.what()) != "Failed to request WebGPU adapter") throw;
        GTEST_SKIP() << e.what();
    }
    auto& app = *app_opt;

    auto handle = app.resource_mut<assets::Assets<shader::Shader>>().add(shader::Shader::from_slang(R"slang(
struct TransformBlock {
    float3x3 basis;
    row_major float3x4 affine;
    float3 input_vec;
    float bias;
};
struct DirectBlock {
    float4 offset;
};
[[vk::binding(0, 0)]] ConstantBuffer<TransformBlock> xform;
[[vk::binding(1, 0)]] ConstantBuffer<DirectBlock> direct;
[[vk::binding(2, 0)]] RWStructuredBuffer<float4> out_buf;
[[vk::binding(3, 0)]] ConstantBuffer<DirectBlock> other;
[shader("compute")] [numthreads(1, 1, 1)]
void eval_matrices(uint3 id : SV_DispatchThreadID) {
    float3 a = mul(xform.basis, xform.input_vec);
    float3 b = mul(xform.affine, float4(xform.input_vec, 1.0));
    out_buf[0] = float4(a + b + xform.bias, 1.0) + direct.offset;
}
[shader("compute")] [numthreads(1, 1, 1)]
void eval_other() { out_buf[0] = other.offset; }
)slang", "glm_matrix_eval.slang"));

    auto& render_app   = app.sub_app_mut(Render);
    const auto& server = render_app.world().resource<PipelineServer>();
    const auto entry = [](std::uint32_t binding) {
        return wgpu::BindGroupLayoutEntry{}.setBinding(binding).setVisibility(wgpu::ShaderStage::eCompute);
    };
    const auto uniform_entry = [&](std::uint32_t binding, std::uint64_t size) {
        return entry(binding).setBuffer(
            wgpu::BufferBindingLayout{}.setType(wgpu::BufferBindingType::eUniform).setMinBindingSize(size));
    };
    const auto main_layout = BindGroupLayoutDescriptor::create(
        "matrix eval", std::vector<wgpu::BindGroupLayoutEntry>{
                           uniform_entry(0, 256), uniform_entry(1, 16),
                           entry(2).setBuffer(wgpu::BufferBindingLayout{}.setType(wgpu::BufferBindingType::eStorage)),
                           uniform_entry(3, 16)});
    const auto extra_layout = BindGroupLayoutDescriptor::create(
        "shared resources", std::vector<wgpu::BindGroupLayoutEntry>{
                                entry(0).setSampler(wgpu::SamplerBindingLayout{}.setType(
                                    wgpu::SamplerBindingType::eNonFiltering)),
                                entry(2).setTexture(wgpu::TextureBindingLayout{}
                                                        .setSampleType(wgpu::TextureSampleType::eFloat)
                                                        .setViewDimension(wgpu::TextureViewDimension::e2DArray))});
    const auto pid = server.queue_compute_pipeline(ComputePipelineDescriptor{}
                                                       .set_label("glm matrix eval")
                                                       .set_layout_policy(PipelineLayoutPolicy::Reflected)
                                                       .set_shader(handle)
                                                       .set_entry_point("eval_matrices")
                                                       .set_layout(0, main_layout)
                                                       .set_layout(1, extra_layout));

    std::optional<ComputePipeline> pipeline;
    ASSERT_TRUE(pump_until(app, [&] {
        if (const auto res = server.get_compute_pipeline(pid)) {
            pipeline = res->get();
            return true;
        }
        return false;
    }));
    ASSERT_TRUE(pipeline);
    const auto descriptor = server.get_compute_pipeline_descriptor(pid);
    ASSERT_TRUE(descriptor);
    EXPECT_EQ(&pipeline->descriptor(), &descriptor->get());

    // A copied pipeline still supplies its explicit layouts after the server is gone.
    const auto device = render_app.world().resource<wgpu::Device>();
    const auto queue  = render_app.world().resource<wgpu::Queue>();
    app_opt.reset();
    const auto out_native = device.createBuffer(
        wgpu::BufferDescriptor{}.setSize(16).setUsage(wgpu::BufferUsage::eStorage | wgpu::BufferUsage::eCopySrc));
    const auto direct_native = device.createBuffer(
        wgpu::BufferDescriptor{}.setSize(16).setUsage(wgpu::BufferUsage::eUniform | wgpu::BufferUsage::eCopyDst));
    const auto readback = device.createBuffer(
        wgpu::BufferDescriptor{}.setSize(16).setUsage(wgpu::BufferUsage::eMapRead | wgpu::BufferUsage::eCopyDst));
    const auto sampler = device.createSampler();
    const auto texture = device.createTexture(wgpu::TextureDescriptor{}
                                                  .setSize({1, 1, 1})
                                                  .setFormat(wgpu::TextureFormat::eRGBA8Unorm)
                                                  .setUsage(wgpu::TextureUsage::eTextureBinding));
    ASSERT_TRUE(sampler && texture);

    const glm::mat3 basis(glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 2.0f, 0.0f), glm::vec3(0.0f, 0.0f, 3.0f));
    const glm::mat4x3 affine(glm::vec3(1.0f, 0.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f),
                             glm::vec3(0.0f, 0.0f, 1.0f), glm::vec3(10.0f, 20.0f, 30.0f));
    const glm::vec3 v(2.0f, 3.0f, 4.0f);
    const glm::vec4 direct_offset(100.0f, 200.0f, 300.0f, 5.0f);
    queue.writeBuffer(direct_native, 0, &direct_offset, sizeof(direct_offset));

    auto args_res = ShaderArguments::create(*pipeline);
    ASSERT_TRUE(args_res);
    auto& args = *args_res;
    ASSERT_TRUE(args.set(*args.field("xform", "basis"), basis));
    ASSERT_TRUE(args.set(*args.field("xform", "affine"), affine));
    ASSERT_TRUE(args.set(*args.field("xform", "input_vec"), v));
    ASSERT_TRUE(args.set(*args.field("xform", "bias"), 0.5f));
    ASSERT_TRUE(args.uniform(*args.binding("direct"), BufferBinding{direct_native}));
    ASSERT_TRUE(args.storage_buffer(*args.binding("out_buf"), BufferBinding{out_native, 0, 16}));
    const auto inactive_field = args.field("other", "offset");
    ASSERT_TRUE(inactive_field);
    ASSERT_TRUE(args.set(*inactive_field, glm::vec4{0.0f}));

    const auto missing = args.build(device);
    ASSERT_FALSE(missing);
    const auto* missing_binding = missing.error().get_if<ShaderArgBuildError::MissingBinding>();
    ASSERT_NE(missing_binding, nullptr);
    EXPECT_EQ(missing_binding->binding, (shader::BindingId{1, 0}));

    const auto sampler_slot = args.binding(1, 0);
    const auto texture_slot = args.binding(1, 2);
    ASSERT_TRUE(sampler_slot && texture_slot);
    const auto absent = args.binding(1, 1);
    ASSERT_FALSE(absent);
    EXPECT_TRUE(absent.error().is<ShaderArgLookupError::BindingNotFound>());
    const auto wrong_resource = args.texture(*sampler_slot, texture);
    ASSERT_FALSE(wrong_resource);
    const auto* resource_error = wrong_resource.error().get_if<ShaderArgumentError::ResourceError>();
    ASSERT_NE(resource_error, nullptr);
    EXPECT_TRUE(resource_error->cause.is<ResourceBindError::CategoryMismatch>());
    ASSERT_TRUE(args.sampler(*sampler_slot, sampler));
    ASSERT_TRUE(args.texture(*texture_slot, texture));

    const auto groups_res = args.build(device);
    ASSERT_TRUE(groups_res);
    ASSERT_EQ(groups_res->size(), 2u);

    auto encoder = device.createCommandEncoder();
    auto pass    = encoder.beginComputePass();
    pass.setPipeline(pipeline->pipeline());
    for (const auto& g : *groups_res) pass.setBindGroup(g.index, g.group, std::span<const std::uint32_t>{});
    pass.dispatchWorkgroups(1, 1, 1);
    pass.end();
    encoder.copyBufferToBuffer(out_native, 0, readback, 0, 16);
    queue.submit(encoder.finish());

    bool done = false;
    bool ok   = false;
    std::array<float, 4> actual{};
    readback.mapAsync(wgpu::MapMode::eRead, 0, 16,
                      wgpu::BufferMapCallbackInfo{}
                          .setMode(wgpu::CallbackMode::eAllowProcessEvents)
                          .setCallback([&](wgpu::MapAsyncStatus st, wgpu::StringView) {
                              ok = (st == wgpu::MapAsyncStatus::eSuccess);
                              if (ok) {
                                  std::memcpy(actual.data(), readback.getConstMappedRange(0, 16), 16);
                                  readback.unmap();
                              }
                              done = true;
                          }));
    for (int i = 0; i < 1000 && !done; ++i) {
        device.poll(wgpu::Bool{true});
        if (!done) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_TRUE(done && ok);
    const glm::vec3 expected_xyz = (basis * v) + (affine * glm::vec4(v, 1.0f)) + 0.5f + glm::vec3(direct_offset);
    EXPECT_NEAR(actual[0], expected_xyz.x, 1e-4f);
    EXPECT_NEAR(actual[1], expected_xyz.y, 1e-4f);
    EXPECT_NEAR(actual[2], expected_xyz.z, 1e-4f);
    EXPECT_NEAR(actual[3], 1.0f + direct_offset.w, 1e-4f);
}

}  // namespace
