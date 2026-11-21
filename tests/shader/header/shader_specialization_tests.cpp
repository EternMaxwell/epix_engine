#include <gtest/gtest.h>
#include <slang-com-ptr.h>
#include <slang.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/ecs.hpp>
#include <epix/image.hpp>
#include <epix/mesh.hpp>
#include <epix/render.hpp>
#include <epix/shader.hpp>
#include <epix/task.hpp>
#include <epix/time.hpp>
#include <epix/window.hpp>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>
#include <webgpu/webgpu.hpp>

using namespace epix::app;
using namespace epix::assets;
using namespace epix::render;
using namespace epix::shader;

namespace {

struct IoTaskPoolInit {
    IoTaskPoolInit() { epix::task::IoTaskPool::get_or_init(epix::task::TaskPoolBuilder{}.num_threads(4).build()); }
} g_io_task_pool_init;

AssetId<Shader> make_id(std::uint8_t tag) {
    auto bytes  = std::array<std::uint8_t, 16>{0x54, 0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x00,
                                               0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, tag};
    return AssetId<Shader>(uuids::uuid(bytes));
}

struct MockCacheHarness {
    int loads = 0;
    std::vector<std::uint8_t> last_spirv;
    std::string last_wgsl;
    ShaderCache cache{
        wgpu::Device{},
        [this](const wgpu::Device&, const ShaderCacheSource& source,
               ValidateShader) -> std::expected<wgpu::ShaderModule, ShaderCacheError> {
            ++loads;
            if (const auto* spirv = std::get_if<ShaderCacheSource::SpirV>(&source.data)) {
                last_spirv.assign(spirv->bytes.begin(), spirv->bytes.end());
            } else if (const auto* wgsl = std::get_if<ShaderCacheSource::Wgsl>(&source.data)) {
                last_wgsl = std::string(wgsl->source);
            }
            return wgpu::ShaderModule{};
        }};
};

template <typename CauseT>
const CauseT* get_config_cause(const std::expected<CompiledShader, ShaderCacheError>& result) {
    if (result) return nullptr;
    const auto* cfg = std::get_if<ShaderCacheError::SpecializationConfigError>(&result.error().data);
    if (!cfg) return nullptr;
    return std::get_if<CauseT>(&cfg->cause);
}

struct GpuComputeContext {
    wgpu::Instance instance;
    wgpu::Adapter adapter;
    wgpu::Device device;
    wgpu::Queue queue;

    bool init() {
        instance = wgpu::createInstance();
        if (!instance) return false;
        adapter = instance.requestAdapter(wgpu::RequestAdapterOptions{});
        if (!adapter) return false;
        device = adapter.requestDevice(wgpu::DeviceDescriptor{});
        if (!device) return false;
        queue = device.getQueue();
        return static_cast<bool>(queue);
    }

    ShaderCache make_spirv_cache(int& loads) const {
        return ShaderCache(device, [&](const wgpu::Device& dev, const ShaderCacheSource& source,
                                       ValidateShader) -> std::expected<wgpu::ShaderModule, ShaderCacheError> {
            const auto* spirv = std::get_if<ShaderCacheSource::SpirV>(&source.data);
            if (!spirv) return std::unexpected(ShaderCacheError::create_module_failed("expected SPIR-V"));
            ++loads;
            return dev.createShaderModule(wgpu::ShaderModuleDescriptor{}.setNextInChain(
                wgpu::ShaderSourceSPIRV{}
                    .setCode(reinterpret_cast<const std::uint32_t*>(spirv->bytes.data()))
                    .setCodeSize(static_cast<std::uint32_t>(spirv->bytes.size() / sizeof(std::uint32_t)))));
        });
    }

    template <std::size_t N>
    std::optional<std::array<std::uint32_t, N>> dispatch_u32(const wgpu::ShaderModule& mod,
                                                             std::string_view entry,
                                                             std::uint32_t groups_x = 1) const {
        const auto pipeline = device.createComputePipeline(wgpu::ComputePipelineDescriptor{}.setCompute(
            wgpu::ComputeState{}.setModule(mod).setEntryPoint(entry)));
        if (!pipeline) return std::nullopt;
        constexpr std::size_t k_bytes = sizeof(std::uint32_t) * N;
        const auto output = device.createBuffer(wgpu::BufferDescriptor{}.setSize(k_bytes).setUsage(
            wgpu::BufferUsage::eStorage | wgpu::BufferUsage::eCopySrc));
        const auto readback = device.createBuffer(wgpu::BufferDescriptor{}.setSize(k_bytes).setUsage(
            wgpu::BufferUsage::eCopyDst | wgpu::BufferUsage::eMapRead));
        const auto group = device.createBindGroup(wgpu::BindGroupDescriptor{}
                                                      .setLayout(pipeline.getBindGroupLayout(0))
                                                      .setEntries(std::array{wgpu::BindGroupEntry{}
                                                                                 .setBinding(0)
                                                                                 .setBuffer(output)
                                                                                 .setSize(k_bytes)}));
        if (!group) return std::nullopt;
        const auto encoder = device.createCommandEncoder();
        {
            const auto pass = encoder.beginComputePass();
            pass.setPipeline(pipeline);
            pass.setBindGroup(0, group, std::span<const std::uint32_t>{});
            pass.dispatchWorkgroups(groups_x, 1, 1);
            pass.end();
        }
        encoder.copyBufferToBuffer(output, 0, readback, 0, k_bytes);
        queue.submit(encoder.finish());

        struct State {
            bool done = false;
            std::optional<std::array<std::uint32_t, N>> values;
        };
        const auto state = std::make_shared<State>();
        readback.mapAsync(wgpu::MapMode::eRead, 0, k_bytes,
                          wgpu::BufferMapCallbackInfo{}
                              .setMode(wgpu::CallbackMode::eAllowProcessEvents)
                              .setCallback(wgpu::BufferMapCallback(
                                  [state, readback](wgpu::MapAsyncStatus status, wgpu::StringView) {
                                      if (status == wgpu::MapAsyncStatus::eSuccess) {
                                          auto& vals = state->values.emplace();
                                          std::memcpy(vals.data(), readback.getConstMappedRange(0, k_bytes), k_bytes);
                                          readback.unmap();
                                      }
                                      state->done = true;
                                  })));
        for (int attempt = 0; attempt < 2000 && !state->done; ++attempt) device.poll(wgpu::Bool(true));
        return state->values;
    }
};

std::vector<std::uint8_t> capture_valid_spirv(std::string_view slang_source = R"slang(
[[vk::binding(0, 0)]] RWStructuredBuffer<uint> outBuf;
[shader("compute")] [numthreads(1, 1, 1)]
void computeMain() { outBuf[0] = 42u; }
)slang") {
    MockCacheHarness harness;
    const auto id = make_id(0xfe);
    harness.cache.set_shader(id, Shader::from_slang(std::string(slang_source), "capture_spirv.slang"));
    auto compiled = harness.cache.get(CachedPipelineId{1}, id, {}, "computeMain");
    EXPECT_TRUE(compiled.has_value());
    return harness.last_spirv;
}

std::vector<std::uint8_t> compile_ir_bytes(const char* source, const char* module_name, const char* virtual_path) {
    Slang::ComPtr<slang::IGlobalSession> global;
    if (SLANG_FAILED(slang::createGlobalSession(global.writeRef()))) return {};
    slang::TargetDesc target{};
    target.format = SLANG_SPIRV;
    slang::SessionDesc desc{};
    desc.targets     = &target;
    desc.targetCount = 1;
    Slang::ComPtr<slang::ISession> session;
    if (SLANG_FAILED(global->createSession(desc, session.writeRef()))) return {};
    auto* mod = session->loadModuleFromSourceString(module_name, virtual_path, source);
    if (!mod) return {};
    Slang::ComPtr<ISlangBlob> blob;
    if (SLANG_FAILED(mod->serialize(blob.writeRef())) || !blob) return {};
    const auto* bytes = static_cast<const std::uint8_t*>(blob->getBufferPointer());
    return {bytes, bytes + blob->getBufferSize()};
}

TEST(ShaderSpecializationGpu, CombinesModuleTypeParamInterleavedEntryLinksDefinesAndCacheReuse) {
    GpuComputeContext gpu;
    if (!gpu.init()) GTEST_SKIP() << "No native WebGPU adapter";

    int loads         = 0;
    ShaderCache cache = gpu.make_spirv_cache(loads);

    const auto lib_id  = make_id(0x01);
    const auto root_id = make_id(0x02);

    auto lib_shader = Shader::from_slang(R"slang(
module spec.lib;
public interface IKernel { uint compute(uint x); }
public struct AddThree : IKernel { public uint compute(uint x) { return x + 3u; } };
public struct MulFive : IKernel { public uint compute(uint x) { return x * 5u; } };
public type_param LibKernel : IKernel;
public uint evalLibKernel(uint x) {
    LibKernel k;
    return k.compute(x);
}
)slang",
                                         "spec/lib.slang");
    lib_shader.specialization.add_module("LibKernel", ShaderSpecialization::type("AddThree"));
    cache.set_shader(lib_id, std::move(lib_shader));

    auto root_shader = Shader::from_slang(R"slang(
import spec.lib;

interface IRootOp { uint apply(uint v); }
struct ScaleTwo : IRootOp { uint apply(uint v) { return v * 2u; } };
struct OffsetSeven : IRootOp { uint apply(uint v) { return v + 7u; } };
type_param RootOp : IRootOp;

extern static const uint kRequired;
extern static const float kOptional = 1.0f;
namespace Ns {
    extern static const int kBias;
}

[[vk::binding(0, 0)]] RWStructuredBuffer<uint> outBuf;

[shader("compute")] [numthreads(Count, 1, 1)]
void run<let Rows : uint, LocalK : IKernel, let Count : uint>(uint tid : SV_GroupIndex) {
    RootOp rootOp;
    LocalK localK;
    uint base = evalLibKernel(tid) + rootOp.apply(localK.compute(Rows)) + kRequired + uint(kOptional) + uint(Ns::kBias);
#ifdef EXTRA_BONUS
    base += EXTRA_BONUS;
#endif
    outBuf[tid] = base;
}
)slang",
                                          "spec/root.slang");
    root_shader.specialization.add_module("RootOp", ShaderSpecialization::type("ScaleTwo"));
    cache.set_shader(root_id, std::move(root_shader));

    // Build first request; insert maps in one order.
    ShaderSpecializations spec1;
    spec1.add_define("EXTRA_BONUS", ShaderSpecialization::define(10u))
        .add_module(lib_id, "LibKernel", ShaderSpecialization::type("MulFive"))
        .add_entry("run", "Rows", ShaderSpecialization::value(2u))
        .add_entry("run", "LocalK", ShaderSpecialization::type("AddThree"))
        .add_entry("run", "Count", ShaderSpecialization::value(3u))
        .add_link("kRequired", ShaderSpecialization::value("4u"))
        .add_link("kOptional", ShaderSpecialization::value("2.5f"))
        .add_link("Ns::kBias", ShaderSpecialization::value(6));

    // Expected at tid = 0, 1, 2:
    //   LocalK = AddThree -> LocalK.compute(Rows=2) = 5
    //   RootOp = ScaleTwo -> rootOp.apply(5) = 10
    //   evalLibKernel(tid) with MulFive -> tid * 5
    //   links: kRequired=4 + uint(kOptional=2.5)=2 + Ns::kBias=6 => 12
    //   define: EXTRA_BONUS=10
    //   Total: tid*5 + 10 + 12 + 10 = tid*5 + 32 -> {32, 37, 42}
    const auto compiled1 = cache.get(CachedPipelineId{1}, root_id, spec1, "run");
    ASSERT_TRUE(compiled1) << compiled1.error().message();
    ASSERT_TRUE(compiled1->interface);
    EXPECT_EQ(compiled1->interface->get().entries()[0].workgroup_size(), (std::array<std::uint32_t, 3>{3, 1, 1}));
    const auto readback1 = gpu.dispatch_u32<3>(compiled1->module, "run");
    ASSERT_TRUE(readback1);
    EXPECT_EQ(*readback1, (std::array<std::uint32_t, 3>{32u, 37u, 42u}));
    EXPECT_EQ(loads, 1);

    // Reverse insertion order across every map: must hit the exact same cached variant without recompiling!
    ShaderSpecializations spec_reordered;
    spec_reordered.add_link("Ns::kBias", ShaderSpecialization::value(6))
        .add_link("kOptional", ShaderSpecialization::value("2.5f"))
        .add_link("kRequired", ShaderSpecialization::value("4u"))
        .add_entry("Count", ShaderSpecialization::value(3u))
        .add_entry("LocalK", ShaderSpecialization::type("AddThree"))
        .add_entry("Rows", ShaderSpecialization::value(2u))
        .add_module("RootOp", ShaderSpecialization::type("ScaleTwo"))
        .add_module(lib_id, "LibKernel", ShaderSpecialization::type("MulFive"))
        .add_define("EXTRA_BONUS", ShaderSpecialization::define(10u));

    const auto cached_hit = cache.get(CachedPipelineId{2}, root_id, spec_reordered, "run");
    ASSERT_TRUE(cached_hit) << cached_hit.error().message();
    EXPECT_EQ(cached_hit->module, compiled1->module);
    EXPECT_EQ(&cached_hit->interface->get(), &compiled1->interface->get());
    EXPECT_EQ(loads, 1);

    // Change root module type_param + omit optional link + omit define -> distinct variant.
    ShaderSpecializations spec2;
    spec2.add_module("RootOp", ShaderSpecialization::type("OffsetSeven"))
        .add_entry("Rows", ShaderSpecialization::value(2u))
        .add_entry("LocalK", ShaderSpecialization::type("AddThree"))
        .add_entry("Count", ShaderSpecialization::value(2u))
        .add_link("kRequired", ShaderSpecialization::value(4u))
        .add_link("Ns::kBias", ShaderSpecialization::value(6));

    // Expected at tid = 0, 1:
    //   LibKernel uses lib default AddThree -> tid + 3
    //   LocalK = AddThree -> LocalK.compute(2) = 5; RootOp = OffsetSeven -> 5 + 7 = 12
    //   links: kRequired=4 + uint(kOptional default 1.0)=1 + Ns::kBias=6 => 11
    //   Total: (tid + 3) + 12 + 11 = tid + 26 -> {26, 27}
    const auto compiled2 = cache.get(CachedPipelineId{3}, root_id, spec2, "run");
    ASSERT_TRUE(compiled2) << compiled2.error().message();
    EXPECT_NE(compiled2->module, compiled1->module);
    EXPECT_EQ(loads, 2);
    const auto readback2 = gpu.dispatch_u32<2>(compiled2->module, "run");
    ASSERT_TRUE(readback2);
    EXPECT_EQ(*readback2, (std::array<std::uint32_t, 2>{26u, 27u}));
}

TEST(ShaderSpecializationMergeM2, TopologicalDagDominanceAndConflictResolution) {
    MockCacheHarness harness;
    const auto leaf_id     = make_id(0x10);
    const auto bridge_a_id = make_id(0x11);
    const auto bridge_b_id = make_id(0x12);
    const auto root_id     = make_id(0x13);

    auto make_leaf = [] {
        auto s = Shader::from_slang(R"slang(
module dag.leaf;
public interface IVal { uint get(); }
public struct ValA : IVal { public uint get() { return 1u; } };
public struct ValB : IVal { public uint get() { return 2u; } };
public struct ValC : IVal { public uint get() { return 3u; } };
public type_param LeafMod : IVal;
public uint leaf_fn() {
    LeafMod m;
    return m.get();
}
)slang",
                                    "dag/leaf.slang");
        s.specialization.add_define("M2_DEF", ShaderSpecialization::define(1u))
            .add_module("LeafMod", ShaderSpecialization::type("ValA"));
        return s;
    };

    auto make_bridge = [&](std::string mod_name, std::string path_name, unsigned def_val, std::string_view type_name,
                           unsigned link_val) {
        auto s = Shader::from_slang("module " + mod_name + ";\nimport dag.leaf;\nextern static const uint kShared;\n"
                                    "public uint " + path_name + "_fn() { return leaf_fn() + kShared; }\n",
                                    "dag/" + path_name + ".slang");
        s.specialization.add_define("M2_DEF", ShaderSpecialization::define(def_val))
            .add_module(leaf_id, "LeafMod", ShaderSpecialization::type(type_name))
            .add_link("kShared", ShaderSpecialization::value(link_val));
        return s;
    };

    auto make_root = [&](ShaderSpecializations root_spec) {
        auto s = Shader::from_slang(R"slang(
import dag.bridge_a;
import dag.bridge_b;
RWStructuredBuffer<uint> outBuf;
[shader("compute")] [numthreads(M2_DEF, 1, 1)]
void main() { outBuf[0] = a_fn() + b_fn(); }
)slang",
                                    "dag/root.slang");
        s.specialization = std::move(root_spec);
        return s;
    };

    harness.cache.set_shader(leaf_id, make_leaf());
    // bridge_a and bridge_b both dominate leaf, but have different values from each other.
    harness.cache.set_shader(bridge_a_id, make_bridge("dag.bridge_a", "a", 2u, "ValB", 10u));
    harness.cache.set_shader(bridge_b_id, make_bridge("dag.bridge_b", "b", 4u, "ValC", 20u));
    harness.cache.set_shader(root_id, make_root({}));

    // Undominated siblings disagree on M2_DEF -> ConflictingDefaults.
    const auto def_conflict = harness.cache.get(CachedPipelineId{1}, root_id, {}, "main");
    EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::ConflictingDefaults>(def_conflict), nullptr);
    EXPECT_EQ(harness.loads, 0);

    // Agreeing siblings on defines & link, disagreeing on LeafMod -> ConflictingDefaults on module slot.
    harness.cache.set_shader(bridge_b_id, make_bridge("dag.bridge_b", "b", 2u, "ValC", 10u));
    const auto mod_conflict = harness.cache.get(CachedPipelineId{2}, root_id, {}, "main");
    ASSERT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::ConflictingDefaults>(mod_conflict), nullptr);
    EXPECT_NE(mod_conflict.error().message().find("LeafMod"), std::string::npos);

    // Agreeing siblings on module too, disagreeing only on kShared -> ConflictingDefaults on link.
    harness.cache.set_shader(bridge_b_id, make_bridge("dag.bridge_b", "b", 2u, "ValB", 20u));
    const auto link_conflict = harness.cache.get(CachedPipelineId{3}, root_id, {}, "main");
    ASSERT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::ConflictingDefaults>(link_conflict),
              nullptr);
    EXPECT_NE(link_conflict.error().message().find("kShared"), std::string::npos);

    // Pipeline overrides resolve sibling conflicts on defines, module, and links cleanly!
    const auto pipe_resolved = harness.cache.get(
        CachedPipelineId{4}, root_id,
        ShaderSpecializations{}
            .add_define("M2_DEF", ShaderSpecialization::define(4u))
            .add_module(leaf_id, "LeafMod", ShaderSpecialization::type("ValC"))
            .add_link("kShared", ShaderSpecialization::value(30u)),
        "main");
    ASSERT_TRUE(pipe_resolved) << pipe_resolved.error().message();
    EXPECT_EQ(pipe_resolved->interface->get().entries()[0].workgroup_size(), (std::array<std::uint32_t, 3>{4, 1, 1}));

    // Root asset default dominating both bridge_a and bridge_b also resolves conflicts cleanly!
    harness.cache.set_shader(bridge_b_id, make_bridge("dag.bridge_b", "b", 4u, "ValC", 20u));
    harness.cache.set_shader(root_id, make_root(ShaderSpecializations{}
                                                    .add_define("M2_DEF", ShaderSpecialization::define(2u))
                                                    .add_module(leaf_id, "LeafMod", ShaderSpecialization::type("ValA"))
                                                    .add_link("kShared", ShaderSpecialization::value(15u))));
    const auto root_resolved = harness.cache.get(CachedPipelineId{5}, root_id, {}, "main");
    ASSERT_TRUE(root_resolved) << root_resolved.error().message();
    EXPECT_EQ(root_resolved->interface->get().entries()[0].workgroup_size(), (std::array<std::uint32_t, 3>{2, 1, 1}));
}

TEST(ShaderSpecializationActiveEntries, SharedSpecsInactiveEntryExclusionWholeModuleAndRequiredSlots) {
    MockCacheHarness harness;
    const auto multi_id    = make_id(0x20);
    const auto empty_ep_id = make_id(0x21);

    auto multi = Shader::from_slang(R"slang(
RWStructuredBuffer<uint> outBuf;
[shader("compute")] [numthreads(FillCount, 1, 1)]
void fill<let FillCount : uint>(uint3 tid : SV_DispatchThreadID) {
    outBuf[tid.x] = FillCount;
}
[shader("compute")] [numthreads(1, 1, 1)]
void clear<let ClearVal : uint>() {
    outBuf[0] = ClearVal;
}
[shader("compute")] [numthreads(InspectX, 1, 1)]
void inspect<let InspectX : uint>() {
    outBuf[1] = InspectX;
}
)slang",
                                    "entries/multi.slang");
    // Asset default attaches defaults for multiple entries at once.
    multi.specialization.add_entry("clear", "ClearVal", ShaderSpecialization::value(9u))
        .add_entry("inspect", "InspectX", ShaderSpecialization::value(1u));
    harness.cache.set_shader(multi_id, std::move(multi));

    // Shared spec configures all entries simultaneously.
    ShaderSpecializations shared_spec;
    shared_spec.add_entry("fill", "FillCount", ShaderSpecialization::value(4u))
        .add_entry("clear", "ClearVal", ShaderSpecialization::value(7u))
        .add_entry("inspect", "InspectX", ShaderSpecialization::value(2u));

    const auto fill1 = harness.cache.get(CachedPipelineId{1}, multi_id, shared_spec, "fill");
    ASSERT_TRUE(fill1) << fill1.error().message();
    EXPECT_EQ(fill1->interface->get().entries()[0].workgroup_size(), (std::array<std::uint32_t, 3>{4, 1, 1}));
    EXPECT_EQ(harness.loads, 1);

    // Mutating inactive entries ('clear' / 'inspect') while compiling 'fill' must reuse cache key!
    ShaderSpecializations shared_spec_mutated = shared_spec;
    shared_spec_mutated.entry("inspect")["InspectX"] = ShaderSpecialization::value(8u);
    shared_spec_mutated.entry("clear")["ClearVal"]   = ShaderSpecialization::value(99u);
    const auto fill2 = harness.cache.get(CachedPipelineId{2}, multi_id, shared_spec_mutated, "fill");
    ASSERT_TRUE(fill2) << fill2.error().message();
    EXPECT_EQ(&fill2->interface->get(), &fill1->interface->get());
    EXPECT_EQ(harness.loads, 1);

    // Yet an invalid WrongKind on an inactive entry must still be caught (even on warm cache!).
    ShaderSpecializations bad_inactive = shared_spec;
    bad_inactive.entry("inspect")["InspectX"] = ShaderSpecialization::type("uint");
    const auto bad_fill = harness.cache.get(CachedPipelineId{3}, multi_id, bad_inactive, "fill");
    ASSERT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::WrongKind>(bad_fill), nullptr);
    EXPECT_EQ(harness.loads, 1);

    // Whole-module specialization (entry == ""): activates all 3 entries together!
    const auto all_entries = harness.cache.get(CachedPipelineId{4}, multi_id, shared_spec, "");
    ASSERT_TRUE(all_entries) << all_entries.error().message();
    EXPECT_EQ(all_entries->interface->get().entry_count(), 3u);
    EXPECT_EQ(harness.loads, 2);

    // Nameless entry() shorthand is invalid when entry == "".
    const auto nameless_whole = harness.cache.get(
        CachedPipelineId{5}, multi_id, ShaderSpecializations{}.add_entry("FillCount", ShaderSpecialization::value(4u)),
        "");
    ASSERT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::InvalidEntryContext>(nameless_whole),
              nullptr);

    // Nameless entry() shorthand is invalid in asset defaults.
    auto bad_asset = Shader::from_slang("[shader(\"compute\")] [numthreads(1,1,1)] void main<let N:uint>() {}",
                                        "entries/bad_default.slang");
    bad_asset.specialization.add_entry("N", ShaderSpecialization::value(1u));
    const auto bad_asset_id = make_id(0x22);
    harness.cache.set_shader(bad_asset_id, std::move(bad_asset));
    const auto bad_asset_res = harness.cache.get(CachedPipelineId{6}, bad_asset_id, {}, "main");
    ASSERT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::InvalidEntryContext>(bad_asset_res),
              nullptr);

    // Shader with 0 entry points returns SlangCompileError::Stage::NoEntryPoints.
    harness.cache.set_shader(empty_ep_id, Shader::from_slang("module empty_lib; public int x() { return 1; }\n",
                                                             "entries/empty.slang"));
    const auto no_eps = harness.cache.get(CachedPipelineId{7}, empty_ep_id, {}, "");
    ASSERT_FALSE(no_eps);
    ASSERT_TRUE(std::holds_alternative<ShaderCacheError::SlangCompileError>(no_eps.error().data));
    EXPECT_EQ(std::get<ShaderCacheError::SlangCompileError>(no_eps.error().data).stage,
              ShaderCacheError::SlangCompileError::Stage::NoEntryPoints);

    // MissingParameter checks: module slot, active entry slot, and required uninitialized scalar link.
    const auto missing_id = make_id(0x23);
    harness.cache.set_shader(missing_id, Shader::from_slang(R"slang(
interface IAct { uint v(); }
struct ActImpl : IAct { uint v() { return 1u; } };
type_param ModSlot : IAct;
extern static const uint kRequiredLink;
extern static const uint kDefaultedLink = 3u;
RWStructuredBuffer<uint> outBuf;
[shader("compute")] [numthreads(1, 1, 1)]
void computeMain<let EpParam : uint>() {
    ModSlot a;
    outBuf[0] = a.v() + EpParam + kRequiredLink + kDefaultedLink;
}
)slang",
                                                            "entries/missing.slang"));

    const auto miss_mod = harness.cache.get(CachedPipelineId{8}, missing_id, {}, "computeMain");
    const auto* miss_m_cause = get_config_cause<ShaderCacheError::SpecializationConfigError::MissingParameter>(miss_mod);
    ASSERT_NE(miss_m_cause, nullptr);
    EXPECT_TRUE(std::holds_alternative<ShaderCacheError::SpecializationConfigError::ModuleAt>(miss_m_cause->target));

    const auto miss_ep = harness.cache.get(
        CachedPipelineId{9}, missing_id, ShaderSpecializations{}.add_module("ModSlot", ShaderSpecialization::type("ActImpl")),
        "computeMain");
    const auto* miss_e_cause = get_config_cause<ShaderCacheError::SpecializationConfigError::MissingParameter>(miss_ep);
    ASSERT_NE(miss_e_cause, nullptr);
    EXPECT_TRUE(std::holds_alternative<ShaderCacheError::SpecializationConfigError::EntryAt>(miss_e_cause->target));

    const auto miss_link = harness.cache.get(
        CachedPipelineId{10}, missing_id,
        ShaderSpecializations{}
            .add_module("ModSlot", ShaderSpecialization::type("ActImpl"))
            .add_entry("EpParam", ShaderSpecialization::value(2u)),
        "computeMain");
    const auto* miss_l_cause =
        get_config_cause<ShaderCacheError::SpecializationConfigError::MissingParameter>(miss_link);
    ASSERT_NE(miss_l_cause, nullptr);
    EXPECT_TRUE(std::holds_alternative<ShaderCacheError::SpecializationConfigError::LinkAt>(miss_l_cause->target));

    // Providing kRequiredLink (while omitting kDefaultedLink) succeeds!
    const auto complete = harness.cache.get(
        CachedPipelineId{11}, missing_id,
        ShaderSpecializations{}
            .add_module("ModSlot", ShaderSpecialization::type("ActImpl"))
            .add_entry("EpParam", ShaderSpecialization::value(2u))
            .add_link("kRequiredLink", ShaderSpecialization::value(5u)),
        "computeMain");
    ASSERT_TRUE(complete) << complete.error().message();
}

TEST(ShaderSpecializationClosureFiltering, L2OutOfClosureSkippingAndStrictInClosureDiagnostics) {
    MockCacheHarness harness;
    const auto unrelated_id = make_id(0x30);
    const auto lib_id       = make_id(0x31);
    const auto root_id      = make_id(0x32);
    const auto wgsl_id      = make_id(0x33);
    const auto spirv_id     = make_id(0x34);

    harness.cache.set_shader(lib_id, Shader::from_slang(R"slang(
module closure.lib;
public interface ILib { uint f(); }
public struct LibA : ILib { public uint f() { return 1u; } };
type_param SharedName : ILib;
public uint libEval() { SharedName ls; return ls.f(); }
namespace A { public extern static const uint kDup = 1u; }
namespace B { public extern static const uint kDup = 2u; }
export static const uint kExported = 9u;
)slang",
                                                        "closure/lib.slang"));

    harness.cache.set_shader(root_id, Shader::from_slang(R"slang(
import closure.lib;
type_param SharedName : ILib;
extern static const uint kExported;
namespace L { extern static const uint kUnique = 4u; }
RWStructuredBuffer<uint> outBuf;
namespace N1 {
    [shader("compute")] [numthreads(1, 1, 1)]
    void work<let X : uint>() { SharedName s; outBuf[0] = s.f() + libEval() + X + kExported + L::kUnique + A::kDup + B::kDup; }
}
namespace N2 {
    [shader("compute")] [numthreads(1, 1, 1)]
    void work<let X : uint>() { outBuf[0] = X; }
    [shader("compute")] [numthreads(1, 1, 1)]
    void solo<let X : uint>() { outBuf[0] = X; }
}
)slang",
                                                         "closure/root.slang"));

    const auto baseline_spec = [&] {
        return ShaderSpecializations{}
            .add_module("SharedName", ShaderSpecialization::type("LibA"))       // relative -> root! (no ambiguity with lib!)
            .add_module(lib_id, "SharedName", ShaderSpecialization::type("LibA"))
            .add_entry("N1::work", "X", ShaderSpecialization::value(1u))
            .add_entry("N2::work", "X", ShaderSpecialization::value(2u))
            .add_entry("N2::solo", "X", ShaderSpecialization::value(3u));
    };

    // Out-of-closure explicit-owner module/entry are silently skipped on Slang!
    auto slang_with_unrelated = baseline_spec();
    slang_with_unrelated.add_module(unrelated_id, "Anything", ShaderSpecialization::type("NoSuchType"))
        .add_entry(unrelated_id, "noEntry", "Y", ShaderSpecialization::define(true));
    const auto slang_ok = harness.cache.get(CachedPipelineId{1}, root_id, slang_with_unrelated, "N1::work");
    ASSERT_TRUE(slang_ok) << slang_ok.error().message();

    // Out-of-closure explicit-owner skipped identically on WGSL and SPIR-V!
    harness.cache.set_shader(
        wgsl_id, Shader::from_wgsl("@compute @workgroup_size(1) fn computeMain() {}", "closure/simple.wgsl"));
    const auto wgsl_skip = harness.cache.get(
        CachedPipelineId{2}, wgsl_id,
        ShaderSpecializations{}
            .add_module(unrelated_id, "Anything", ShaderSpecialization::type("Foo"))
            .add_entry(unrelated_id, "ep", "P", ShaderSpecialization::value(1u)),
        "computeMain");
    ASSERT_TRUE(wgsl_skip) << wgsl_skip.error().message();

    const auto spirv_bytes = capture_valid_spirv();
    ASSERT_FALSE(spirv_bytes.empty());
    harness.cache.set_shader(spirv_id, Shader::from_spirv(spirv_bytes, "closure/simple.spv"));
    const auto spirv_skip = harness.cache.get(
        CachedPipelineId{3}, spirv_id,
        ShaderSpecializations{}
            .add_module(unrelated_id, "Anything", ShaderSpecialization::type("Foo"))
            .add_entry(unrelated_id, "ep", "P", ShaderSpecialization::value(1u)),
        "computeMain");
    ASSERT_TRUE(spirv_skip) << spirv_skip.error().message();

    const int loads_before_invalids = harness.loads;

    // UnknownTarget checks (even when valid variant is already cached!).
    {
        auto s = baseline_spec().add_module("NoSuchModSlot", ShaderSpecialization::type("LibA"));
        EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::UnknownTarget>(
                      harness.cache.get(CachedPipelineId{10}, root_id, s, "N1::work")),
                  nullptr);
    }
    {
        auto s = baseline_spec().add_module(lib_id, "NoSuchLibSlot", ShaderSpecialization::type("LibA"));
        EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::UnknownTarget>(
                      harness.cache.get(CachedPipelineId{11}, root_id, s, "N1::work")),
                  nullptr);
    }
    {
        auto s = baseline_spec().add_entry("N1::missing", "X", ShaderSpecialization::value(1u));
        EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::UnknownTarget>(
                      harness.cache.get(CachedPipelineId{12}, root_id, s, "N1::work")),
                  nullptr);
    }
    {
        auto s = baseline_spec().add_entry("solo", "X", ShaderSpecialization::value(1u));  // requires qualified!
        EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::UnknownTarget>(
                      harness.cache.get(CachedPipelineId{13}, root_id, s, "N1::work")),
                  nullptr);
    }
    {
        auto s = baseline_spec().add_entry("N1::work", "NoSuchParam", ShaderSpecialization::value(1u));
        EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::UnknownTarget>(
                      harness.cache.get(CachedPipelineId{14}, root_id, s, "N1::work")),
                  nullptr);
    }
    {
        auto s = baseline_spec().add_link("noSuchLink", ShaderSpecialization::value(1u));
        EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::UnknownTarget>(
                      harness.cache.get(CachedPipelineId{15}, root_id, s, "N1::work")),
                  nullptr);
    }

    // AmbiguousTarget on short entry & short link matching multiple qualified targets.
    {
        auto s = baseline_spec().add_entry("work", "X", ShaderSpecialization::value(1u));
        EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::AmbiguousTarget>(
                      harness.cache.get(CachedPipelineId{16}, root_id, s, "N1::work")),
                  nullptr);
    }
    {
        auto s = baseline_spec().add_link("kDup", ShaderSpecialization::value(3u));
        EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::AmbiguousTarget>(
                      harness.cache.get(CachedPipelineId{17}, root_id, s, "N1::work")),
                  nullptr);
    }

    // DuplicateTarget when relative & explicit resolve to the same slot;
    // UnknownTarget for unqualified namespaced link; UnsupportedConfiguration for already-exported extern link.
    {
        auto s = baseline_spec().add_module(root_id, "SharedName", ShaderSpecialization::type("LibA"));
        EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::DuplicateTarget>(
                      harness.cache.get(CachedPipelineId{18}, root_id, s, "N1::work")),
                  nullptr);
    }
    {
        auto s = baseline_spec().add_entry("X", ShaderSpecialization::value(1u));  // collides with N1::work!
        EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::DuplicateTarget>(
                      harness.cache.get(CachedPipelineId{19}, root_id, s, "N1::work")),
                  nullptr);
    }
    {
        auto s = baseline_spec().add_link("kUnique", ShaderSpecialization::value(5u));  // requires L::kUnique!
        EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::UnknownTarget>(
                      harness.cache.get(CachedPipelineId{20}, root_id, s, "N1::work")),
                  nullptr);
    }
    {
        auto s = baseline_spec().add_link("kExported", ShaderSpecialization::value(9u));  // already exported!
        EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::UnsupportedConfiguration>(
                      harness.cache.get(CachedPipelineId{24}, root_id, s, "N1::work")),
                  nullptr);
    }

    // WrongKind on link & module slot & defines.
    {
        auto s = baseline_spec().add_link("L::kUnique", ShaderSpecialization::type("LibA"));
        EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::WrongKind>(
                      harness.cache.get(CachedPipelineId{21}, root_id, s, "N1::work")),
                  nullptr);
    }
    {
        auto s = baseline_spec();
        s.module()["SharedName"] = ShaderSpecialization::value(1u);
        EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::WrongKind>(
                      harness.cache.get(CachedPipelineId{22}, root_id, s, "N1::work")),
                  nullptr);
    }
    {
        auto s = baseline_spec().add_define("BAD_DEF", ShaderSpecialization::value("1"));
        EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::WrongKind>(
                      harness.cache.get(CachedPipelineId{23}, root_id, s, "N1::work")),
                  nullptr);
    }

    EXPECT_EQ(harness.loads, loads_before_invalids) << "Invalid cached-key validation calls must never load modules";
}

TEST(ShaderSpecializationBackends, RejectsUnsupportedFeaturesAcrossSlangWgslSlangIrAndSpirv) {
    MockCacheHarness harness;

    // 1. Existential slots & unsupported extern declarations in Slang.
    const auto exist_id = make_id(0x40);
    harness.cache.set_shader(exist_id, Shader::from_slang(R"slang(
interface IParam { uint v(); }
RWStructuredBuffer<uint> outBuf;
[shader("compute")] [numthreads(1, 1, 1)]
void main(IParam p) { outBuf[0] = p.v(); }
)slang",
                                                          "backends/existential.slang"));
    EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::UnsupportedConfiguration>(
                  harness.cache.get(CachedPipelineId{1}, exist_id, {}, "main")),
              nullptr);

    const auto extern_id = make_id(0x41);
    harness.cache.set_shader(extern_id, Shader::from_slang(R"slang(
interface IFoo { uint v(); }
extern struct BadType : IFoo;
extern static const float2 BadVec;
extern uint badFn();
RWStructuredBuffer<uint> outBuf;
[shader("compute")] [numthreads(1, 1, 1)]
void main() { outBuf[0] = 1u; }
)slang",
                                                           "backends/unsupported_externs.slang"));
    for (const auto& link_name : std::array{"BadType", "BadVec", "badFn"}) {
        SCOPED_TRACE(link_name);
        const auto res = harness.cache.get(
            CachedPipelineId{2}, extern_id,
            ShaderSpecializations{}.add_link(link_name, ShaderSpecialization::value(1u)), "main");
        EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::UnsupportedConfiguration>(res),
                  nullptr);
    }

    // 2. WGSL backend restrictions (non-Define in defines, links/module/entry rejected, M2 sibling conflicts).
    const auto wgsl_leaf_a = make_id(0x42);
    const auto wgsl_leaf_b = make_id(0x43);
    const auto wgsl_root   = make_id(0x44);

    auto w_a = Shader::from_wgsl("fn a_fn() -> u32 { return 1u; }\n", "backends/a.wgsl");
    w_a.import_path = ShaderImport::custom("wgsl_m2/a");
    w_a.specialization.add_define("WGSL_SHARED", ShaderSpecialization::define(1u));
    harness.cache.set_shader(wgsl_leaf_a, std::move(w_a));

    auto w_b = Shader::from_wgsl("fn b_fn() -> u32 { return 2u; }\n", "backends/b.wgsl");
    w_b.import_path = ShaderImport::custom("wgsl_m2/b");
    w_b.specialization.add_define("WGSL_SHARED", ShaderSpecialization::define(2u));
    harness.cache.set_shader(wgsl_leaf_b, std::move(w_b));

    harness.cache.set_shader(wgsl_root, Shader::from_wgsl(R"wgsl(
#import wgsl_m2::a
#import wgsl_m2::b
@compute @workgroup_size(1) fn computeMain() {}
)wgsl",
                                                          "backends/root.wgsl"));

    EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::ConflictingDefaults>(
                  harness.cache.get(CachedPipelineId{3}, wgsl_root, {}, "computeMain")),
              nullptr);
    EXPECT_TRUE(harness.cache.get(
        CachedPipelineId{4}, wgsl_root,
        ShaderSpecializations{}.add_define("WGSL_SHARED", ShaderSpecialization::define(3u)), "computeMain"));
    EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::WrongKind>(
                  harness.cache.get(CachedPipelineId{5}, wgsl_root,
                                    ShaderSpecializations{}.add_define("WGSL_SHARED", ShaderSpecialization::value(3u)),
                                    "computeMain")),
              nullptr);
    EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::UnsupportedConfiguration>(
                  harness.cache.get(CachedPipelineId{6}, wgsl_root,
                                    ShaderSpecializations{}.add_link("X", ShaderSpecialization::value(1u)),
                                    "computeMain")),
              nullptr);
    EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::UnsupportedConfiguration>(
                  harness.cache.get(CachedPipelineId{7}, wgsl_root,
                                    ShaderSpecializations{}.add_module("X", ShaderSpecialization::type("Y")),
                                    "computeMain")),
              nullptr);
    EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::UnsupportedConfiguration>(
                  harness.cache.get(CachedPipelineId{8}, wgsl_root,
                                    ShaderSpecializations{}.add_entry(wgsl_leaf_a, "e", "X",
                                                                      ShaderSpecialization::value(1u)),
                                    "computeMain")),
              nullptr);

    // 3. SPIR-V backend restrictions (rejects defines, links, module, entry for root).
    const auto spv_bytes = capture_valid_spirv();
    ASSERT_FALSE(spv_bytes.empty());
    const auto spv_id = make_id(0x45);
    harness.cache.set_shader(spv_id, Shader::from_spirv(spv_bytes, "backends/kernel.spv"));
    EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::UnsupportedConfiguration>(
                  harness.cache.get(CachedPipelineId{9}, spv_id,
                                    ShaderSpecializations{}.add_define("ANY", ShaderSpecialization::define(1)),
                                    "computeMain")),
              nullptr);
    EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::UnsupportedConfiguration>(
                  harness.cache.get(CachedPipelineId{10}, spv_id,
                                    ShaderSpecializations{}.add_link("ANY", ShaderSpecialization::value(1)),
                                    "computeMain")),
              nullptr);
    EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::UnsupportedConfiguration>(
                  harness.cache.get(CachedPipelineId{11}, spv_id,
                                    ShaderSpecializations{}.add_module("ANY", ShaderSpecialization::type("Y")),
                                    "computeMain")),
              nullptr);
    EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::UnsupportedConfiguration>(
                  harness.cache.get(CachedPipelineId{12}, spv_id,
                                    ShaderSpecializations{}.add_entry("computeMain", "N", ShaderSpecialization::value(1)),
                                    "computeMain")),
              nullptr);

    // 4. Raw .slang-module (SlangIr with empty baked_defines) compiles cleanly with empty defines,
    //    and rejects non-empty defines with UnsupportedConfiguration.
    const auto raw_ir = compile_ir_bytes(
        "module raw_dep;\npublic uint irVal() { return 5u; }\n", "raw_dep", "backends/raw_dep.slang-module");
    ASSERT_FALSE(raw_ir.empty());
    const auto raw_dep_id  = make_id(0x46);
    const auto raw_root_id = make_id(0x47);
    auto raw_dep           = Shader::from_slang_ir(raw_ir, "backends/raw_dep.slang-module");
    raw_dep.import_path    = ShaderImport::custom("raw_dep");
    harness.cache.set_shader(raw_dep_id, std::move(raw_dep));
    harness.cache.set_shader(raw_root_id, Shader::from_slang(R"slang(
import raw_dep;
RWStructuredBuffer<uint> outBuf;
[shader("compute")] [numthreads(1, 1, 1)]
void computeMain() { outBuf[0] = irVal(); }
)slang",
                                                             "backends/raw_root.slang"));
    EXPECT_TRUE(harness.cache.get(CachedPipelineId{13}, raw_root_id, {}, "computeMain"));
    EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::UnsupportedConfiguration>(
                  harness.cache.get(CachedPipelineId{14}, raw_root_id,
                                    ShaderSpecializations{}.add_define("EXTRA_DEF", ShaderSpecialization::define(1)),
                                    "computeMain")),
              nullptr);
}

TEST(ShaderSpecializationRenderPipeline, SharedStageSpecsAndGlobalDefinesInPipelineServer) {
    auto app = App::create();
    app.add_events<epix::window::WindowClosed>();
    app.add_plugins(epix::time::TimePlugin{}, AssetPlugin{}, epix::image::ImagePlugin{}, epix::mesh::MeshPlugin{});
    try {
        app.add_plugins(RenderPlugin{.synchronous_pipeline_compilation = true});
    } catch (const std::runtime_error& e) {
        if (std::string_view(e.what()) != "Failed to request WebGPU adapter") throw;
        GTEST_SKIP() << e.what();
    }

    auto& shaders    = app.resource_mut<Assets<Shader>>();
    auto& render_app = app.sub_app_mut(Render);
    const auto& server = render_app.world().resource<PipelineServer>();

    const auto wait_compute = [&](CachedComputePipelineId id) -> std::expected<ComputePipeline, std::string> {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        do {
            app.update();
            render_app.extract(app);
            render_app.update();
            const auto res = server.get_compute_pipeline(id);
            if (res) return res->get();
            if (!std::holds_alternative<GetPipelineNotReady>(res.error())) {
                if (const auto* err = std::get_if<PipelineServerError>(&res.error())) {
                    if (const auto* sc = std::get_if<ShaderCacheError>(err)) return std::unexpected(sc->message());
                }
                return std::unexpected("compute pipeline failed");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < deadline);
        return std::unexpected("timeout");
    };

    const auto wait_render = [&](CachedRenderPipelineId id) -> std::expected<RenderPipeline, std::string> {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);
        do {
            app.update();
            render_app.extract(app);
            render_app.update();
            const auto res = server.get_render_pipeline(id);
            if (res) return res->get();
            if (!std::holds_alternative<GetPipelineNotReady>(res.error())) {
                if (const auto* err = std::get_if<PipelineServerError>(&res.error())) {
                    if (const auto* sc = std::get_if<ShaderCacheError>(err)) return std::unexpected(sc->message());
                }
                return std::unexpected("render pipeline failed");
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < deadline);
        return std::unexpected("timeout");
    };

    // 1. WGSL and Slang receive global AVAILABLE_STORAGE_BUFFER_BINDINGS unless asset default overrides it.
    const auto wgsl_global = shaders.emplace(Shader::from_wgsl(R"wgsl(
#ifndef AVAILABLE_STORAGE_BUFFER_BINDINGS
#error missing_wgsl_global_define
#endif
#if AVAILABLE_STORAGE_BUFFER_BINDINGS < 1
#error unexpected_zero_storage_limit
#endif
@compute @workgroup_size(1) fn main() {}
)wgsl",
                                                               "render_pipe/global.wgsl"));

    auto wgsl_override_asset = Shader::from_wgsl_with_spec(
        R"wgsl(
#if AVAILABLE_STORAGE_BUFFER_BINDINGS != 2
#error asset_default_must_win_over_global_wgsl_define
#endif
@compute @workgroup_size(1) fn main() {}
)wgsl",
        "render_pipe/override.wgsl",
        ShaderSpecializations{}.add_define("AVAILABLE_STORAGE_BUFFER_BINDINGS", ShaderSpecialization::define(2u)));
    const auto wgsl_override = shaders.emplace(std::move(wgsl_override_asset));

    const auto slang_global = shaders.emplace(Shader::from_slang(R"slang(
#ifndef AVAILABLE_STORAGE_BUFFER_BINDINGS
#error missing_slang_global_define
#endif
#if AVAILABLE_STORAGE_BUFFER_BINDINGS < 1
#error unexpected_zero_slang_storage_limit
#endif
[shader("compute")] [numthreads(1, 1, 1)]
void main() {}
)slang",
                                                                 "render_pipe/global.slang"));

    auto slang_override_asset = Shader::from_slang_with_spec(
        R"slang(
#if AVAILABLE_STORAGE_BUFFER_BINDINGS != 3
#error asset_default_must_win_over_global_slang_define
#endif
[shader("compute")] [numthreads(1, 1, 1)]
void main() {}
)slang",
        "render_pipe/override.slang",
        ShaderSpecializations{}.add_define("AVAILABLE_STORAGE_BUFFER_BINDINGS", ShaderSpecialization::define(3u)));
    const auto slang_override = shaders.emplace(std::move(slang_override_asset));

    const auto p_global = server.queue_compute_pipeline(
        ComputePipelineDescriptor{.label = "wgsl global define"}
            .set_shader(wgsl_global)
            .set_entry_point("main"));
    const auto p_override = server.queue_compute_pipeline(
        ComputePipelineDescriptor{.label = "wgsl override define", .shader = wgsl_override,
                                  .entry_point = std::string("main")});
    const auto p_slang_global = server.queue_compute_pipeline(
        ComputePipelineDescriptor{.label = "slang global define", .shader = slang_global,
                                  .entry_point = std::string("main")});
    const auto p_slang_override = server.queue_compute_pipeline(
        ComputePipelineDescriptor{.label = "slang override define", .shader = slang_override,
                                  .entry_point = std::string("main")});
    EXPECT_TRUE(wait_compute(p_global)) << wait_compute(p_global).error();
    EXPECT_TRUE(wait_compute(p_override)) << wait_compute(p_override).error();
    EXPECT_TRUE(wait_compute(p_slang_global)) << wait_compute(p_slang_global).error();
    EXPECT_TRUE(wait_compute(p_slang_override)) << wait_compute(p_slang_override).error();

    // 2. SPIR-V and SlangIr shaders through PipelineServer must NOT get AVAILABLE_STORAGE_BUFFER_BINDINGS injected!
    const auto spv_bytes = capture_valid_spirv();
    ASSERT_FALSE(spv_bytes.empty());
    const auto spv_handle = shaders.emplace(Shader::from_spirv(spv_bytes, "render_pipe/compute.spv"));
    const auto p_spv      = server.queue_compute_pipeline(ComputePipelineDescriptor{
        .label       = "spirv no global define",
        .shader      = spv_handle,
        .entry_point = std::string("computeMain"),
    });
    const auto spv_res = wait_compute(p_spv);
    EXPECT_TRUE(spv_res.has_value()) << (spv_res ? "" : spv_res.error());

    const auto ir_bytes = compile_ir_bytes(
        "module pipe_ir_dep;\npublic uint irVal() { return 9u; }\n", "pipe_ir_dep",
        "render_pipe/ir_dep.slang-module");
    ASSERT_FALSE(ir_bytes.empty());
    auto ir_dep_shader        = Shader::from_slang_ir(ir_bytes, "render_pipe/ir_dep.slang-module");
    ir_dep_shader.import_path = ShaderImport::custom("pipe_ir_dep");
    const auto ir_dep_handle  = shaders.emplace(std::move(ir_dep_shader));
    const auto ir_root_handle = shaders.emplace(Shader::from_slang(R"slang(
import pipe_ir_dep;
[[vk::binding(0, 0)]] RWStructuredBuffer<uint> outBuf;
[shader("compute")] [numthreads(1, 1, 1)]
void main() { outBuf[0] = irVal(); }
)slang",
                                                                   "render_pipe/ir_root.slang"));
    const auto p_ir = server.queue_compute_pipeline(ComputePipelineDescriptor{
        .label       = "slang_ir no global define",
        .shader      = ir_root_handle,
        .entry_point = std::string("main"),
    });
    const auto ir_res = wait_compute(p_ir);
    EXPECT_TRUE(ir_res.has_value()) << (ir_res ? "" : ir_res.error());

    // 3. RenderPipelineDescriptor with VertexState + FragmentState sharing ONE ShaderSpecializations!
    const auto gfx_shader = shaders.emplace(Shader::from_slang(R"slang(
interface IColorOp { float4 tint(float4 base); }
struct RedShift : IColorOp { float4 tint(float4 base) { return float4(base.r * 0.5, base.g, base.b, base.a); } };
type_param StageOp : IColorOp;
extern static const float kAlpha;

struct VsOut { float4 pos : SV_Position; };

[shader("vertex")]
VsOut vsMain<let Mode : uint>(uint vid : SV_VulkanVertexID) {
    VsOut o;
    float s = float(Mode);
    o.pos = float4(vid == 1u ? s : -s, vid == 2u ? s : -s, 0.0, 1.0);
    return o;
}

[shader("fragment")]
float4 fsMain<let FsScale : uint>() : SV_Target0 {
    StageOp op;
    return op.tint(float4(1.0, float(FsScale) * 0.25, 0.0, kAlpha));
}
)slang",
                                                               "render_pipe/gfx.slang"));

    ShaderSpecializations shared_gfx_spec;
    shared_gfx_spec.add_module("StageOp", ShaderSpecialization::type("RedShift"))
        .add_link("kAlpha", ShaderSpecialization::value("1.0f"))
        .add_entry("vsMain", "Mode", ShaderSpecialization::value(1u))
        .add_entry("fsMain", "FsScale", ShaderSpecialization::value(2u));

    const auto rp_id = server.queue_render_pipeline(RenderPipelineDescriptor{
        .label = "shared gfx spec",
        .vertex = VertexState{}
                      .set_shader(gfx_shader)
                      .set_specialization(ShaderSpecializations{}.add_entry("vsMain", "Mode", ShaderSpecialization::value(99u)))
                      .set_specialization(shared_gfx_spec)
                      .set_entry_point("vsMain"),
        .primitive = wgpu::PrimitiveState{}.setTopology(wgpu::PrimitiveTopology::eTriangleList),
        .fragment = FragmentState{}
                        .set_shader(gfx_shader)
                        .set_specialization(ShaderSpecializations{}
                                                .add_module("StageOp", ShaderSpecialization::type("RedShift"))
                                                .add_link("kAlpha", ShaderSpecialization::value("0.5f")))
                        .add_specialization(ShaderSpecializations{}
                                                .add_link("kAlpha", ShaderSpecialization::value("1.0f"))
                                                .add_entry("vsMain", "Mode", ShaderSpecialization::value(1u)))
                        .set_specialization([](ShaderSpecializations& spec) {
                            spec.add_entry("fsMain", "FsScale", ShaderSpecialization::value(2u));
                        })
                        .set_entry_point("fsMain")
                        .add_target(wgpu::ColorTargetState{}.setFormat(wgpu::TextureFormat::eRGBA8Unorm)),
    });
    // Queueing again with different specialization yields a distinct pipeline id.
    ShaderSpecializations alt_gfx_spec = shared_gfx_spec;
    alt_gfx_spec.entry("fsMain")["FsScale"] = ShaderSpecialization::value(4u);
    const RenderPipelineDescriptor desc_a{
        .label     = "shared gfx spec",
        .vertex    = VertexState{.shader = gfx_shader, .specialization = shared_gfx_spec,
                                 .entry_point = std::string("vsMain")},
        .primitive = wgpu::PrimitiveState{}.setTopology(wgpu::PrimitiveTopology::eTriangleList),
        .fragment  = FragmentState{
            .shader         = gfx_shader,
            .specialization = shared_gfx_spec,
            .entry_point    = std::string("fsMain"),
            .targets        = {wgpu::ColorTargetState{}.setFormat(wgpu::TextureFormat::eRGBA8Unorm)},
        },
    };
    const RenderPipelineDescriptor desc_b{
        .label     = "shared gfx spec",
        .vertex    = VertexState{.shader = gfx_shader, .specialization = shared_gfx_spec,
                                 .entry_point = std::string("vsMain")},
        .primitive = wgpu::PrimitiveState{}.setTopology(wgpu::PrimitiveTopology::eTriangleList),
        .fragment  = FragmentState{
            .shader         = gfx_shader,
            .specialization = alt_gfx_spec,
            .entry_point    = std::string("fsMain"),
            .targets        = {wgpu::ColorTargetState{}.setFormat(wgpu::TextureFormat::eRGBA8Unorm)},
        },
    };
    EXPECT_EQ(desc_a, desc_a);
    EXPECT_NE(desc_a, desc_b);

    VertexState lvalue_vs = VertexState{.shader = gfx_shader}.set_entry_point("vsMain");
    lvalue_vs.set_specialization(ShaderSpecializations{}.add_module("StageOp", ShaderSpecialization::type("RedShift")))
        .add_specialization(ShaderSpecializations{}.add_link("kAlpha", ShaderSpecialization::value("1.0f")))
        .set_specialization([](ShaderSpecializations& spec) {
            spec.add_entry("vsMain", "Mode", ShaderSpecialization::value(1u))
                .add_entry("fsMain", "FsScale", ShaderSpecialization::value(4u));
        });
    const auto rp_alt = server.queue_render_pipeline(RenderPipelineDescriptor{
        .label     = "shared gfx spec alt",
        .vertex    = std::move(lvalue_vs),
        .primitive = wgpu::PrimitiveState{}.setTopology(wgpu::PrimitiveTopology::eTriangleList),
        .fragment  = FragmentState{
            .shader         = gfx_shader,
            .specialization = alt_gfx_spec,
            .entry_point    = std::string("fsMain"),
            .targets        = {wgpu::ColorTargetState{}.setFormat(wgpu::TextureFormat::eRGBA8Unorm)},
        },
    });
    EXPECT_NE(rp_id, rp_alt);
    const auto rp_ok     = wait_render(rp_id);
    const auto rp_alt_ok = wait_render(rp_alt);
    EXPECT_TRUE(rp_ok.has_value()) << (rp_ok ? "" : rp_ok.error());
    EXPECT_TRUE(rp_alt_ok.has_value()) << (rp_alt_ok ? "" : rp_alt_ok.error());

    // Exercise ComputePipelineDescriptor chainable specialization overloads as well.
    ComputePipelineDescriptor comp_builder;
    comp_builder.set_label("chained compute spec")
        .set_shader(gfx_shader)
        .set_entry_point("vsMain")
        .set_specialization(ShaderSpecializations{}.add_module("StageOp", ShaderSpecialization::type("RedShift")))
        .add_specialization(ShaderSpecializations{}.add_link("kAlpha", ShaderSpecialization::value("1.0f")))
        .set_specialization([](ShaderSpecializations& spec) {
            spec.add_entry("vsMain", "Mode", ShaderSpecialization::value(1u));
        });
    EXPECT_EQ(comp_builder.specialization, ShaderSpecializations{}
                                               .add_module("StageOp", ShaderSpecialization::type("RedShift"))
                                               .add_link("kAlpha", ShaderSpecialization::value("1.0f"))
                                               .add_entry("vsMain", "Mode", ShaderSpecialization::value(1u)));

    const auto p_err = server.queue_compute_pipeline(
        ComputePipelineDescriptor{.label = "invalid spv define", .shader = spv_handle, .entry_point = std::string("computeMain")}
            .set_specialization(ShaderSpecializations{}.add_define("STALE", ShaderSpecialization::define(0)))
            .set_specialization([](ShaderSpecializations& spec) { spec = ShaderSpecializations{}; })
            .add_specialization(ShaderSpecializations{}.add_define("BAD", ShaderSpecialization::define(1))));
    const auto err_res = wait_compute(p_err);
    EXPECT_FALSE(err_res.has_value());
}

TEST(ShaderSpecializationDiagnostics, CoversRemainingCompilerAndValidationPaths) {
    MockCacheHarness harness;

    // 1. Circular imports in Slang and WGSL.
    const auto sc_a = make_id(0x60);
    const auto sc_b = make_id(0x61);
    harness.cache.set_shader(sc_a, Shader::from_slang("module circ.a;\nimport circ.b;\n[shader(\"compute\")][numthreads(1,1,1)]void main(){}\n", "circ/a.slang"));
    harness.cache.set_shader(sc_b, Shader::from_slang("module circ.b;\nimport circ.a;\npublic int f(){return 1;}\n", "circ/b.slang"));
    const auto slang_circ = harness.cache.get(CachedPipelineId{1}, sc_a, {}, "main");
    ASSERT_FALSE(slang_circ);
    EXPECT_TRUE(std::holds_alternative<ShaderCacheError::SlangCompileError>(slang_circ.error().data));

    const auto wc_a = make_id(0x62);
    const auto wc_b = make_id(0x63);
    auto wa = Shader::from_wgsl("#import wcirc::b\n@compute @workgroup_size(1) fn main() {}\n", "wcirc/a.wgsl");
    wa.import_path = ShaderImport::custom("wcirc/a");
    auto wb = Shader::from_wgsl("#import wcirc::a\nfn f() {}\n", "wcirc/b.wgsl");
    wb.import_path = ShaderImport::custom("wcirc/b");
    harness.cache.set_shader(wc_a, std::move(wa));
    harness.cache.set_shader(wc_b, std::move(wb));
    const auto wgsl_circ = harness.cache.get(CachedPipelineId{2}, wc_a, {}, "main");
    ASSERT_FALSE(wgsl_circ);
    EXPECT_TRUE(std::holds_alternative<ShaderCacheError::ProcessShaderError>(wgsl_circ.error().data));

    // 2. Non-Define in asset defines on Slang root and Slang child; WGSL asset & SPIR-V asset defaults + cache hit.
    const auto s_bad_root_id = make_id(0x64);
    auto s_bad_root = Shader::from_slang("[shader(\"compute\")][numthreads(1,1,1)]void main(){}\n", "bad_def/root.slang");
    s_bad_root.specialization.add_define("X", ShaderSpecialization::type("Foo"));
    harness.cache.set_shader(s_bad_root_id, std::move(s_bad_root));
    EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::WrongKind>(
                  harness.cache.get(CachedPipelineId{3}, s_bad_root_id, {}, "main")),
              nullptr);

    const auto s_bad_dep_id  = make_id(0x65);
    const auto s_good_root_id = make_id(0x66);
    auto s_bad_dep = Shader::from_slang("module bad_def.dep;\npublic int f(){return 1;}\n", "bad_def/dep.slang");
    s_bad_dep.specialization.add_define("Y", ShaderSpecialization::value(1u));
    harness.cache.set_shader(s_bad_dep_id, std::move(s_bad_dep));
    harness.cache.set_shader(s_good_root_id, Shader::from_slang("import bad_def.dep;\n[shader(\"compute\")][numthreads(1,1,1)]void main(){}\n", "bad_def/parent.slang"));
    EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::WrongKind>(
                  harness.cache.get(CachedPipelineId{4}, s_good_root_id, {}, "main")),
              nullptr);

    const auto wgsl_bad_asset_id = make_id(0x67);
    auto w_bad = Shader::from_wgsl("@compute @workgroup_size(1) fn main() {}\n", "bad_def/w.wgsl");
    w_bad.specialization.add_link("K", ShaderSpecialization::value(1u));
    harness.cache.set_shader(wgsl_bad_asset_id, std::move(w_bad));
    EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::UnsupportedConfiguration>(
                  harness.cache.get(CachedPipelineId{5}, wgsl_bad_asset_id, {}, "main")),
              nullptr);
    const auto wgsl_single_id = make_id(0x6f);
    harness.cache.set_shader(wgsl_single_id,
                             Shader::from_wgsl("@compute @workgroup_size(1) fn main() {}\n", "bad_def/single.wgsl"));
    EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::InvalidEntryContext>(
                  harness.cache.get(CachedPipelineId{6}, wgsl_single_id,
                                    ShaderSpecializations{}.add_entry("K", ShaderSpecialization::value(1u)), "")),
              nullptr);

    const auto spv_bytes = capture_valid_spirv();
    ASSERT_FALSE(spv_bytes.empty());
    const auto spv_bad_id = make_id(0x68);
    auto spv_bad = Shader::from_spirv(spv_bytes, "bad_def/bad.spv");
    spv_bad.specialization.add_define("D", ShaderSpecialization::define(1));
    harness.cache.set_shader(spv_bad_id, std::move(spv_bad));
    EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::UnsupportedConfiguration>(
                  harness.cache.get(CachedPipelineId{7}, spv_bad_id, {}, "computeMain")),
              nullptr);

    const auto spv_good_id = make_id(0x69);
    harness.cache.set_shader(spv_good_id, Shader::from_spirv(spv_bytes, "bad_def/good.spv"));
    const int loads_before = harness.loads;
    ASSERT_TRUE(harness.cache.get(CachedPipelineId{8}, spv_good_id, {}, "computeMain"));
    ASSERT_TRUE(harness.cache.get(CachedPipelineId{9}, spv_good_id, {}, "computeMain"));
    EXPECT_EQ(harness.loads, loads_before + 1);

    // 3. Unknown entry, entry sibling conflict, Slang specialization/link diagnostics, and scalar link decl kinds.
    const auto spec_root_id = make_id(0x6a);
    const auto sib_a_id     = make_id(0x6b);
    const auto sib_b_id     = make_id(0x6c);
    auto sib_a = Shader::from_slang(R"slang(
module spec_edge.a;
public uint a_fn() { return 1u; }
)slang",
                                    "spec_edge/a.slang");
    sib_a.specialization.add_entry(spec_root_id, "main", "Count", ShaderSpecialization::value(2u));
    auto sib_b = Shader::from_slang(R"slang(
module spec_edge.b;
public uint b_fn() { return 2u; }
)slang",
                                    "spec_edge/b.slang");
    sib_b.specialization.add_entry(spec_root_id, "main", "Count", ShaderSpecialization::value(4u));
    harness.cache.set_shader(sib_a_id, std::move(sib_a));
    harness.cache.set_shader(sib_b_id, std::move(sib_b));

    harness.cache.set_shader(spec_root_id, Shader::from_slang(R"slang(
import spec_edge.a;
import spec_edge.b;
interface ISlot { uint v(); }
struct GoodSlot : ISlot { uint v() { return 1u; } };
struct NotImpl { uint x; };
export struct ExportedImpl : GoodSlot { };
type_param ModSlot : ISlot;
extern static const bool kBool = true;
extern static const int16_t kI16 = 1;
extern static const uint16_t kU16 = 1u;
extern static const int64_t kI64 = 1;
extern static const uint64_t kU64 = 1u;
extern static const half kHalf = 1.0h;
extern static const double kDbl = 1.0;
extern static const uint kRequired;
RWStructuredBuffer<uint> outBuf;
[shader("compute")] [numthreads(1, 1, 1)]
void main<let Count : uint>() {
    ModSlot s;
    outBuf[0] = s.v() + Count + kRequired + (kBool ? 1u : 0u);
}
)slang",
                                                              "spec_edge/root.slang"));

    // Sibling entry conflict -> ConflictingDefaults on EntryAt!
    const auto entry_conflict = harness.cache.get(
        CachedPipelineId{10}, spec_root_id,
        ShaderSpecializations{}
            .add_module("ModSlot", ShaderSpecialization::type("GoodSlot"))
            .add_link("kRequired", ShaderSpecialization::value(1u)),
        "main");
    EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::ConflictingDefaults>(entry_conflict),
              nullptr)
        << (entry_conflict ? "ok" : entry_conflict.error().message());

    // Unknown entry name!
    EXPECT_FALSE(harness.cache.get(CachedPipelineId{11}, spec_root_id, {}, "doesNotExist"));

    // Unknown module type, non-conforming module type, invalid entry value, and invalid link expr -> SlangCompileError.
    const auto base_ok = ShaderSpecializations{}
                             .add_module("ModSlot", ShaderSpecialization::type("GoodSlot"))
                             .add_entry("main", "Count", ShaderSpecialization::value(1u))
                             .add_link("kRequired", ShaderSpecialization::value(1u));
    {
        auto s = base_ok;
        s.module()["ModSlot"] = ShaderSpecialization::type("NoSuchStruct");
        EXPECT_FALSE(harness.cache.get(CachedPipelineId{13}, spec_root_id, s, "main"));
    }
    {
        auto s = base_ok;
        s.module()["ModSlot"] = ShaderSpecialization::type("NotImpl");
        EXPECT_FALSE(harness.cache.get(CachedPipelineId{14}, spec_root_id, s, "main"));
    }
    {
        auto s = base_ok;
        s.entry("main")["Count"] = ShaderSpecialization::value("not_valid_token");
        EXPECT_FALSE(harness.cache.get(CachedPipelineId{15}, spec_root_id, s, "main"));
    }
    {
        auto s = base_ok;
        s.add_link("kRequired", ShaderSpecialization::value("@@@"));
        EXPECT_FALSE(harness.cache.get(CachedPipelineId{16}, spec_root_id, s, "main"));
    }
    // Scalar type conflict across non-public extern static const declarations in separate modules -> UnsupportedConfiguration!
    const auto dup_a_id        = make_id(0x6d);
    const auto dup_b_id        = make_id(0x6e);
    const auto dup_conflict_id = make_id(0x70);
    harness.cache.set_shader(dup_a_id, Shader::from_slang(R"slang(
module spec_edge.dup_a;
extern static const uint kTypeMismatch = 1u;
public uint fnA() { return kTypeMismatch; }
)slang",
                                                          "spec_edge/dup_a.slang"));
    harness.cache.set_shader(dup_b_id, Shader::from_slang(R"slang(
module spec_edge.dup_b;
extern static const float kTypeMismatch = 2.0f;
public float fnB() { return kTypeMismatch; }
)slang",
                                                          "spec_edge/dup_b.slang"));
    harness.cache.set_shader(dup_conflict_id, Shader::from_slang(R"slang(
import spec_edge.dup_a;
import spec_edge.dup_b;
RWStructuredBuffer<uint> outBuf;
[shader("compute")] [numthreads(1, 1, 1)]
void main() { outBuf[0] = fnA() + uint(fnB()); }
)slang",
                                                                 "spec_edge/dup_conflict.slang"));
    const auto dup_res = harness.cache.get(
        CachedPipelineId{17}, dup_conflict_id,
        ShaderSpecializations{}.add_link("kTypeMismatch", ShaderSpecialization::value(1u)), "main");
    EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::UnsupportedConfiguration>(dup_res),
              nullptr)
        << (dup_res ? "ok" : dup_res.error().message());
}

TEST(ShaderVariantKeyHash, SortsAndDeduplicatesStorageAndHashesDeterministically) {
    using Kind = ShaderSpecialization::Kind;
    const auto id_low  = make_id(0x01);
    const auto id_mid  = make_id(0x02);
    const auto id_high = make_id(0x03);

    VariantKey key_shuffled(
        {{"Z_DEF", "9"}, {"A_DEF", "1"}, {"Z_DEF", "2"}, {"M_DEF", "5"}},
        {
            {.owner = id_high, .args = {{Kind::Type, "ImplB"}}},
            {.owner = id_mid, .args = {}},
            {.owner = id_low, .args = {{Kind::Value, "1"}}},
            {.owner = id_high, .args = {{Kind::Type, "ImplC"}}},
        },
        {
            {.name = "vsMain", .args = {{Kind::Value, "1u"}}},
            {.name = "fsMain", .args = {{Kind::Value, "old"}}},
            {.name = "fsMain", .args = {{Kind::Value, "2u"}}},
        },
        {{"ns::zeta", "1.0"}, {"ns::alpha", "2.0"}, {"ns::zeta", "3.0"}});

    VariantKey key_canonical(
        {{"A_DEF", "1"}, {"M_DEF", "5"}, {"Z_DEF", "2"}},
        {
            {.owner = id_low, .args = {{Kind::Value, "1"}}},
            {.owner = id_high, .args = {{Kind::Type, "ImplC"}}},
        },
        {
            {.name = "fsMain", .args = {{Kind::Value, "2u"}}},
            {.name = "vsMain", .args = {{Kind::Value, "1u"}}},
        },
        {{"ns::alpha", "2.0"}, {"ns::zeta", "3.0"}});

    EXPECT_TRUE(std::is_sorted(key_shuffled.defines().begin(), key_shuffled.defines().end(),
                               [](const auto& a, const auto& b) { return a.first < b.first; }));
    EXPECT_TRUE(std::is_sorted(key_shuffled.modules().begin(), key_shuffled.modules().end(),
                               [](const auto& a, const auto& b) { return a.owner < b.owner; }));
    EXPECT_TRUE(std::is_sorted(key_shuffled.active_entries().begin(), key_shuffled.active_entries().end(),
                               [](const auto& a, const auto& b) { return a.name < b.name; }));
    EXPECT_TRUE(std::is_sorted(key_shuffled.links().begin(), key_shuffled.links().end(),
                               [](const auto& a, const auto& b) { return a.first < b.first; }));

    EXPECT_EQ(key_shuffled.defines().size(), 3u);
    EXPECT_EQ(key_shuffled.modules().size(), 2u);
    EXPECT_EQ(key_shuffled.active_entries().size(), 2u);
    EXPECT_EQ(key_shuffled.links().size(), 2u);
    EXPECT_EQ(key_shuffled, key_canonical);
    EXPECT_EQ(VariantHash{}(key_shuffled), VariantHash{}(key_canonical));

    VariantKey key_different(std::vector<VariantKey::NamedText>{{"A_DEF", "1"}});
    EXPECT_NE(key_shuffled, key_different);
    EXPECT_NE(VariantHash{}(key_shuffled), VariantHash{}(key_different));
}

TEST(ShaderCacheGlobalDefines, InvalidatesVariantsAndRejectsNonDefine) {
    MockCacheHarness harness;
    const auto wgsl_id  = make_id(0x80);
    const auto slang_id = make_id(0x81);
    const auto spv_id   = make_id(0x82);

    harness.cache.set_shader(wgsl_id, Shader::from_wgsl("@compute @workgroup_size(#GLOBAL_X) fn main() {}\n",
                                                        "global_defs/wgsl.wgsl"));
    harness.cache.set_shader(slang_id, Shader::from_slang(
                                           "[shader(\"compute\")] [numthreads(GLOBAL_X, 1, 1)]\nvoid main() {}\n",
                                           "global_defs/slang.slang"));
    harness.cache.set_shader(spv_id, Shader::from_spirv(capture_valid_spirv(), "global_defs/compute.spv"));

    harness.cache.set_global_defines({{"GLOBAL_X", ShaderSpecialization::define(2u)}});
    ASSERT_TRUE(harness.cache.global_defines().contains("GLOBAL_X"));
    ASSERT_TRUE(harness.cache.get(CachedPipelineId{1}, wgsl_id, {}, "main"));
    EXPECT_NE(harness.last_wgsl.find("workgroup_size(2u)"), std::string::npos);
    ASSERT_TRUE(harness.cache.get(CachedPipelineId{2}, slang_id, {}, "main"));
    ASSERT_TRUE(harness.cache.get(CachedPipelineId{3}, spv_id, {}, "computeMain"));
    const int loads_v1 = harness.loads;

    // Setting the identical global defines keeps cached variants warm.
    harness.cache.set_global_defines({{"GLOBAL_X", ShaderSpecialization::define(2u)}});
    ASSERT_TRUE(harness.cache.get(CachedPipelineId{1}, wgsl_id, {}, "main"));
    EXPECT_EQ(harness.loads, loads_v1);

    // Changing global defines invalidates cached WGSL & Slang variants.
    harness.cache.set_global_defines({{"GLOBAL_X", ShaderSpecialization::define(4u)}});
    ASSERT_TRUE(harness.cache.get(CachedPipelineId{1}, wgsl_id, {}, "main"));
    EXPECT_NE(harness.last_wgsl.find("workgroup_size(4u)"), std::string::npos);
    ASSERT_TRUE(harness.cache.get(CachedPipelineId{2}, slang_id, {}, "main"));
    EXPECT_EQ(harness.loads, loads_v1 + 2);

    // Non-Define value in global_defines_ is rejected on WGSL and Slang, while SPIR-V ignores global_defines_.
    harness.cache.set_global_defines({{"BAD_GLOBAL", ShaderSpecialization::type("Foo")}});
    EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::WrongKind>(
                  harness.cache.get(CachedPipelineId{1}, wgsl_id, {}, "main")),
              nullptr);
    EXPECT_NE(get_config_cause<ShaderCacheError::SpecializationConfigError::WrongKind>(
                  harness.cache.get(CachedPipelineId{2}, slang_id, {}, "main")),
              nullptr);
    EXPECT_TRUE(harness.cache.get(CachedPipelineId{3}, spv_id, {}, "computeMain"));
}

}  // namespace
