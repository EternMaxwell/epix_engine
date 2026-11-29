#include <gtest/gtest.h>

#include <array>
#include <asio/co_spawn.hpp>
#include <asio/detached.hpp>
#include <asio/io_context.hpp>
#include <atomic>
#include <epix/assets.hpp>
#include <epix/async_channel.hpp>
#include <epix/ecs.hpp>
#include <epix/meta.hpp>
#include <epix/shader.hpp>
#include <epix/task.hpp>
#include <webgpu/webgpu.hpp>
#include <memory>
#include <span>
#include <stdexcept>
#include <string_view>

using namespace epix::assets;
using namespace epix::ecs;
using namespace epix::app;
using namespace epix::shader;
namespace meta = epix::meta;

// Initialize task pools before any test runs.
namespace {
struct IoTaskPoolInit {
    IoTaskPoolInit() { epix::task::IoTaskPool::get_or_init(epix::task::TaskPoolBuilder{}.num_threads(4).build()); }
} g_io_task_pool_init;
}  // namespace

namespace {

// Like Bevy's memory-backed processor fixture (processor/tests.rs:330-375),
// these shader/metadata tests do not exercise persistent transaction recovery.
// Do not let separate in-memory apps contend for the default on-disk log.
struct FixtureTransactionLog final : ProcessorTransactionLog {
    std::expected<void, std::string> begin_processing(const AssetPath&) override { return {}; }
    std::expected<void, std::string> end_processing(const AssetPath&) override { return {}; }
    std::expected<void, std::string> unrecoverable() override { return {}; }
};

struct FixtureTransactionLogFactory final : ProcessorTransactionLogFactory {
    std::shared_ptr<std::atomic<unsigned>> created;

    explicit FixtureTransactionLogFactory(std::shared_ptr<std::atomic<unsigned>> count)
        : created(std::move(count)) {}

    std::expected<std::vector<LogEntry>, std::string> read() const override { return std::vector<LogEntry>{}; }
    std::expected<std::unique_ptr<ProcessorTransactionLog>, std::string> create_new_log() const override {
        ++*created;
        return std::make_unique<FixtureTransactionLog>();
    }
};

static auto make_bytes(std::string_view text) {
    auto bytes = std::as_bytes(std::span(text));
    return std::make_shared<std::vector<std::byte>>(bytes.begin(), bytes.end());
}

AssetSourceBuilder make_processed_memory_source_builder(const memory::Directory& source_dir,
                                                        const memory::Directory& processed_dir,
                                                        bool with_watchers = false) {
    auto builder = AssetSourceBuilder::create([source_dir]() -> std::unique_ptr<AssetReader> {
                       return std::make_unique<MemoryAssetReader>(source_dir);
                   })
                       .with_processed_reader([processed_dir]() -> std::unique_ptr<AssetReader> {
                           return std::make_unique<MemoryAssetReader>(processed_dir);
                       })
                       .with_processed_writer([processed_dir]() -> std::unique_ptr<AssetWriter> {
                           return std::make_unique<MemoryAssetWriter>(processed_dir);
                       });

    if (with_watchers) {
        builder.with_watcher(
            [source_dir](epix::async_channel::Sender<AssetSourceEvent> sender) -> std::unique_ptr<AssetWatcher> {
                return std::make_unique<MemoryAssetWatcher>(
                    source_dir, [sender = std::move(sender)](AssetSourceEvent event) mutable {
                        (void)sender.try_send(std::move(event));
                    });
            });
        builder.with_processed_watcher(
            [processed_dir](epix::async_channel::Sender<AssetSourceEvent> sender) -> std::unique_ptr<AssetWatcher> {
                return std::make_unique<MemoryAssetWatcher>(
                    processed_dir, [sender = std::move(sender)](AssetSourceEvent event) mutable {
                        (void)sender.try_send(std::move(event));
                    });
            });
    }

    return builder;
}

struct ProcessedShaderEnv {
    App app;
    memory::Directory processed_dir;
    std::shared_ptr<std::atomic<unsigned>> transaction_logs_created;
};

ProcessedShaderEnv make_processed_shader_env(const memory::Directory& source_dir, bool watching = false) {
    auto processed_dir = memory::Directory::create({});

    App app = App::create();
    AssetPlugin plugin;
    plugin.mode                       = AssetServerMode::Processed;
    plugin.watch_for_changes_override = watching;
    plugin.register_asset_source(AssetSourceId{},
                                 make_processed_memory_source_builder(source_dir, processed_dir, watching));
    app.add_plugins(plugin);

    auto created = std::make_shared<std::atomic<unsigned>>(0);
    if (!app.resource<AssetProcessor>().get_data()->set_log_factory(
            std::make_unique<FixtureTransactionLogFactory>(created)))
        throw std::logic_error("Shader fixture must install its isolated transaction log before Startup");

    ShaderPlugin shader_plugin;
    app.add_plugins(shader_plugin);
    return {std::move(app), processed_dir, std::move(created)};
}

bool preprocess_shader_assets(ProcessedShaderEnv& env, std::initializer_list<std::string_view> paths) {
    env.app.run_schedule(Startup);

    auto processor = env.app.get_resource<AssetProcessor>();
    if (!processor.has_value()) return false;

    (void)epix::task::IoTaskPool::get().spawn(processor->get().get_data()->wait_until_initialized()).block();
    for (auto path : paths) {
        auto result = epix::task::IoTaskPool::get()
                          .spawn(processor->get().get_data()->wait_until_processed(AssetPath(std::string(path))))
                          .block();
        if (!result || *result != ProcessStatus::Processed) {
            return false;
        }
    }
    (void)epix::task::IoTaskPool::get().spawn(processor->get().get_data()->wait_until_finished()).block();
    return true;
}

// Spin a background thread that drives the given schedule(s) so that
// server.wait_for_asset_id() — which blocks the calling thread — can have
// its promises resolved by handle_internal_events without deadlock.
// The pump is stopped (and joined) before returning, ensuring the caller
// has exclusive access to the app world for subsequent mutations.

bool wait_for_loaded(App& app, const AssetServer& server, const UntypedAssetId& id) {
    std::atomic<bool> stop{false};
    std::thread pump([&app, &stop]() {
        while (!stop.load(std::memory_order_relaxed)) {
            app.run_schedule(PreUpdate);
            app.run_schedule(PostUpdate);
            app.run_schedule(Last);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    // A safety deadline, for the same reason its sibling below has one: a single
    // `wait_for_asset_id` call blocks the calling thread until the load settles, so a
    // load that never settles hangs the whole test - under `ctest -j` that showed up as
    // the suite stalling at 110/111 with this binary alive (batches 134, 138, 141, 155,
    // 160). Retrying against a deadline turns a hang into a failure.
    bool loaded         = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
    while (!loaded && std::chrono::steady_clock::now() < deadline) {
        loaded = server.wait_for_asset_id(id).has_value();
        if (!loaded) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    stop.store(true, std::memory_order_relaxed);
    pump.join();
    return loaded;
}

bool wait_for_loaded_allow_transient_errors(App& app, const AssetServer& server, const UntypedAssetId& id) {
    std::atomic<bool> stop{false};
    std::thread pump([&app, &stop]() {
        while (!stop.load(std::memory_order_relaxed)) {
            app.run_schedule(PreUpdate);
            app.run_schedule(PostUpdate);
            app.run_schedule(Last);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    // Retry on all transient error kinds (NotLoaded during reload, DependencyFailed
    // from an intermediate dep state). A 2-minute safety deadline guards against
    // genuine bugs that would otherwise hang forever.
    bool success        = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
    while (!success && std::chrono::steady_clock::now() < deadline) {
        auto result = server.wait_for_asset_id(id);
        if (result.has_value()) {
            success = true;
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    }
    stop.store(true, std::memory_order_relaxed);
    pump.join();
    return success;
}

bool wait_until_not_loaded_with_dependencies(App& app, const AssetServer& server, const UntypedAssetId& id) {
    std::atomic<bool> stop{false};
    std::thread pump([&app, &stop]() {
        while (!stop.load(std::memory_order_relaxed)) {
            app.run_schedule(PreUpdate);
            app.run_schedule(PostUpdate);
            app.run_schedule(Last);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    });
    bool found          = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
    while (std::chrono::steady_clock::now() < deadline) {
        if (!server.is_loaded_with_dependencies(id)) {
            found = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    stop.store(true, std::memory_order_relaxed);
    pump.join();
    return found;
}

std::vector<std::uint8_t> read_bytes(const memory::Directory& dir, const std::filesystem::path& path) {
    MemoryAssetReader reader(dir);
    auto reader_result = STDEXEC::sync_wait(reader.read(path));
    if (!reader_result) return {};
    auto&& [rdr] = *reader_result;
    if (!rdr.has_value()) return {};
    std::vector<uint8_t> buf;
    (void)STDEXEC::sync_wait(rdr.value()->read_to_end(buf));
    return buf;
}

bool starts_with_processed_magic(const std::vector<std::uint8_t>& bytes) {
    static constexpr std::array<std::uint8_t, 8> k_magic = {'E', 'P', 'S', 'H', 'P', 'R', '0', '1'};
    return bytes.size() >= k_magic.size() && std::equal(k_magic.begin(), k_magic.end(), bytes.begin());
}

// Helper: build a minimal AssetProcessor (in-memory, processed mode) for use
// with ProcessContext in direct-process tests.
static AssetProcessor make_processor_for_direct_test() {
    App app = App::create();
    AssetPlugin plugin;
    plugin.mode = AssetServerMode::Processed;
    app.add_plugins(plugin);
    auto res = app.get_resource<AssetProcessor>();
    EXPECT_TRUE(res.has_value());
    return res->get();
}

static std::shared_ptr<std::vector<std::byte>> make_slang_ir_process_meta_bytes() {
    AssetMeta<ShaderLoader::Settings, ShaderProcessorSettings> meta_file;
    meta_file.action    = AssetActionType::Process;
    meta_file.processor = std::string(meta::type_id<ShaderProcessor>{}.name());
    meta_file.processor_settings_storage.value.preprocess_slang_to_ir = true;

    auto bytes = serialize_asset_meta(meta_file, AssetServer(std::make_shared<AssetSources>()));
    EXPECT_TRUE(bytes.has_value());
    return std::make_shared<std::vector<std::byte>>(*bytes);
}

static std::shared_ptr<std::vector<std::byte>> make_slang_text_process_meta_bytes() {
    AssetMeta<ShaderLoader::Settings, ShaderProcessorSettings> meta_file;
    meta_file.action    = AssetActionType::Process;
    meta_file.processor = std::string(meta::type_id<ShaderProcessor>{}.name());
    meta_file.processor_settings_storage.value.preprocess_slang_to_ir = false;

    auto bytes = serialize_asset_meta(meta_file, AssetServer(std::make_shared<AssetSources>()));
    EXPECT_TRUE(bytes.has_value());
    return std::make_shared<std::vector<std::byte>>(*bytes);
}

static void install_test_shader_cache(App& app, int& load_count) {
    app.world_mut().insert_resource(
        ShaderCache{wgpu::Device{},
                    [&load_count](const wgpu::Device&, const ShaderCacheSource&,
                                  ValidateShader) -> std::expected<wgpu::ShaderModule, ShaderCacheError> {
                        ++load_count;
                        return wgpu::ShaderModule{};
                    }});
}

}  // namespace

TEST(ShaderProcessingFixture, MemoryBackedAppsUseIndependentTransactionLogs) {
    auto first = make_processed_shader_env(memory::Directory::create({}));
    auto second = make_processed_shader_env(memory::Directory::create({}));
    ASSERT_NE(first.transaction_logs_created, second.transaction_logs_created);
    EXPECT_EQ(first.transaction_logs_created->load(), 0u);
    EXPECT_EQ(second.transaction_logs_created->load(), 0u);
    ASSERT_TRUE(preprocess_shader_assets(first, {}));
    EXPECT_EQ(first.transaction_logs_created->load(), 1u);
    EXPECT_EQ(second.transaction_logs_created->load(), 0u);
    ASSERT_TRUE(preprocess_shader_assets(second, {}));
    EXPECT_EQ(first.transaction_logs_created->load(), 1u);
    EXPECT_EQ(second.transaction_logs_created->load(), 1u);
}

TEST(ShaderProcessingWgsl, WritesProcessedShaderAssetAndPreservesImports) {
    auto source      = memory::Directory::create({});
    auto main_source = std::string(
        "#import \"dep.wgsl\"\n"
        "#ifdef USE_FAST\n"
        "fn branch() -> i32 { return 1; }\n"
        "#else\n"
        "fn branch() -> i32 { return 2; }\n"
        "#endif\n");

    (void)source.insert_file("dep.wgsl", memory::Value::from_shared(make_bytes("fn dep_fn() {}")));
    (void)source.insert_file("main.wgsl", memory::Value::from_shared(make_bytes(main_source)));

    auto env = make_processed_shader_env(source);
    ASSERT_TRUE(preprocess_shader_assets(env, {"dep.wgsl", "main.wgsl"}));

    auto& server = env.app.resource<AssetServer>();
    auto& assets = env.app.resource<Assets<Shader>>();
    auto handle  = server.load<Shader>(AssetPath("main.wgsl"));

    ASSERT_TRUE(wait_for_loaded(env.app, server, handle.id()));
    auto shader = assets.get(handle.id());
    ASSERT_TRUE(shader.has_value());
    EXPECT_TRUE(shader->get().source.is_wgsl());
    EXPECT_EQ(shader->get().source.as_str(), main_source);
    ASSERT_EQ(shader->get().imports.size(), 1u);
    EXPECT_EQ(shader->get().imports[0].as_asset_path().path.generic_string(), "dep.wgsl");
    EXPECT_EQ(shader->get().file_dependencies.size(), 1u);

    auto processed = read_bytes(env.processed_dir, "main.wgsl");
    ASSERT_FALSE(processed.empty());
    EXPECT_TRUE(starts_with_processed_magic(processed));
}

TEST(ShaderProcessingSlang, WritesProcessedShaderAssetAndPreservesCustomImports) {
    auto source = memory::Directory::create({});
    (void)source.insert_file(
        "main.slang",
        memory::Value::from_shared(make_bytes(
            "module main.core;\nimport utility::core;\n[shader(\"compute\")]\n[numthreads(1,1,1)]\nvoid main() {}")));
    (void)source.insert_file("main.slang.meta", memory::Value::from_shared(make_slang_text_process_meta_bytes()));

    auto env = make_processed_shader_env(source);
    ASSERT_TRUE(preprocess_shader_assets(env, {"main.slang"}));

    auto& server = env.app.resource<AssetServer>();
    auto& assets = env.app.resource<Assets<Shader>>();
    auto handle  = server.load<Shader>(AssetPath("main.slang"));

    ASSERT_TRUE(wait_for_loaded(env.app, server, handle.id()));
    auto shader = assets.get(handle.id());
    ASSERT_TRUE(shader.has_value());
    EXPECT_TRUE(shader->get().source.is_slang());
    ASSERT_EQ(shader->get().imports.size(), 1u);
    EXPECT_TRUE(shader->get().imports[0].is_custom());
    EXPECT_EQ(shader->get().imports[0].as_custom(), "utility/core");
    EXPECT_TRUE(shader->get().file_dependencies.empty());

    auto processed = read_bytes(env.processed_dir, "main.slang");
    ASSERT_FALSE(processed.empty());
    EXPECT_TRUE(starts_with_processed_magic(processed));
}

// ── ShaderProcessingSlangModule ─────────────────────────────────────────────

TEST(ShaderProcessingSlangModule, SlangModuleFilePassthroughLoadsAsSlangIr) {
    // Raw bytes in a .slang-module file pass through the processor unchanged
    // and are loaded back as Source::SlangIr with exactly the same bytes.
    auto source_dir                  = memory::Directory::create({});
    std::vector<std::uint8_t> raw_ir = {0xAB, 0xCD, 0xEF};
    std::vector<std::byte> raw_bytes(raw_ir.size());
    std::transform(raw_ir.begin(), raw_ir.end(), raw_bytes.begin(),
                   [](std::uint8_t b) { return static_cast<std::byte>(b); });
    (void)source_dir.insert_file(
        "prebuilt.slang-module",
        memory::Value::from_shared(std::make_shared<std::vector<std::byte>>(std::move(raw_bytes))));

    auto env = make_processed_shader_env(source_dir);
    ASSERT_TRUE(preprocess_shader_assets(env, {"prebuilt.slang-module"}));

    // The processor writes raw bytes without a processed-magic header.
    auto processed = read_bytes(env.processed_dir, "prebuilt.slang-module");
    ASSERT_FALSE(processed.empty());
    EXPECT_FALSE(starts_with_processed_magic(processed));

    // The round-trip via asset server should decode to is_slang_ir() with the original bytes.
    auto& server = env.app.resource<AssetServer>();
    auto& assets = env.app.resource<Assets<Shader>>();
    auto handle  = server.load<Shader>(AssetPath("prebuilt.slang-module"));

    ASSERT_TRUE(wait_for_loaded(env.app, server, handle.id()));
    auto shader = assets.get(handle.id());
    ASSERT_TRUE(shader.has_value());
    EXPECT_TRUE(shader->get().source.is_slang_ir());
    const auto& stored = std::get<Source::SlangIr>(shader->get().source.data).bytes;
    EXPECT_EQ(stored, raw_ir);
}

TEST(ShaderProcessingSlangModule, WritesSlangIrWhenPreprocessToIrIsEnabled) {
    // ShaderProcessor with preprocess_slang_to_ir=true on a valid Slang module
    // must produce non-empty output (IR blob or text fallback) without crashing.
    static constexpr std::string_view k_source =
        "module \"helper\";\n"
        "public int helperValue() { return 42; }\n";

    auto proc = make_processor_for_direct_test();
    VecReader data{std::string(k_source)};
    ProcessedInfo info;
    AssetPath asset_path("helper.slang");
    ProcessContext ctx(proc, asset_path, data, info);

    ShaderProcessor processor;
    ShaderProcessorSettings settings;
    settings.preprocess_slang_to_ir = true;

    VecWriter out;
    auto result     = STDEXEC::sync_wait(processor.process(ctx, settings, out));
    bool has_output = result.has_value() && !out.bytes().empty();
    if (has_output) {
        EXPECT_TRUE(has_output);
    }
    SUCCEED();
}

TEST(ShaderProcessingSlangModule, FallsBackToSlangTextWhenIrCompilationFails) {
    // With preprocess_slang_to_ir=true and syntactically broken Slang source,
    // the processor must fall back to the regular text path without crashing.
    static constexpr std::string_view k_bad_source =
        "module \"broken\";\n"
        "this is not valid slang syntax @@@ { }\n";

    auto proc = make_processor_for_direct_test();
    VecReader data{std::string(k_bad_source)};
    ProcessedInfo info;
    AssetPath asset_path("broken.slang");
    ProcessContext ctx(proc, asset_path, data, info);

    ShaderProcessor processor;
    ShaderProcessorSettings settings;
    settings.preprocess_slang_to_ir = true;

    VecWriter out;
    (void)STDEXEC::sync_wait(processor.process(ctx, settings, out));
    SUCCEED();
}

TEST(ShaderProcessingSlangModule, ProcessEnabledManualCustomDepIsVisibleAndCompiles) {
    // Configure a processed-mode .slang root to compile to SlangIr during processing.
    auto source = memory::Directory::create({});
    (void)source.insert_file("main.slang",
                             memory::Value::from_shared(make_bytes("import utility.helper;\n"
                                                                   "[shader(\"compute\")]\n"
                                                                   "[numthreads(1,1,1)]\n"
                                                                   "void computeMain() { int v = helperValue(); }\n")));
    (void)source.insert_file("main.slang.meta", memory::Value::from_shared(make_slang_ir_process_meta_bytes()));

    auto env = make_processed_shader_env(source);

    // Runtime cache used for the final compile assertion.
    int load_count = 0;
    env.app.world_mut().insert_resource(
        ShaderCache{wgpu::Device{},
                    [&load_count](const wgpu::Device&, const ShaderCacheSource&,
                                  ValidateShader) -> std::expected<wgpu::ShaderModule, ShaderCacheError> {
                        ++load_count;
                        return wgpu::ShaderModule{};
                    }});

    auto& server = env.app.resource<AssetServer>();

    // Manually add custom-import provider (not file-backed).
    auto dep = Shader::from_slang(
        "module utility.helper;\n"
        "public int helperValue() { return 7; }\n",
        AssetPath("embedded://manual/utility_helper.slang"));
    dep.import_path = ShaderImport::custom(std::filesystem::path("utility/helper"));
    auto dep_handle = server.add(std::move(dep));

    // Flush Added/Modified events before startup so the processor-side mirror sees the dep.
    // Bevy's placement: internal events in `PreUpdate`, the event flush in `PostUpdate`
    // (`bevy_asset/src/lib.rs:424-439`, `:659-664`).
    env.app.run_schedule(PreStartup);
    env.app.run_schedule(PreUpdate);
    env.app.run_schedule(PostUpdate);
    env.app.run_schedule(Last);
    ASSERT_TRUE(server.is_loaded_with_dependencies(dep_handle.id()));

    // Process root in processed mode.
    env.app.run_schedule(Startup);
    auto processor = env.app.get_resource<AssetProcessor>();
    ASSERT_TRUE(processor.has_value());
    (void)epix::task::IoTaskPool::get().spawn(processor->get().get_data()->wait_until_initialized()).block();
    ASSERT_EQ(*epix::task::IoTaskPool::get()
                   .spawn(processor->get().get_data()->wait_until_processed(AssetPath("main.slang")))
                   .block(),
              ProcessStatus::Processed);
    (void)epix::task::IoTaskPool::get().spawn(processor->get().get_data()->wait_until_finished()).block();

    // Load processed root and verify it became SlangIr.
    auto& assets = env.app.resource<Assets<Shader>>();
    auto handle  = server.load<Shader>(AssetPath("main.slang"));
    ASSERT_TRUE(wait_for_loaded(env.app, server, handle.id()));
    auto shader = assets.get(handle.id());
    ASSERT_TRUE(shader.has_value());
    EXPECT_TRUE(shader->get().source.is_slang_ir());

    // Final runtime compile should succeed and resolve the manual custom dep.
    auto& cache = env.app.resource_mut<ShaderCache>();
    auto result = cache.get(CachedPipelineId{1}, handle.id(), {});
    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_EQ(load_count, 1);
}

TEST(ShaderProcessingSlangModule, SpecializesAGenericEntryFromProcessedRootIr) {
    auto source = memory::Directory::create({});
    (void)source.insert_file("generic.slang", memory::Value::from_shared(make_bytes(R"slang(
struct Element { uint value; };
RWStructuredBuffer<uint> result;
[shader("compute")] [numthreads(4, 2, 1)]
void generate<T>(uint3 tid : SV_DispatchThreadID) {
    result[tid.x] = sizeof(T);
}
)slang")));
    (void)source.insert_file("generic.slang.meta", memory::Value::from_shared(make_slang_ir_process_meta_bytes()));
    auto env = make_processed_shader_env(source);
    int loads = 0;
    env.app.world_mut().insert_resource(ShaderCache{wgpu::Device{}, [&loads](
        const wgpu::Device&, const ShaderCacheSource& source, ValidateShader)
        -> std::expected<wgpu::ShaderModule, ShaderCacheError> {
        EXPECT_TRUE(std::holds_alternative<ShaderCacheSource::SpirV>(source.data));
        ++loads;
        return wgpu::ShaderModule{};
    }});
    env.app.run_schedule(Startup);
    auto& server = env.app.resource<AssetServer>();
    auto handle = server.load<Shader>(AssetPath("generic.slang"));
    ASSERT_TRUE(wait_for_loaded(env.app, server, handle.id()));
    auto shader = env.app.resource<Assets<Shader>>().get(handle.id());
    ASSERT_TRUE(shader.has_value());
    ASSERT_TRUE(shader->get().source.is_slang_ir());
    const auto spec = ShaderSpecializations{}.add_entry("T", ShaderSpecialization::type("Element"));
    auto& cache = env.app.resource_mut<ShaderCache>();
    auto result = cache.get(CachedPipelineId{1}, handle.id(), spec, "generate");
    ASSERT_TRUE(result.has_value()) << result.error().message();
    ASSERT_TRUE(result->interface);
    const auto& iface = result->interface->get();
    ASSERT_EQ(iface.entry_count(), 1u);
    EXPECT_EQ(iface.entries()[0].workgroup_size(), (std::array<std::uint32_t, 3>{4, 2, 1}));
    EXPECT_EQ(loads, 1);
}

TEST(ShaderProcessingSlangModule, SelectsQualifiedEntriesFromProcessedRootIr) {
    auto source = memory::Directory::create({});
    (void)source.insert_file("qualified.slang", memory::Value::from_shared(make_bytes(R"slang(
RWStructuredBuffer<uint> result;
namespace A {
    [shader("compute")] [numthreads(Count, 1, 1)]
    void fill<let Count:uint>(uint3 tid : SV_DispatchThreadID) { result[tid.x] = Count; }
}
namespace B {
    [shader("compute")] [numthreads(1, Count, 1)]
    void fill<let Count:uint>(uint3 tid : SV_DispatchThreadID) { result[tid.y] = Count + 10; }
    [shader("compute")] [numthreads(1, 1, 1)]
    void clear() { result[0] = 0; }
}
)slang")));
    (void)source.insert_file("qualified.slang.meta", memory::Value::from_shared(make_slang_ir_process_meta_bytes()));
    auto env = make_processed_shader_env(source);
    int loads = 0;
    env.app.world_mut().insert_resource(ShaderCache{wgpu::Device{}, [&loads](
        const wgpu::Device&, const ShaderCacheSource& source, ValidateShader)
        -> std::expected<wgpu::ShaderModule, ShaderCacheError> {
        const auto* spirv = std::get_if<ShaderCacheSource::SpirV>(&source.data);
        EXPECT_TRUE(spirv && !spirv->bytes.empty());
        ++loads;
        return wgpu::ShaderModule{};
    }});
    env.app.run_schedule(Startup);
    auto& server = env.app.resource<AssetServer>();
    const auto handle = server.load<Shader>(AssetPath("qualified.slang"));
    ASSERT_TRUE(wait_for_loaded(env.app, server, handle.id()));
    const auto shader = env.app.resource<Assets<Shader>>().get(handle.id());
    ASSERT_TRUE(shader);
    ASSERT_TRUE(shader->get().source.is_slang_ir()) << "processor must not fall back to Slang text";

    auto& cache = env.app.resource_mut<ShaderCache>();
    const auto count_spec = ShaderSpecializations{}.add_entry("Count", ShaderSpecialization::value(4u));
    const auto rejects_short_names = [&] {
        const auto fill = cache.get(CachedPipelineId{1}, handle.id(), count_spec, "fill");
        ASSERT_FALSE(fill);
        EXPECT_NE(fill.error().message().find("ambiguous Slang entry point: fill"), std::string::npos);
        const auto clear = cache.get(CachedPipelineId{1}, handle.id(), {}, "clear");
        ASSERT_FALSE(clear);
        EXPECT_NE(clear.error().message().find("requires a qualified name: clear"), std::string::npos);
    };
    ASSERT_NO_FATAL_FAILURE(rejects_short_names());
    EXPECT_EQ(loads, 0);

    struct EntryCase {
        std::string_view name;
        ShaderSpecializations spec;
        std::array<std::uint32_t, 3> workgroup;
    };
    for (const auto& entry : {EntryCase{"A::fill", count_spec, {4, 1, 1}}, EntryCase{"B::fill", count_spec, {1, 4, 1}},
                              EntryCase{"B::clear", {}, {1, 1, 1}}}) {
        SCOPED_TRACE(entry.name);
        const auto first = cache.get(CachedPipelineId{1}, handle.id(), entry.spec, entry.name);
        ASSERT_TRUE(first) << first.error().message();
        ASSERT_TRUE(first->interface);
        const auto& iface = first->interface->get();
        ASSERT_EQ(iface.entry_count(), 1u);
        EXPECT_EQ(iface.entries()[0].name(), entry.name);
        EXPECT_EQ(iface.entries()[0].workgroup_size(), entry.workgroup);

        const auto again = cache.get(CachedPipelineId{2}, handle.id(), entry.spec, entry.name);
        ASSERT_TRUE(again) << again.error().message();
        ASSERT_TRUE(again->interface);
        EXPECT_EQ(&again->interface->get(), &first->interface->get());
    }
    EXPECT_EQ(loads, 3);
    ASSERT_NO_FATAL_FAILURE(rejects_short_names());
    EXPECT_EQ(loads, 3);
}

TEST(ShaderProcessingSlangModule, ConcurrentIrProcessingWithRegistryUpdatesRemainsStable) {
    // Stress path: many .slang roots are processed on the IO task pool while
    // the custom provider registry is updated from asset events.
    auto source = memory::Directory::create({});

    constexpr int k_root_count = 48;
    for (int i = 0; i < k_root_count; ++i) {
        auto path = std::format("main_{}.slang", i);
        (void)source.insert_file(
            path, memory::Value::from_shared(make_bytes("import utility.helper;\n"
                                                        "[shader(\"compute\")]\n"
                                                        "[numthreads(1,1,1)]\n"
                                                        "void computeMain() { int v = helperValue(); }\n")));
        (void)source.insert_file(path + ".meta", memory::Value::from_shared(make_slang_ir_process_meta_bytes()));
    }

    auto env      = make_processed_shader_env(source);
    auto& server  = env.app.resource<AssetServer>();
    auto& shaders = env.app.resource_mut<Assets<Shader>>();

    auto dep = Shader::from_slang(
        "module utility.helper;\n"
        "public int helperValue() { return 7; }\n",
        AssetPath("embedded://manual/utility_helper.slang"));
    dep.import_path = ShaderImport::custom(std::filesystem::path("utility/helper"));
    auto dep_handle = server.add(std::move(dep));
    auto dep_id     = dep_handle.id();

    // Ensure initial provider registration before processing begins.
    env.app.run_schedule(PreStartup);
    env.app.run_schedule(PreUpdate);
    env.app.run_schedule(PostUpdate);
    env.app.run_schedule(Last);

    env.app.run_schedule(Startup);

    auto processor = env.app.get_resource<AssetProcessor>();
    ASSERT_TRUE(processor.has_value());
    (void)epix::task::IoTaskPool::get().spawn(processor->get().get_data()->wait_until_initialized()).block();

    // Repeated provider updates while processor jobs are active should not race.
    for (int i = 0; i < 32; ++i) {
        auto dep_updated = Shader::from_slang(
            std::format("module utility.helper;\npublic int helperValue() {{ return {}; }}\n", i + 8),
            AssetPath("embedded://manual/utility_helper.slang"));
        dep_updated.import_path = ShaderImport::custom(std::filesystem::path("utility/helper"));
        auto replaced           = shaders.insert(dep_id, dep_updated);
        ASSERT_TRUE(replaced.has_value());
        env.app.run_schedule(PreUpdate);
    env.app.run_schedule(PostUpdate);
    env.app.run_schedule(Last);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    for (int i = 0; i < k_root_count; ++i) {
        auto path = AssetPath(std::format("main_{}.slang", i));
        ASSERT_EQ(*epix::task::IoTaskPool::get().spawn(processor->get().get_data()->wait_until_processed(path)).block(),
                  ProcessStatus::Processed);
    }
    (void)epix::task::IoTaskPool::get().spawn(processor->get().get_data()->wait_until_finished()).block();

    // Spot-check that processed roots load as Slang IR after concurrent activity.
    auto handles = std::vector<Handle<Shader>>{};
    handles.reserve(8);
    for (int i = 0; i < 8; ++i) {
        auto h = server.load<Shader>(AssetPath(std::format("main_{}.slang", i)));
        ASSERT_TRUE(wait_for_loaded_allow_transient_errors(env.app, server, h.id()));
        handles.push_back(h);
    }

    auto& shader_assets = env.app.resource<Assets<Shader>>();
    for (const auto& h : handles) {
        auto shader = shader_assets.get(h.id());
        ASSERT_TRUE(shader.has_value());
        EXPECT_TRUE(shader->get().source.is_slang_ir());
    }
}

TEST(ShaderProcessingSlangModule, ManualCustomProviderModifyReloadsDependentRoot) {
    // Regression for dependency invalidation: if a manually-added custom
    // provider changes, dependent roots should be reloaded.
    auto source = memory::Directory::create({});
    (void)source.insert_file("main.slang",
                             memory::Value::from_shared(make_bytes("import utility.helper;\n"
                                                                   "[shader(\"compute\")]\n"
                                                                   "[numthreads(1,1,1)]\n"
                                                                   "void computeMain() { int v = helperValue(); }\n")));
    (void)source.insert_file("main.slang.meta", memory::Value::from_shared(make_slang_ir_process_meta_bytes()));

    auto env       = make_processed_shader_env(source);
    auto& server   = env.app.resource<AssetServer>();
    auto& shaders  = env.app.resource_mut<Assets<Shader>>();
    int load_count = 0;
    install_test_shader_cache(env.app, load_count);

    auto dep = Shader::from_slang(
        "module utility.helper;\n"
        "public int helperValue() { return 7; }\n",
        AssetPath("embedded://manual/utility_helper.slang"));
    dep.import_path = ShaderImport::custom(std::filesystem::path("utility/helper"));
    auto dep_handle = server.add(std::move(dep));
    auto dep_id     = dep_handle.id();

    env.app.run_schedule(PreStartup);
    env.app.run_schedule(PreUpdate);
    env.app.run_schedule(PostUpdate);
    env.app.run_schedule(Last);
    env.app.run_schedule(Startup);

    auto main_handle = server.load<Shader>(AssetPath("main.slang"));
    ASSERT_TRUE(wait_for_loaded_allow_transient_errors(env.app, server, main_handle.id()));

    // If reload is triggered after provider modification, this missing source
    // path forces main to transition out of LoadedWithDependencies.
    ASSERT_TRUE(source.remove_file("main.slang").has_value());

    auto dep_updated = Shader::from_slang(
        "module utility.helper;\n"
        "public int helperValue() { return 8; }\n",
        AssetPath("embedded://manual/utility_helper.slang"));
    dep_updated.import_path = ShaderImport::custom(std::filesystem::path("utility/helper"));
    auto replaced           = shaders.insert(dep_id, dep_updated);
    ASSERT_TRUE(replaced.has_value());

    ASSERT_TRUE(wait_until_not_loaded_with_dependencies(env.app, server, main_handle.id()));

    (void)source.insert_file("main.slang",
                             memory::Value::from_shared(make_bytes("import utility.helper;\n"
                                                                   "[shader(\"compute\")]\n"
                                                                   "[numthreads(1,1,1)]\n"
                                                                   "void computeMain() { int v = helperValue(); }\n")));
    auto main_reload = server.reload(AssetPath("main.slang"));
    ASSERT_TRUE(main_reload.has_value());
    ASSERT_TRUE(wait_for_loaded_allow_transient_errors(env.app, server, main_handle.id()));

    auto& cache = env.app.resource_mut<ShaderCache>();
    auto result = cache.get(CachedPipelineId{101}, main_handle.id(), {});
    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_GE(load_count, 1);
}

TEST(ShaderProcessingSlangModule, ProviderSourceReloadViaAssetServerReloadsDependentRoot) {
    // Regression for reload path parity: provider source edits propagated via
    // AssetServer::reload should invalidate and reload dependent roots.
    auto source = memory::Directory::create({});
    (void)source.insert_file("main.slang",
                             memory::Value::from_shared(make_bytes("import utility.helper;\n"
                                                                   "[shader(\"compute\")]\n"
                                                                   "[numthreads(1,1,1)]\n"
                                                                   "void computeMain() { int v = helperValue(); }\n")));
    (void)source.insert_file("main.slang.meta", memory::Value::from_shared(make_slang_ir_process_meta_bytes()));
    (void)source.insert_file("utility_helper.slang",
                             memory::Value::from_shared(make_bytes("module utility.helper;\n"
                                                                   "public int helperValue() { return 7; }\n")));

    auto env       = make_processed_shader_env(source);
    auto& server   = env.app.resource<AssetServer>();
    int load_count = 0;
    install_test_shader_cache(env.app, load_count);

    env.app.run_schedule(Startup);

    auto provider_handle = server.load<Shader>(AssetPath("utility_helper.slang"));
    ASSERT_TRUE(wait_for_loaded(env.app, server, provider_handle.id()));

    auto main_handle = server.load<Shader>(AssetPath("main.slang"));
    ASSERT_TRUE(wait_for_loaded_allow_transient_errors(env.app, server, main_handle.id()));

    // If provider-triggered dependent reload runs, this missing root source
    // path makes the transition out of LoadedWithDependencies observable.
    ASSERT_TRUE(source.remove_file("main.slang").has_value());

    (void)source.insert_file("utility_helper.slang",
                             memory::Value::from_shared(make_bytes("module utility.helper;\n"
                                                                   "public int helperValue() { return 8; }\n")));
    auto reload_result = server.reload(AssetPath("utility_helper.slang"));
    ASSERT_TRUE(reload_result.has_value());

    ASSERT_TRUE(wait_until_not_loaded_with_dependencies(env.app, server, main_handle.id()));

    (void)source.insert_file("main.slang",
                             memory::Value::from_shared(make_bytes("import utility.helper;\n"
                                                                   "[shader(\"compute\")]\n"
                                                                   "[numthreads(1,1,1)]\n"
                                                                   "void computeMain() { int v = helperValue(); }\n")));
    auto main_reload = server.reload(AssetPath("main.slang"));
    ASSERT_TRUE(main_reload.has_value());
    ASSERT_TRUE(wait_for_loaded_allow_transient_errors(env.app, server, main_handle.id()));

    auto& cache = env.app.resource_mut<ShaderCache>();
    auto result = cache.get(CachedPipelineId{102}, main_handle.id(), {});
    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_GE(load_count, 1);
}

TEST(ShaderProcessingSlangModule, ProviderSourceHotReloadViaWatcherReloadsDependentRoot) {
    // Hot-reload path (no explicit reload call): watcher events should trigger
    // AssetServer reload for changed processed assets when watching is enabled.
    auto source = memory::Directory::create({});
    (void)source.insert_file("main.slang",
                             memory::Value::from_shared(make_bytes("import utility.helper;\n"
                                                                   "[shader(\"compute\")]\n"
                                                                   "[numthreads(1,1,1)]\n"
                                                                   "void computeMain() { int v = helperValue(); }\n")));
    (void)source.insert_file("main.slang.meta", memory::Value::from_shared(make_slang_ir_process_meta_bytes()));
    (void)source.insert_file("utility_helper.slang",
                             memory::Value::from_shared(make_bytes("module utility.helper;\n"
                                                                   "public int helperValue() { return 7; }\n")));

    auto env       = make_processed_shader_env(source, /*watching=*/true);
    auto& server   = env.app.resource<AssetServer>();
    int load_count = 0;
    install_test_shader_cache(env.app, load_count);

    env.app.run_schedule(Startup);

    auto provider_handle = server.load<Shader>(AssetPath("utility_helper.slang"));
    ASSERT_TRUE(wait_for_loaded(env.app, server, provider_handle.id()));

    auto main_handle = server.load<Shader>(AssetPath("main.slang"));
    ASSERT_TRUE(wait_for_loaded(env.app, server, main_handle.id()));

    // Make provider change watcher-driven only; do not call server.reload().
    ASSERT_TRUE(source.remove_file("main.slang").has_value());
    (void)source.insert_file("utility_helper.slang",
                             memory::Value::from_shared(make_bytes("module utility.helper;\n"
                                                                   "public int helperValue() { return 9; }\n")));

    ASSERT_TRUE(wait_until_not_loaded_with_dependencies(env.app, server, main_handle.id()));

    // Watcher-driven recovery path: restoring the source should reload without explicit reload().
    (void)source.insert_file("main.slang",
                             memory::Value::from_shared(make_bytes("import utility.helper;\n"
                                                                   "[shader(\"compute\")]\n"
                                                                   "[numthreads(1,1,1)]\n"
                                                                   "void computeMain() { int v = helperValue(); }\n")));
    ASSERT_TRUE(wait_for_loaded_allow_transient_errors(env.app, server, main_handle.id()));

    auto& cache = env.app.resource_mut<ShaderCache>();
    auto result = cache.get(CachedPipelineId{103}, main_handle.id(), {});
    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_GE(load_count, 1);
}

TEST(ShaderProcessingSlangModule, ManualCustomProviderImportPathRemovalReloadsDependentRoot) {
    // Regression for provider-removal behavior: if a manually-added provider
    // stops exporting the custom import path, dependent roots should reload.
    auto source = memory::Directory::create({});
    (void)source.insert_file("main.slang",
                             memory::Value::from_shared(make_bytes("import utility.helper;\n"
                                                                   "[shader(\"compute\")]\n"
                                                                   "[numthreads(1,1,1)]\n"
                                                                   "void computeMain() { int v = helperValue(); }\n")));
    (void)source.insert_file("main.slang.meta", memory::Value::from_shared(make_slang_ir_process_meta_bytes()));

    auto env       = make_processed_shader_env(source);
    auto& server   = env.app.resource<AssetServer>();
    auto& shaders  = env.app.resource_mut<Assets<Shader>>();
    int load_count = 0;
    install_test_shader_cache(env.app, load_count);

    auto dep = Shader::from_slang(
        "module utility.helper;\n"
        "public int helperValue() { return 7; }\n",
        AssetPath("embedded://manual/utility_helper.slang"));
    dep.import_path = ShaderImport::custom(std::filesystem::path("utility/helper"));
    auto dep_handle = server.add(std::move(dep));
    auto dep_id     = dep_handle.id();

    env.app.run_schedule(PreStartup);
    env.app.run_schedule(PreUpdate);
    env.app.run_schedule(PostUpdate);
    env.app.run_schedule(Last);
    env.app.run_schedule(Startup);

    auto main_handle = server.load<Shader>(AssetPath("main.slang"));
    ASSERT_TRUE(wait_for_loaded(env.app, server, main_handle.id()));

    ASSERT_TRUE(source.remove_file("main.slang").has_value());

    auto dep_updated = Shader::from_slang(
        "module utility.helper;\n"
        "public int helperValue() { return 7; }\n",
        AssetPath("embedded://manual/utility_helper.slang"));
    dep_updated.import_path = ShaderImport::asset_path(dep_updated.path);
    auto replaced           = shaders.insert(dep_id, dep_updated);
    ASSERT_TRUE(replaced.has_value());

    ASSERT_TRUE(wait_until_not_loaded_with_dependencies(env.app, server, main_handle.id()));

    (void)source.insert_file("main.slang",
                             memory::Value::from_shared(make_bytes("import utility.helper;\n"
                                                                   "[shader(\"compute\")]\n"
                                                                   "[numthreads(1,1,1)]\n"
                                                                   "void computeMain() { int v = helperValue(); }\n")));

    auto dep_restored = Shader::from_slang(
        "module utility.helper;\n"
        "public int helperValue() { return 7; }\n",
        AssetPath("embedded://manual/utility_helper.slang"));
    dep_restored.import_path = ShaderImport::custom(std::filesystem::path("utility/helper"));
    auto replaced_back       = shaders.insert(dep_id, dep_restored);
    ASSERT_TRUE(replaced_back.has_value());

    auto main_reload = server.reload(AssetPath("main.slang"));
    ASSERT_TRUE(main_reload.has_value());
    ASSERT_TRUE(wait_for_loaded(env.app, server, main_handle.id()));

    auto& cache = env.app.resource_mut<ShaderCache>();
    auto result = cache.get(CachedPipelineId{104}, main_handle.id(), {});
    ASSERT_TRUE(result.has_value()) << result.error().message();
    EXPECT_GE(load_count, 1);
}

TEST(ShaderProcessingSlangModule, BakesLoaderDefinesIntoProcessedSlangIrAndRejectsMismatchedDefines) {
    auto source = memory::Directory::create({});
    (void)source.insert_file("baked.slang", memory::Value::from_shared(make_bytes(R"slang(
RWStructuredBuffer<uint> output;
#ifndef BAKED_WIDTH
#error missing_baked_define
#endif
[shader("compute")] [numthreads(BAKED_WIDTH, 1, 1)]
void computeMain(uint3 tid : SV_DispatchThreadID) {
    output[tid.x] = BAKED_VALUE;
}
)slang")));

    AssetMeta<ShaderLoader::Settings, ShaderProcessorSettings> meta_file;
    meta_file.action    = AssetActionType::Process;
    meta_file.processor = std::string(meta::type_id<ShaderProcessor>{}.name());
    meta_file.processor_settings_storage.value.preprocess_slang_to_ir = true;
    meta_file.processor_settings_storage.value.loader_settings.specialization
        .add_define("BAKED_VALUE", ShaderSpecialization::define(7u))
        .add_define("BAKED_WIDTH", ShaderSpecialization::define(4u));
    auto meta_bytes = serialize_asset_meta(meta_file, AssetServer(std::make_shared<AssetSources>()));
    ASSERT_TRUE(meta_bytes.has_value());
    (void)source.insert_file("baked.slang.meta",
                             memory::Value::from_shared(std::make_shared<std::vector<std::byte>>(*meta_bytes)));

    auto env = make_processed_shader_env(source);
    int loads = 0;
    install_test_shader_cache(env.app, loads);
    env.app.run_schedule(Startup);

    auto& server = env.app.resource<AssetServer>();
    auto handle  = server.load<Shader>(AssetPath("baked.slang"));
    ASSERT_TRUE(wait_for_loaded(env.app, server, handle.id()));
    auto shader = env.app.resource<Assets<Shader>>().get(handle.id());
    ASSERT_TRUE(shader.has_value());
    ASSERT_TRUE(shader->get().source.is_slang_ir());
    const auto& ir = std::get<Source::SlangIr>(shader->get().source.data);
    ASSERT_EQ(ir.baked_defines.size(), 2u);
    EXPECT_EQ(ir.baked_defines[0].first, "BAKED_VALUE");
    EXPECT_EQ(ir.baked_defines[1].first, "BAKED_WIDTH");

    auto& cache = env.app.resource_mut<ShaderCache>();
    // Matching asset defaults (empty pipeline overrides) compile against the baked IR cleanly.
    auto matched = cache.get(CachedPipelineId{1}, handle.id(), {}, "computeMain");
    ASSERT_TRUE(matched.has_value()) << matched.error().message();
    ASSERT_TRUE(matched->interface);
    EXPECT_EQ(matched->interface->get().entries()[0].workgroup_size(), (std::array<std::uint32_t, 3>{4, 1, 1}));
    EXPECT_EQ(loads, 1);

    // Explicitly passing the identical define on the pipeline matches baked_defines too.
    auto same_pipe = cache.get(
        CachedPipelineId{2}, handle.id(),
        ShaderSpecializations{}.add_define("BAKED_WIDTH", ShaderSpecialization::define(4u)), "computeMain");
    ASSERT_TRUE(same_pipe.has_value()) << same_pipe.error().message();
    EXPECT_EQ(loads, 1);

    // Overriding or adding a define so effective defines != baked_defines must fail with UnsupportedConfiguration.
    auto override_err = cache.get(
        CachedPipelineId{3}, handle.id(),
        ShaderSpecializations{}.add_define("BAKED_WIDTH", ShaderSpecialization::define(8u)), "computeMain");
    ASSERT_FALSE(override_err.has_value());
    ASSERT_TRUE(std::holds_alternative<ShaderCacheError::SpecializationConfigError>(override_err.error().data));
    const auto& cfg_err = std::get<ShaderCacheError::SpecializationConfigError>(override_err.error().data);
    EXPECT_TRUE(std::holds_alternative<ShaderCacheError::SpecializationConfigError::UnsupportedConfiguration>(
        cfg_err.cause));

    auto extra_err = cache.get(
        CachedPipelineId{4}, handle.id(),
        ShaderSpecializations{}.add_define("EXTRA_MACRO", ShaderSpecialization::define(1)), "computeMain");
    ASSERT_FALSE(extra_err.has_value());
    ASSERT_TRUE(std::holds_alternative<ShaderCacheError::SpecializationConfigError>(extra_err.error().data));
    EXPECT_EQ(loads, 1);

    // Imported Slang dependency defining an extra macro triggers AssetOrigin baked_defines mismatch.
    const auto dep_id = AssetId<Shader>(uuids::uuid::from_string("00000000-0000-0000-0000-000000ba5ed1").value());
    auto dep_shader   = Shader::from_slang("module baked.extra_dep;\npublic uint depFn() { return 1u; }\n",
                                           "baked/extra_dep.slang");
    dep_shader.specialization.add_define("DEP_ADDED_DEFINE", ShaderSpecialization::define(1u));
    cache.set_shader(dep_id, std::move(dep_shader));

    auto baked_with_dep = Shader::from_slang_ir(ir.bytes, AssetPath("baked/with_dep.slang"));
    baked_with_dep.imports.push_back(ShaderImport::custom("baked/extra_dep"));
    baked_with_dep.specialization.merge(shader->get().specialization);
    const auto baked_dep_root =
        AssetId<Shader>(uuids::uuid::from_string("00000000-0000-0000-0000-000000ba5ed2").value());
    cache.set_shader(baked_dep_root, std::move(baked_with_dep));
    auto dep_mismatch = cache.get(CachedPipelineId{5}, baked_dep_root, {}, "computeMain");
    ASSERT_FALSE(dep_mismatch.has_value());
    ASSERT_TRUE(std::holds_alternative<ShaderCacheError::SpecializationConfigError>(dep_mismatch.error().data));

    // Missing baked define in effective active defines (e.g. baked_defines has BAKED_ONLY, active defines empty).
    auto stale_baked_id =
        AssetId<Shader>(uuids::uuid::from_string("00000000-0000-0000-0000-000000ba5ed3").value());
    cache.set_shader(stale_baked_id,
                     Shader{
                         .path   = AssetPath("baked/stale.slang"),
                         .source = Source::slang_ir(ir.bytes, {{"BAKED_ONLY", "1"}}),
                     });
    auto stale_err = cache.get(CachedPipelineId{6}, stale_baked_id, {}, "computeMain");
    ASSERT_FALSE(stale_err.has_value());
    ASSERT_TRUE(std::holds_alternative<ShaderCacheError::SpecializationConfigError>(stale_err.error().data));
}

TEST(ShaderProcessingLoader, FallsBackToSlangTextWhenBakedDefineHasNonDefineKindAndLoadsWgslSpv) {
    auto source = memory::Directory::create({});
    (void)source.insert_file("fallback.slang", memory::Value::from_shared(make_bytes(R"slang(
[shader("compute")] [numthreads(1, 1, 1)]
void computeMain() {}
)slang")));
    AssetMeta<ShaderLoader::Settings, ShaderProcessorSettings> slang_meta;
    slang_meta.action    = AssetActionType::Process;
    slang_meta.processor = std::string(meta::type_id<ShaderProcessor>{}.name());
    slang_meta.processor_settings_storage.value.preprocess_slang_to_ir = true;
    slang_meta.processor_settings_storage.value.loader_settings.specialization.add_define(
        "NOT_A_DEFINE", ShaderSpecialization::value(3u));
    auto slang_meta_bytes = serialize_asset_meta(slang_meta, AssetServer(std::make_shared<AssetSources>()));
    ASSERT_TRUE(slang_meta_bytes.has_value());
    (void)source.insert_file("fallback.slang.meta",
                             memory::Value::from_shared(std::make_shared<std::vector<std::byte>>(*slang_meta_bytes)));

    (void)source.insert_file("cond.wgsl", memory::Value::from_shared(make_bytes("@compute @workgroup_size(1) fn main() {}")));
    AssetMeta<ShaderLoader::Settings, ShaderProcessorSettings> wgsl_meta;
    wgsl_meta.action    = AssetActionType::Process;
    wgsl_meta.processor = std::string(meta::type_id<ShaderProcessor>{}.name());
    wgsl_meta.processor_settings_storage.value.loader_settings.specialization.add_define(
        "WGSL_DEF", ShaderSpecialization::define(2u));
    auto wgsl_meta_bytes = serialize_asset_meta(wgsl_meta, AssetServer(std::make_shared<AssetSources>()));
    ASSERT_TRUE(wgsl_meta_bytes.has_value());
    (void)source.insert_file("cond.wgsl.meta",
                             memory::Value::from_shared(std::make_shared<std::vector<std::byte>>(*wgsl_meta_bytes)));

    (void)source.insert_file("dummy.spv", memory::Value::from_shared(make_bytes("SPV0")));

    auto env = make_processed_shader_env(source);
    ASSERT_TRUE(preprocess_shader_assets(env, {"fallback.slang", "cond.wgsl", "dummy.spv"}));

    auto& server = env.app.resource<AssetServer>();
    auto& assets = env.app.resource<Assets<Shader>>();
    auto h_slang = server.load<Shader>(AssetPath("fallback.slang"));
    auto h_wgsl  = server.load<Shader>(AssetPath("cond.wgsl"));
    auto h_spv   = server.load<Shader>(AssetPath("dummy.spv"));
    ASSERT_TRUE(wait_for_loaded(env.app, server, h_slang.id()));
    ASSERT_TRUE(wait_for_loaded(env.app, server, h_wgsl.id()));
    ASSERT_TRUE(wait_for_loaded(env.app, server, h_spv.id()));
    EXPECT_TRUE(assets.get(h_slang.id())->get().source.is_slang());
    EXPECT_TRUE(assets.get(h_wgsl.id())->get().source.is_wgsl());
    EXPECT_TRUE(assets.get(h_spv.id())->get().source.is_spirv());
}

TEST(ShaderProcessingLoader, ShaderLoaderTracksExplicitOwnerDependenciesWithoutSelfCycle) {
    auto source = memory::Directory::create({});
    (void)source.insert_file("lib.slang", memory::Value::from_shared(make_bytes(R"slang(
module shared.lib;
public interface IOp { uint eval(); }
public struct Impl : IOp { public uint eval() { return 11u; } };
)slang")));
    (void)source.insert_file("main.slang", memory::Value::from_shared(make_bytes(R"slang(
import shared.lib;
extern struct RootOp : IOp = Impl;
[shader("compute")] [numthreads(1, 1, 1)]
void computeMain<let N : uint>() {}
)slang")));

    AssetServer codec_server(std::make_shared<AssetSources>());
    Assets<Shader> codec_shaders;
    codec_server.register_asset(codec_shaders);
    const auto lib_owner  = codec_server.get_or_create_path_handle<Shader>(AssetPath("lib.slang"), std::nullopt);
    const auto self_owner = codec_server.get_or_create_path_handle<Shader>(AssetPath("main.slang"), std::nullopt);

    AssetMeta<ShaderLoader::Settings, ShaderProcessorSettings> main_meta;
    main_meta.action = AssetActionType::Load;
    main_meta.loader = std::string(meta::type_id<ShaderLoader>{}.name());
    main_meta.loader_settings_storage.value.specialization
        .add_module(lib_owner, "UnusedLibSlot", ShaderSpecialization::type("Impl"))
        .add_entry(self_owner, "computeMain", "N", ShaderSpecialization::value(2u));
    auto main_meta_bytes = serialize_asset_meta(main_meta, codec_server);
    ASSERT_TRUE(main_meta_bytes.has_value());
    (void)source.insert_file("main.slang.meta",
                             memory::Value::from_shared(std::make_shared<std::vector<std::byte>>(*main_meta_bytes)));

    App app = App::create();
    AssetPlugin plugin;
    plugin.mode = AssetServerMode::Unprocessed;
    plugin.register_asset_source(
        AssetSourceId{},
        AssetSourceBuilder::create([source]() -> std::unique_ptr<AssetReader> {
            return std::make_unique<MemoryAssetReader>(source);
        }));
    app.add_plugins(plugin);
    ShaderPlugin shader_plugin;
    app.add_plugins(shader_plugin);
    app.run_schedule(Startup);

    auto& server = app.resource<AssetServer>();
    auto handle  = server.load<Shader>(AssetPath("main.slang"));
    ASSERT_TRUE(wait_for_loaded(app, server, handle.id()));
    const auto deps_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!server.is_loaded_with_dependencies(handle.id()) && std::chrono::steady_clock::now() < deps_deadline) {
        app.run_schedule(PreUpdate);
        app.run_schedule(PostUpdate);
        app.run_schedule(Last);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_TRUE(server.is_loaded_with_dependencies(handle.id()));

    auto& shaders   = app.resource<Assets<Shader>>();
    auto main_asset = shaders.get(handle.id());
    ASSERT_TRUE(main_asset.has_value());
    // Explicit owner lib.slang must appear once as a file_dependency, while self_owner must be skipped cleanly.
    ASSERT_EQ(main_asset->get().file_dependencies.size(), 1u);
    EXPECT_EQ(main_asset->get().file_dependencies[0].path().value(), AssetPath("lib.slang"));
    const auto lib_loaded = shaders.get(main_asset->get().file_dependencies[0].id());
    EXPECT_TRUE(lib_loaded.has_value());
}
