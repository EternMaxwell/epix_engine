#include <gtest/gtest.h>

#ifndef EPIX_IMPORT_STD
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#endif
#ifdef EPIX_IMPORT_STD
import std;
#endif
import epix.app;
import epix.assets;
import epix.ecs;
import epix.meta;
import epix.shader;
import epix.task;

using namespace epix::app;
using namespace epix::assets;
using namespace epix::ecs;
using namespace epix::shader;
namespace meta = epix::meta;

namespace {

struct IoTaskPoolInit {
    IoTaskPoolInit() { epix::task::IoTaskPool::get_or_init(epix::task::TaskPoolBuilder{}.num_threads(4).build()); }
} g_io_task_pool_init;

struct WrapperShaderSettings {
    ShaderSpecializations specialization;
    bool flag = false;

    bool operator==(const WrapperShaderSettings&) const = default;
};

struct WrapperShaderProcessorSettings {
    WrapperShaderSettings loader_settings;
    bool preprocess_slang_to_ir = true;

    bool operator==(const WrapperShaderProcessorSettings&) const = default;
};

static_assert(is_settings<ShaderSpecialization>);
static_assert(is_settings<ShaderSpecializations>);
static_assert(is_settings<WrapperShaderSettings>);
static_assert(is_settings<WrapperShaderProcessorSettings>);

struct ServerEnv {
    std::shared_ptr<AssetSources> sources = std::make_shared<AssetSources>();
    AssetServer server{sources};
    Assets<Shader> shaders;

    ServerEnv() { server.register_asset(shaders); }
};

ShaderSpecializations build_rich_config(const Handle<Shader>& lib_default,
                                        const Handle<Shader>& lib_embedded,
                                        const Handle<Shader>& lib_labeled) {
    using S = ShaderSpecialization;
    ShaderSpecializations spec;
    spec.add_define("PLAIN", S::define())
        .add_define("OFF", S::define(false))
        .add_define("SIGNED_VAL", S::define(8))
        .add_define("UNSIGNED_VAL", S::define(8u))
        .add_define("NEG_VAL", S::define(-3))
        .add_link("Lighting::Scale", S::value("0.5f"))
        .add_link("Lighting::Steps", S::value(16u))
        .add_module("GlobalKernel", S::type("Kernels::Default"))
        .add_module(lib_default, "LibraryKernel", S::type("Kernels::Fast"))
        .add_module(lib_embedded, "EmbeddedKernel", S::type("Kernels::Accurate"))
        .add_module(lib_labeled, "SubKernel", S::type("Kernels::Sub"))
        .add_entry("Count", S::value(4u))
        .add_entry("", "ExplicitEmptyEntryParam", S::value(7))
        .add_entry("Lighting::fill", "Count", S::value(16u))
        .add_entry(lib_default, "Lighting::fill", "SubCount", S::value(32u))
        .add_entry(lib_labeled, "Lighting::sub", "Rows", S::value(64u));
    (void)spec.entry("EmptyOnly");
    return spec;
}

auto make_bytes(std::string_view text) {
    auto bytes = std::as_bytes(std::span(text));
    return std::make_shared<std::vector<std::byte>>(bytes.begin(), bytes.end());
}

std::vector<std::uint8_t> read_bytes(const memory::Directory& dir, const std::filesystem::path& path) {
    MemoryAssetReader reader(dir);
    auto reader_result = STDEXEC::sync_wait(reader.read(path));
    if (!reader_result) return {};
    auto&& [rdr] = *reader_result;
    if (!rdr.has_value()) return {};
    std::vector<std::uint8_t> buf;
    (void)STDEXEC::sync_wait(rdr.value()->read_to_end(buf));
    return buf;
}

struct MemoryTxLog final : ProcessorTransactionLog {
    std::expected<void, std::string> begin_processing(const AssetPath&) override { return {}; }
    std::expected<void, std::string> end_processing(const AssetPath&) override { return {}; }
    std::expected<void, std::string> unrecoverable() override { return {}; }
};

struct MemoryTxLogFactory final : ProcessorTransactionLogFactory {
    std::expected<std::vector<LogEntry>, std::string> read() const override { return std::vector<LogEntry>{}; }
    std::expected<std::unique_ptr<ProcessorTransactionLog>, std::string> create_new_log() const override {
        return std::make_unique<MemoryTxLog>();
    }
};

struct TestSpecLoader {
    using Asset    = Shader;
    using Settings = WrapperShaderSettings;
    using Error    = ShaderLoaderError;

    static std::span<std::string_view> extensions() {
        static std::array values{std::string_view{"specshader"}};
        return values;
    }

    static STDEXEC::task<std::expected<Asset, Error>> load(Reader&, const Settings&, LoadContext& ctx) {
        co_return Shader::from_slang("void computeMain() {}", ctx.path());
    }
};

struct TestSpecProcessor {
    using Settings     = WrapperShaderProcessorSettings;
    using OutputLoader = TestSpecLoader;

    std::shared_ptr<std::atomic<unsigned>> invocations;
    std::shared_ptr<std::atomic<bool>> observed_reserved_owner;

    STDEXEC::task<std::expected<OutputLoader::Settings, std::exception_ptr>> process(ProcessContext& context,
                                                                                     const Settings& settings,
                                                                                     Writer& writer) const {
        invocations->fetch_add(1);
        const auto owner_id = context.asset_server().get_path_id(AssetPath("shaders/common.slang"));
        if (owner_id.has_value()) {
            const auto state = context.asset_server().get_load_state(*owner_id);
            if (state.has_value() && std::holds_alternative<LoadStateOK>(*state) &&
                std::get<LoadStateOK>(*state) == LoadStateOK::NotLoaded) {
                observed_reserved_owner->store(true);
            }
        }
        auto payload = make_bytes("processed");
        auto written = co_await writer.write(
            std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(payload->data()), payload->size()));
        if (!written) {
            co_return std::unexpected(std::make_exception_ptr(std::runtime_error("Failed to write processed specshader")));
        }
        co_return settings.loader_settings;
    }
};

struct SpecProcessorEnv {
    App app;
    memory::Directory processed_dir;
    std::shared_ptr<std::atomic<unsigned>> invocations = std::make_shared<std::atomic<unsigned>>(0);
    std::shared_ptr<std::atomic<bool>> observed_reserved_owner = std::make_shared<std::atomic<bool>>(false);
};

SpecProcessorEnv make_spec_processor_env(const memory::Directory& source, const memory::Directory& processed_dir) {
    SpecProcessorEnv env{App::create(), processed_dir};
    AssetPlugin plugin;
    plugin.mode                       = AssetServerMode::Processed;
    plugin.watch_for_changes_override = false;
    plugin.register_asset_source(
        AssetSourceId{},
        AssetSourceBuilder::create([source]() -> std::unique_ptr<AssetReader> {
            return std::make_unique<MemoryAssetReader>(source);
        })
            .with_processed_reader([processed_dir]() -> std::unique_ptr<AssetReader> {
                return std::make_unique<MemoryAssetReader>(processed_dir);
            })
            .with_processed_writer([processed_dir]() -> std::unique_ptr<AssetWriter> {
                return std::make_unique<MemoryAssetWriter>(processed_dir);
            }));
    env.app.add_plugins(plugin);
    auto& processor = env.app.resource_mut<AssetProcessor>();
    EXPECT_TRUE(processor.get_data()->set_log_factory(std::make_unique<MemoryTxLogFactory>()).has_value());
    app_register_asset<Shader>(env.app);
    app_register_loader<TestSpecLoader>(env.app);
    app_register_asset_processor<TestSpecProcessor>(
        env.app, TestSpecProcessor{env.invocations, env.observed_reserved_owner});
    app_set_default_asset_processor<TestSpecProcessor>(env.app, "specshader");
    return env;
}

bool wait_for(auto&& pred) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    do {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < deadline);
    return false;
}

}  // namespace

TEST(ShaderSpecializationMeta, RoundTripsAllScopesLiteralSpellingsAndEntryContextsAcrossServers) {
    ServerEnv env_a;
    const auto lib_a_default  = env_a.server.get_or_create_path_handle<Shader>(AssetPath("shaders/lib.slang"), std::nullopt);
    const auto lib_a_embedded =
        env_a.server.get_or_create_path_handle<Shader>(AssetPath("embedded://shaders/lib.slang"), std::nullopt);
    const auto lib_a_labeled  =
        env_a.server.get_or_create_path_handle<Shader>(AssetPath("shaders/lib.slang#sub"), std::nullopt);

    AssetMeta<WrapperShaderSettings, WrapperShaderProcessorSettings> meta_a;
    meta_a.meta_format_version = std::string(META_FORMAT_VERSION);
    meta_a.action              = AssetActionType::Process;
    meta_a.processor           = "epix::shader::ShaderProcessor";
    meta_a.loader_settings_storage.value.specialization = build_rich_config(lib_a_default, lib_a_embedded, lib_a_labeled);
    meta_a.loader_settings_storage.value.flag           = true;
    meta_a.processor_settings_storage.value.loader_settings.specialization =
        build_rich_config(lib_a_default, lib_a_embedded, lib_a_labeled);
    meta_a.processor_settings_storage.value.preprocess_slang_to_ir = false;

    const auto bytes = serialize_asset_meta(meta_a, env_a.server);
    ASSERT_TRUE(bytes.has_value());

    ServerEnv env_b;
    // Occupy earlier slot on B so owner IDs on B differ numerically from A.
    const auto unrelated_b = env_b.shaders.add(Shader::from_slang("module filler;", "filler.slang"));
    (void)unrelated_b;

    const auto decoded_b =
        deserialize_asset_meta<WrapperShaderSettings, WrapperShaderProcessorSettings>(*bytes, env_b.server);
    ASSERT_TRUE(decoded_b.has_value());
    EXPECT_EQ(decoded_b->action, AssetActionType::Process);
    EXPECT_EQ(decoded_b->processor, "epix::shader::ShaderProcessor");
    EXPECT_TRUE(decoded_b->loader_settings_storage.value.flag);
    EXPECT_FALSE(decoded_b->processor_settings_storage.value.preprocess_slang_to_ir);

    const auto resolved_default_id  = env_b.server.get_path_id(AssetPath("shaders/lib.slang"));
    const auto resolved_embedded_id = env_b.server.get_path_id(AssetPath("embedded://shaders/lib.slang"));
    const auto resolved_labeled_id  = env_b.server.get_path_id(AssetPath("shaders/lib.slang#sub"));
    ASSERT_TRUE(resolved_default_id.has_value());
    ASSERT_TRUE(resolved_embedded_id.has_value());
    ASSERT_TRUE(resolved_labeled_id.has_value());

    // Decoding reserves path handles only and must not spawn asset loads.
    for (const auto& id : {*resolved_default_id, *resolved_embedded_id, *resolved_labeled_id}) {
        EXPECT_EQ(env_b.server.load_state(id), LoadState{LoadStateOK::NotLoaded});
    }

    const auto h_b_default  = Handle<Shader>(resolved_default_id->typed<Shader>());
    const auto h_b_embedded = Handle<Shader>(resolved_embedded_id->typed<Shader>());
    const auto h_b_labeled  = Handle<Shader>(resolved_labeled_id->typed<Shader>());
    const auto expected_b   = build_rich_config(h_b_default, h_b_embedded, h_b_labeled);

    EXPECT_EQ(decoded_b->loader_settings_storage.value.specialization, expected_b);
    EXPECT_EQ(decoded_b->processor_settings_storage.value.loader_settings.specialization, expected_b);

    // Literal suffix spellings must stay distinct across serialization.
    auto alt = expected_b;
    alt.add_define("SIGNED_VAL", ShaderSpecialization::define(8u));
    EXPECT_NE(decoded_b->loader_settings_storage.value.specialization, alt);
}

TEST(ShaderSpecializationMeta, SerializesDeterministicallyRegardlessOfInsertionOrder) {
    using S = ShaderSpecialization;
    ServerEnv env;
    const auto a = env.server.get_or_create_path_handle<Shader>(AssetPath("shaders/a.slang"), std::nullopt);
    const auto b = env.server.get_or_create_path_handle<Shader>(AssetPath("shaders/b.slang"), std::nullopt);

    AssetMeta<ShaderSpecializations, EmptySettings> meta_1;
    meta_1.loader_settings_storage.value.add_define("ZED", S::define(1))
        .add_define("ALPHA", S::define(2u))
        .add_link("Ns::B", S::value("1.0f"))
        .add_link("Ns::A", S::value(3))
        .add_module("M2", S::type("T2"))
        .add_module("M1", S::type("T1"))
        .add_module(b, "Kb", S::type("Tb"))
        .add_module(a, "Ka", S::type("Ta"))
        .add_entry("E2", "P2", S::value(2u))
        .add_entry("E1", "P1", S::value(1))
        .add_entry(b, "Eb", "Pb", S::value(4))
        .add_entry(a, "Ea", "Pa", S::value(5));

    AssetMeta<ShaderSpecializations, EmptySettings> meta_2;
    meta_2.loader_settings_storage.value.add_define("ALPHA", S::define(2u))
        .add_define("ZED", S::define(1))
        .add_link("Ns::A", S::value(3))
        .add_link("Ns::B", S::value("1.0f"))
        .add_module(a, "Ka", S::type("Ta"))
        .add_module(b, "Kb", S::type("Tb"))
        .add_module("M1", S::type("T1"))
        .add_module("M2", S::type("T2"))
        .add_entry(a, "Ea", "Pa", S::value(5))
        .add_entry(b, "Eb", "Pb", S::value(4))
        .add_entry("E1", "P1", S::value(1))
        .add_entry("E2", "P2", S::value(2u));

    const auto bytes_1 = serialize_asset_meta(meta_1, env.server);
    const auto bytes_2 = serialize_asset_meta(meta_2, env.server);
    ASSERT_TRUE(bytes_1.has_value());
    ASSERT_TRUE(bytes_2.has_value());
    EXPECT_EQ(*bytes_1, *bytes_2);
}

TEST(ShaderSpecializationMeta, RetainsReservedOwnerHandlesInAssetMetaWhileKeepingConfigWeak) {
    ServerEnv env;
    const AssetPath owner_path("shaders/weak_owner.slang");

    std::vector<std::byte> encoded;
    {
        const auto owner = env.server.get_or_create_path_handle<Shader>(owner_path, std::nullopt);
        AssetMeta<ShaderSpecializations, EmptySettings> meta;
        meta.loader_settings_storage.value.add_module(owner, "Kernel", ShaderSpecialization::type("Kernels::Fast"))
            .add_entry(owner, "fill", "Count", ShaderSpecialization::value(8u));
        auto bytes = serialize_asset_meta(meta, env.server);
        ASSERT_TRUE(bytes.has_value());
        encoded = std::move(*bytes);
    }
    env.shaders.handle_events_manual(&env.server);
    EXPECT_FALSE(env.server.get_path_id(owner_path).has_value());

    ShaderSpecializations extracted_copy;
    std::optional<UntypedAssetId> retained_id;
    {
        auto decoded = deserialize_asset_meta<ShaderSpecializations, EmptySettings>(encoded, env.server);
        ASSERT_TRUE(decoded.has_value());
        retained_id    = env.server.get_path_id(owner_path);
        ASSERT_TRUE(retained_id.has_value());
        extracted_copy = decoded->loader_settings_storage.value;

        // While AssetMeta lives, its retained handles keep the path reservation alive.
        env.shaders.handle_events_manual(&env.server);
        EXPECT_EQ(env.server.get_path_id(owner_path), retained_id);
        EXPECT_TRUE(env.server.get_path(*retained_id).has_value());

        // Copying the config itself does not prevent eviction once AssetMeta dies.
        auto moved_dyn = std::make_unique<AssetMeta<ShaderSpecializations, EmptySettings>>(std::move(*decoded));
        env.shaders.handle_events_manual(&env.server);
        EXPECT_EQ(env.server.get_path_id(owner_path), retained_id);
        AssetMeta<ShaderSpecializations, EmptySettings> reserialize;
        reserialize.loader_settings_storage.value = extracted_copy;
        EXPECT_TRUE(serialize_asset_meta(reserialize, env.server).has_value());
    }

    // After AssetMeta destruction + handle drop pass, the extracted copy's weak owner is no longer pinned.
    env.shaders.handle_events_manual(&env.server);
    EXPECT_FALSE(env.server.get_path_id(owner_path).has_value());
    EXPECT_FALSE(env.server.get_path(*retained_id).has_value());

    AssetMeta<ShaderSpecializations, EmptySettings> stale;
    stale.loader_settings_storage.value = extracted_copy;
    const auto stale_encode = serialize_asset_meta(stale, env.server);
    ASSERT_FALSE(stale_encode.has_value());
    EXPECT_EQ(stale_encode.error(), std::errc::invalid_argument);
}

TEST(ShaderSpecializationMeta, RejectsInvalidOwnersCorruptedWireDataAndUnregisteredServer) {
    ServerEnv env;

    // 1. Write-side owner errors: pathless handle, UUID handle, foreign-server handle, and uninitialized server.
    {
        const auto pathless = env.shaders.add(Shader::from_slang("module p;", "pathless.slang"));
        AssetMeta<ShaderSpecializations, EmptySettings> meta;
        meta.loader_settings_storage.value.add_module(pathless, "Kernel", ShaderSpecialization::type("K"));
        auto res = serialize_asset_meta(meta, env.server);
        ASSERT_FALSE(res.has_value());
        EXPECT_EQ(res.error(), std::errc::invalid_argument);
    }
    {
        const Handle<Shader> default_uuid{};
        AssetMeta<ShaderSpecializations, EmptySettings> meta;
        meta.loader_settings_storage.value.add_entry(default_uuid, "main", "Count", ShaderSpecialization::value(1u));
        auto res = serialize_asset_meta(meta, env.server);
        ASSERT_FALSE(res.has_value());
        EXPECT_EQ(res.error(), std::errc::invalid_argument);
    }
    {
        ServerEnv other_env;
        const auto foreign =
            other_env.server.get_or_create_path_handle<Shader>(AssetPath("shaders/foreign.slang"), std::nullopt);
        AssetMeta<ShaderSpecializations, EmptySettings> meta;
        meta.loader_settings_storage.value.add_module(foreign, "Kernel", ShaderSpecialization::type("K"));
        EXPECT_EQ(serialize_asset_meta(meta, env.server).error(), std::errc::invalid_argument);
        EXPECT_EQ(serialize_asset_meta(meta, AssetServer{}).error(), std::errc::invalid_argument);
    }

    // Prepare a valid encoded baseline with one define, one link, one explicit module, and one explicit entry.
    const auto owner = env.server.get_or_create_path_handle<Shader>(AssetPath("shaders/owner.slang"), std::nullopt);
    AssetMeta<ShaderSpecializations, EmptySettings> valid_meta;
    valid_meta.loader_settings_storage.value.add_define("DEF", ShaderSpecialization::define(1))
        .add_link("LNK", ShaderSpecialization::value("2.0f"))
        .add_module(owner, "Kernel", ShaderSpecialization::type("Kernels::A"))
        .add_entry(owner, "fill", "Count", ShaderSpecialization::value(8u));
    const auto valid_bytes = serialize_asset_meta(valid_meta, env.server);
    ASSERT_TRUE(valid_bytes.has_value());

    // 2. Read-side missing Shader handle provider & uninitialized AssetServer.
    {
        AssetServer empty_provider_server(std::make_shared<AssetSources>());
        auto no_provider =
            deserialize_asset_meta<ShaderSpecializations, EmptySettings>(*valid_bytes, empty_provider_server);
        ASSERT_FALSE(no_provider.has_value());
        EXPECT_EQ(no_provider.error(), std::errc::invalid_argument);

        auto uninit_res = deserialize_asset_meta<ShaderSpecializations, EmptySettings>(*valid_bytes, AssetServer{});
        ASSERT_FALSE(uninit_res.has_value());
        EXPECT_EQ(uninit_res.error(), std::errc::invalid_argument);
    }

    // 3. Truncated byte spans across the stream.
    for (std::size_t cut = 0; cut < valid_bytes->size(); cut += std::max<std::size_t>(1, valid_bytes->size() / 9)) {
        auto trunc = std::span<const std::byte>(valid_bytes->data(), cut);
        EXPECT_FALSE((deserialize_asset_meta<ShaderSpecializations, EmptySettings>(trunc, env.server)).has_value());
    }

    // 4. Helper to wrap synthetic ShaderSpecializations wire payloads inside a valid AssetMeta header/trailer.
    auto decode_synthetic = [&](auto&& write_payload) {
        std::vector<std::byte> buf;
        zpp::bits::out out{buf};
        AssetMeta<EmptySettings, EmptySettings> shell;
        EXPECT_FALSE(zpp::bits::failure(out(shell.meta_format_version, shell.processed, shell.action, shell.loader)));
        write_payload(out);
        EXPECT_FALSE(zpp::bits::failure(out(shell.processor, shell.processor_settings_storage.value)));
        return deserialize_asset_meta<ShaderSpecializations, EmptySettings>(buf, env.server);
    };

    // Invalid ShaderSpecialization::Kind byte.
    {
        auto res = decode_synthetic([](auto& out) {
            EXPECT_FALSE(zpp::bits::failure(out(
                std::uint32_t{1}, std::string{"BAD"}, std::uint8_t{9}, std::string{"x"},
                std::uint32_t{0}, std::uint32_t{0}, std::uint32_t{0})));
        });
        ASSERT_FALSE(res.has_value());
        EXPECT_EQ(res.error(), std::errc::invalid_argument);
    }

    // Duplicate parameter name inside defines.
    {
        auto res = decode_synthetic([](auto& out) {
            EXPECT_FALSE(zpp::bits::failure(out(
                std::uint32_t{2},
                std::string{"DUP"}, std::uint8_t{0}, std::string{"1"},
                std::string{"DUP"}, std::uint8_t{0}, std::string{"2"},
                std::uint32_t{0}, std::uint32_t{0}, std::uint32_t{0})));
        });
        ASSERT_FALSE(res.has_value());
        EXPECT_EQ(res.error(), std::errc::invalid_argument);
    }

    // Empty explicit owner AssetPath.
    {
        auto res = decode_synthetic([](auto& out) {
            EXPECT_FALSE(zpp::bits::failure(out(
                std::uint32_t{0}, std::uint32_t{0},
                std::uint32_t{1}, true, std::optional<std::string>{}, std::string{}, std::optional<std::string>{},
                std::uint32_t{0},
                std::uint32_t{0})));
        });
        ASSERT_FALSE(res.has_value());
        EXPECT_EQ(res.error(), std::errc::invalid_argument);
    }

    // Duplicate explicit module owner group.
    {
        auto res = decode_synthetic([](auto& out) {
            EXPECT_FALSE(zpp::bits::failure(out(
                std::uint32_t{0}, std::uint32_t{0},
                std::uint32_t{2},
                true, std::optional<std::string>{}, std::string{"shaders/dup.slang"}, std::optional<std::string>{},
                std::uint32_t{0},
                true, std::optional<std::string>{}, std::string{"shaders/dup.slang"}, std::optional<std::string>{},
                std::uint32_t{0},
                std::uint32_t{0})));
        });
        ASSERT_FALSE(res.has_value());
        EXPECT_EQ(res.error(), std::errc::invalid_argument);
    }

    // Duplicate entry context group.
    {
        auto res = decode_synthetic([](auto& out) {
            EXPECT_FALSE(zpp::bits::failure(out(
                std::uint32_t{0}, std::uint32_t{0}, std::uint32_t{0},
                std::uint32_t{2},
                false, std::optional<std::string>{"fill"}, std::uint32_t{0},
                false, std::optional<std::string>{"fill"}, std::uint32_t{0})));
        });
        ASSERT_FALSE(res.has_value());
        EXPECT_EQ(res.error(), std::errc::invalid_argument);
    }
}

TEST(ShaderSpecializationMeta, ProcessorPreservesContextualSpecializationMetadataAndSkipsUnchanged) {
    auto source        = memory::Directory::create({});
    auto processed_dir = memory::Directory::create({});
    ASSERT_TRUE(source.insert_file("shaders/common.slang", memory::Value::from_shared(make_bytes("module common;")))
                    .has_value());
    ASSERT_TRUE(source.insert_file("shaders/main.specshader", memory::Value::from_shared(make_bytes("shader source")))
                    .has_value());

    {
        ServerEnv prep;
        const auto common = prep.server.get_or_create_path_handle<Shader>(AssetPath("shaders/common.slang"), std::nullopt);
        AssetMeta<WrapperShaderSettings, WrapperShaderProcessorSettings> meta_file;
        meta_file.meta_format_version = std::string(META_FORMAT_VERSION);
        meta_file.action              = AssetActionType::Process;
        meta_file.processor           = std::string(meta::type_id<TestSpecProcessor>{}.name());
        meta_file.processor_settings_storage.value.loader_settings.flag = true;
        meta_file.processor_settings_storage.value.loader_settings.specialization
            .add_define("TRACE", ShaderSpecialization::define(1u))
            .add_module(common, "CommonKernel", ShaderSpecialization::type("Kernels::Fast"))
            .add_entry(common, "fill", "Count", ShaderSpecialization::value(16u))
            .add_link("Lighting::Scale", ShaderSpecialization::value("0.25f"));

        const auto encoded_meta = serialize_asset_meta(meta_file, prep.server);
        ASSERT_TRUE(encoded_meta.has_value());
        ASSERT_TRUE(
            source.insert_file("shaders/main.specshader.meta",
                               memory::Value::from_shared(std::make_shared<std::vector<std::byte>>(*encoded_meta)))
                .has_value());
    }

    // Run 1: initial process writes processed sidecar containing contextual ShaderSpecializations.
    {
        auto env = make_spec_processor_env(source, processed_dir);
        env.app.run_schedule(Startup);
        auto data = env.app.resource<AssetProcessor>().get_data();
        (void)epix::task::IoTaskPool::get().spawn(data->wait_until_initialized()).block();
        const auto status =
            epix::task::IoTaskPool::get().spawn(data->wait_until_processed(AssetPath("shaders/main.specshader"))).block();
        EXPECT_EQ(status, ProcessStatus::Processed);
        (void)epix::task::IoTaskPool::get().spawn(data->wait_until_finished()).block();

        EXPECT_EQ(env.invocations->load(), 1u);
        EXPECT_TRUE(env.observed_reserved_owner->load());
        // Processor job finished and drained its job-local reservations.
        const auto proc_server = env.app.resource<AssetProcessor>().get_server();
        EXPECT_TRUE(wait_for([&] { return !proc_server.get_path_id(AssetPath("shaders/common.slang")).has_value(); }));
    }

    // Verify written sidecar decodes cleanly on an unrelated AssetServer.
    {
        ServerEnv verify;
        const auto out_meta_bytes = read_bytes(processed_dir, "shaders/main.specshader.meta");
        ASSERT_FALSE(out_meta_bytes.empty());
        const auto decoded = deserialize_asset_meta<WrapperShaderSettings, WrapperShaderProcessorSettings>(
            std::as_bytes(std::span(out_meta_bytes)), verify.server);
        ASSERT_TRUE(decoded.has_value());
        EXPECT_EQ(decoded->action, AssetActionType::Load);
        EXPECT_TRUE(decoded->processed.has_value());
        EXPECT_TRUE(decoded->loader_settings_storage.value.flag);

        const auto common_id = verify.server.get_path_id(AssetPath("shaders/common.slang"));
        ASSERT_TRUE(common_id.has_value());
        EXPECT_EQ(verify.server.load_state(*common_id), LoadState{LoadStateOK::NotLoaded});
        const auto expected =
            ShaderSpecializations{}
                .add_define("TRACE", ShaderSpecialization::define(1u))
                .add_module(Handle<Shader>(common_id->typed<Shader>()), "CommonKernel",
                            ShaderSpecialization::type("Kernels::Fast"))
                .add_entry(Handle<Shader>(common_id->typed<Shader>()), "fill", "Count",
                           ShaderSpecialization::value(16u))
                .add_link("Lighting::Scale", ShaderSpecialization::value("0.25f"));
        EXPECT_EQ(decoded->loader_settings_storage.value.specialization, expected);
    }

    // Run 2: fresh AssetProcessor sharing processed_dir re-hashes deterministically and skips unchanged.
    {
        auto env2 = make_spec_processor_env(source, processed_dir);
        env2.app.run_schedule(Startup);
        auto data2 = env2.app.resource<AssetProcessor>().get_data();
        (void)epix::task::IoTaskPool::get().spawn(data2->wait_until_initialized()).block();
        const auto status2 =
            epix::task::IoTaskPool::get().spawn(data2->wait_until_processed(AssetPath("shaders/main.specshader"))).block();
        EXPECT_EQ(status2, ProcessStatus::Processed);
        (void)epix::task::IoTaskPool::get().spawn(data2->wait_until_finished()).block();
        EXPECT_EQ(env2.invocations->load(), 0u);
    }
}
