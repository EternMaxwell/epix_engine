
#include <spdlog/spdlog.h>
#include "camera_systems.hpp"

#include "entity_lifetime.hpp"
#include "frame_execution.hpp"

// include header to deal with partial specialization problem in MSVC
#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <epix/extract.hpp>
#include <epix/render.hpp>
#include <epix/render/window.hpp>
#include <exception>
#include <format>
#include <memory>
#include <stacktrace>
#include <vector>
#include <webgpu/webgpu.hpp>

using namespace epix::render;
using namespace epix::ecs;
using namespace epix::app;

namespace {

wgpu::Limits constrain_limits(wgpu::Limits limits, const wgpu::Limits& constraints) {
    const auto upper_bound = [](auto& limit, const auto constraint) { limit = std::min(limit, constraint); };
    const auto lower_bound = [](auto& limit, const auto constraint) { limit = std::max(limit, constraint); };
    upper_bound(limits.maxTextureDimension1D, constraints.maxTextureDimension1D);
    upper_bound(limits.maxTextureDimension2D, constraints.maxTextureDimension2D);
    upper_bound(limits.maxTextureDimension3D, constraints.maxTextureDimension3D);
    upper_bound(limits.maxTextureArrayLayers, constraints.maxTextureArrayLayers);
    upper_bound(limits.maxBindGroups, constraints.maxBindGroups);
    upper_bound(limits.maxBindGroupsPlusVertexBuffers, constraints.maxBindGroupsPlusVertexBuffers);
    upper_bound(limits.maxBindingsPerBindGroup, constraints.maxBindingsPerBindGroup);
    upper_bound(limits.maxDynamicUniformBuffersPerPipelineLayout,
                constraints.maxDynamicUniformBuffersPerPipelineLayout);
    upper_bound(limits.maxDynamicStorageBuffersPerPipelineLayout,
                constraints.maxDynamicStorageBuffersPerPipelineLayout);
    upper_bound(limits.maxSampledTexturesPerShaderStage, constraints.maxSampledTexturesPerShaderStage);
    upper_bound(limits.maxSamplersPerShaderStage, constraints.maxSamplersPerShaderStage);
    upper_bound(limits.maxStorageBuffersPerShaderStage, constraints.maxStorageBuffersPerShaderStage);
    upper_bound(limits.maxStorageTexturesPerShaderStage, constraints.maxStorageTexturesPerShaderStage);
    upper_bound(limits.maxUniformBuffersPerShaderStage, constraints.maxUniformBuffersPerShaderStage);
    upper_bound(limits.maxUniformBufferBindingSize, constraints.maxUniformBufferBindingSize);
    upper_bound(limits.maxStorageBufferBindingSize, constraints.maxStorageBufferBindingSize);
    lower_bound(limits.minUniformBufferOffsetAlignment, constraints.minUniformBufferOffsetAlignment);
    lower_bound(limits.minStorageBufferOffsetAlignment, constraints.minStorageBufferOffsetAlignment);
    upper_bound(limits.maxVertexBuffers, constraints.maxVertexBuffers);
    upper_bound(limits.maxBufferSize, constraints.maxBufferSize);
    upper_bound(limits.maxVertexAttributes, constraints.maxVertexAttributes);
    upper_bound(limits.maxVertexBufferArrayStride, constraints.maxVertexBufferArrayStride);
    upper_bound(limits.maxInterStageShaderVariables, constraints.maxInterStageShaderVariables);
    upper_bound(limits.maxColorAttachments, constraints.maxColorAttachments);
    upper_bound(limits.maxColorAttachmentBytesPerSample, constraints.maxColorAttachmentBytesPerSample);
    upper_bound(limits.maxComputeWorkgroupStorageSize, constraints.maxComputeWorkgroupStorageSize);
    upper_bound(limits.maxComputeInvocationsPerWorkgroup, constraints.maxComputeInvocationsPerWorkgroup);
    upper_bound(limits.maxComputeWorkgroupSizeX, constraints.maxComputeWorkgroupSizeX);
    upper_bound(limits.maxComputeWorkgroupSizeY, constraints.maxComputeWorkgroupSizeY);
    upper_bound(limits.maxComputeWorkgroupSizeZ, constraints.maxComputeWorkgroupSizeZ);
    upper_bound(limits.maxComputeWorkgroupsPerDimension, constraints.maxComputeWorkgroupsPerDimension);
    upper_bound(limits.maxImmediateSize, constraints.maxImmediateSize);
    return limits;
}

std::optional<wgpu::NativeLimits> native_limits_from_chain(const wgpu::Limits& limits) {
    // Traverse the serialized chain so owned C++ nodes and borrowed C nodes
    // follow the same settings contract.
    for (const auto* node = limits.nextInChain.getNext(); node; node = node->next) {
        if (node->sType == static_cast<WGPUSType>(WGPUSType_NativeLimits)) {
            auto native = *reinterpret_cast<const WGPUNativeLimits*>(node);
            native.chain.next = nullptr;
            return wgpu::NativeLimits(native);
        }
    }
    return std::nullopt;
}

wgpu::NativeLimits resolved_native_limits(const wgpu::Limits& limits) {
    auto result = native_limits_from_chain(limits).value_or(wgpu::NativeLimits{});
    // Undefined C fields inherit wgpu::Limits::default(), before constraints
    // are applied. In particular, an unspecified array limit stays disabled.
    const auto resolve = [](auto& value, const auto fallback) {
        if (value == WGPU_LIMIT_U32_UNDEFINED) value = fallback;
    };
    resolve(result.maxNonSamplerBindings, 1'000'000u);
    resolve(result.maxBindingArrayElementsPerShaderStage, 0u);
    resolve(result.maxBindingArraySamplerElementsPerShaderStage, 0u);
    resolve(result.maxMultiviewViewCount, 0u);
    return result;
}

void constrain_native_limits(wgpu::NativeLimits& limits, const wgpu::NativeLimits& constraints) {
    const auto upper_bound = [](auto& limit, const auto constraint) { limit = std::min(limit, constraint); };
    upper_bound(limits.maxNonSamplerBindings, constraints.maxNonSamplerBindings);
    upper_bound(limits.maxBindingArrayElementsPerShaderStage, constraints.maxBindingArrayElementsPerShaderStage);
    upper_bound(limits.maxBindingArraySamplerElementsPerShaderStage,
                constraints.maxBindingArraySamplerElementsPerShaderStage);
    upper_bound(limits.maxMultiviewViewCount, constraints.maxMultiviewViewCount);
}

/** Maps Bevy's `Backends` onto the native `WGPUInstanceBackend` flags.
 *
 *  The two bit layouts differ (`Backends` is wgpu's: Noop 1<<0, Vulkan 1<<1,
 *  Metal 1<<2, DX12 1<<3, GL 1<<4, BrowserWebGPU 1<<5; the native enum has no
 *  Noop bit and starts Vulkan at 1<<0), so this is an explicit
 *  mapping rather than a cast. The native enum also encodes "every backend" as
 *  zero, which is why the all-backends case is returned directly: a native
 *  instance cannot express "no backend at all" with a zero mask. */
wgpu::InstanceBackend to_instance_backend(const Backends& backends) {
    if (backends == Backends::all()) return wgpu::InstanceBackend::eAll;
    std::uint32_t bits = 0;
    if (backends.contains(Backends::Vulkan)) bits |= WGPUInstanceBackend_Vulkan;
    if (backends.contains(Backends::Gl)) bits |= WGPUInstanceBackend_GL;
    if (backends.contains(Backends::Metal)) bits |= WGPUInstanceBackend_Metal;
    if (backends.contains(Backends::Dx12)) bits |= WGPUInstanceBackend_DX12;
    if (backends.contains(Backends::BrowserWebGpu)) bits |= WGPUInstanceBackend_BrowserWebGPU;
    // Native zero means all, so an empty or Noop-only selection must not
    // accidentally enable unrelated hardware backends. Bevy disables Noop
    // in its backend options, and the native API exposes no Noop bit.
    if (bits == 0) throw std::runtime_error("No supported WebGPU backend was enabled");
    return static_cast<wgpu::InstanceBackend>(bits);
}

/** Routes wgpu-native's own log stream into spdlog when `EPIX_WGPU_LOG` names a
 *  level (`error`, `warn`, `info`, `debug` or `trace`).
 *
 *  Off by default, because the runtime prints nothing at its default level and
 *  the engine's own reporting is the normal path. It exists because this runtime
 *  can invalidate a device without delivering either the device-lost or the
 *  uncaptured-error callback, and its log stream is then the only place the
 *  reason can appear. Use it together with `SPDLOG_LEVEL` to see the levels
 *  below `info`. */
void install_wgpu_log_handler() {
    const char* configured = std::getenv("EPIX_WGPU_LOG");
    if (!configured || configured[0] == '\0') return;
    const std::string_view name(configured);
    WGPULogLevel level = WGPULogLevel_Off;
    if (name == "error")
        level = WGPULogLevel_Error;
    else if (name == "warn")
        level = WGPULogLevel_Warn;
    else if (name == "info")
        level = WGPULogLevel_Info;
    else if (name == "debug")
        level = WGPULogLevel_Debug;
    else if (name == "trace")
        level = WGPULogLevel_Trace;
    else {
        spdlog::warn("[render] Unknown EPIX_WGPU_LOG value '{}'; expected error|warn|info|debug|trace", name);
        return;
    }
    wgpuSetLogCallback(
        [](WGPULogLevel native_level, WGPUStringView message, void*) {
            // Never let a throw escape the runtime's callback.
            try {
                const std::string_view text =
                    message.data
                        ? std::string_view(message.data,
                                           message.length == WGPU_STRLEN ? std::strlen(message.data) : message.length)
                        : std::string_view{};
                switch (native_level) {
                    case WGPULogLevel_Error:
                        spdlog::error("[wgpu] {}", text);
                        break;
                    case WGPULogLevel_Warn:
                        spdlog::warn("[wgpu] {}", text);
                        break;
                    case WGPULogLevel_Info:
                        spdlog::info("[wgpu] {}", text);
                        break;
                    case WGPULogLevel_Debug:
                        spdlog::debug("[wgpu] {}", text);
                        break;
                    case WGPULogLevel_Trace:
                        spdlog::trace("[wgpu] {}", text);
                        break;
                    default:
                        break;
                }
            } catch (...) {}
        },
        nullptr);
    wgpuSetLogLevel(level);
}

}  // namespace

RenderAdapterInfo RenderAdapterInfo::from_adapter(const wgpu::Adapter& adapter) {
    wgpu::AdapterInfo native;
    adapter.getInfo(&native);
    return RenderAdapterInfo{
        .vendor       = std::string(native.vendor),
        .architecture = std::string(native.architecture),
        .device       = std::string(native.device),
        .description  = std::string(native.description),
        .backend_type = native.backendType,
        .adapter_type = native.adapterType,
        .vendor_id    = native.vendorID,
        .device_id    = native.deviceID,
    };
}

std::optional<WgpuSettingsPriority> epix::render::settings_priority_from_env() noexcept {
    const char* setting = std::getenv("WGPU_SETTINGS_PRIO");
    if (!setting) return std::nullopt;
    std::string value(setting);
    std::ranges::transform(value, value.begin(),
                           [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
    if (value == "compatibility") return WgpuSettingsPriority::Compatibility;
    if (value == "functionality") return WgpuSettingsPriority::Functionality;
    if (value == "webgl2") return WgpuSettingsPriority::WebGL2;
    return std::nullopt;
}

InstanceFlags InstanceFlags::with_env() const noexcept {
    auto result             = *this;
    const auto set_from_env = [&result](Bit bit, const char* name) {
        const char* value = std::getenv(name);
        if (!value) return;
        if (std::string_view(value) == "0")
            result.bits_ &= ~static_cast<std::uint32_t>(bit);
        else
            result.bits_ |= static_cast<std::uint32_t>(bit);
    };
    set_from_env(Validation, "WGPU_VALIDATION");
    set_from_env(Debug, "WGPU_DEBUG");
    set_from_env(DiscardHalLabels, "WGPU_DISCARD_HAL_LABELS");
    set_from_env(AllowUnderlyingNoncompliantAdapter, "WGPU_ALLOW_UNDERLYING_NONCOMPLIANT_ADAPTER");
    set_from_env(GpuBasedValidation, "WGPU_GPU_BASED_VALIDATION");
    set_from_env(ValidationIndirectCall, "WGPU_VALIDATION_INDIRECT_CALL");
    return result;
}

WgpuSettings::WgpuSettings() {
    apply_env_overrides();
    if (priority == WgpuSettingsPriority::WebGL2) {
        limits.setMaxTextureDimension1D(2048)
            .setMaxTextureDimension2D(2048)
            .setMaxTextureDimension3D(256)
            .setMaxDynamicStorageBuffersPerPipelineLayout(0)
            .setMaxStorageBuffersPerShaderStage(0)
            .setMaxStorageTexturesPerShaderStage(0)
            .setMaxUniformBuffersPerShaderStage(11)
            .setMaxUniformBufferBindingSize(16ull << 10)
            .setMaxStorageBufferBindingSize(0)
            .setMaxVertexBufferArrayStride(255)
            .setMaxInterStageShaderVariables(15)
            .setMaxColorAttachments(4)
            .setMaxComputeWorkgroupStorageSize(0)
            .setMaxComputeInvocationsPerWorkgroup(0)
            .setMaxComputeWorkgroupSizeX(0)
            .setMaxComputeWorkgroupSizeY(0)
            .setMaxComputeWorkgroupSizeZ(0)
            .setMaxComputeWorkgroupsPerDimension(0);
    }
}

void WgpuSettings::apply_env_overrides() {
    if (const auto configured_backends = Backends::from_env()) backends = *configured_backends;
    if (const char* power = std::getenv("WGPU_POWER_PREF")) {
        std::string p(power);
        std::ranges::transform(p, p.begin(),
                               [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
        if (p == "low")
            power_preference = wgpu::PowerPreference::eLowPower;
        else if (p == "high")
            power_preference = wgpu::PowerPreference::eHighPerformance;
        else if (p == "none")
            power_preference = wgpu::PowerPreference::eUndefined;
    }
    if (auto configured_priority = settings_priority_from_env()) priority = *configured_priority;
    if (const char* compiler = std::getenv("WGPU_DX12_COMPILER")) {
        std::string value(compiler);
        std::ranges::transform(value, value.begin(),
                               [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
        if (value == "dxc" || value == "dynamicdxc" || value == "staticdxc")
            dx12_shader_compiler = wgpu::Dx12Compiler::eDxc;
        else if (value == "fxc" || value == "auto")
            dx12_shader_compiler = wgpu::Dx12Compiler::eFxc;
    }
    if (const char* gles = std::getenv("WGPU_GLES_MINOR_VERSION")) {
        std::string value(gles);
        std::ranges::transform(value, value.begin(),
                               [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
        if (value == "0")
            gles3_minor_version = wgpu::Gles3MinorVersion::eVersion0;
        else if (value == "1")
            gles3_minor_version = wgpu::Gles3MinorVersion::eVersion1;
        else if (value == "2")
            gles3_minor_version = wgpu::Gles3MinorVersion::eVersion2;
        else if (value == "automatic")
            gles3_minor_version = wgpu::Gles3MinorVersion::eAutomatic;
    }
    instance_flags = instance_flags.with_env();
}

Backends Backends::from_comma_list(std::string_view value) noexcept {
    Backends result = Backends::empty();
    while (!value.empty()) {
        const auto comma = value.find(',');
        auto name        = value.substr(0, comma);
        while (!name.empty() && std::isspace(static_cast<unsigned char>(name.front()))) name.remove_prefix(1);
        while (!name.empty() && std::isspace(static_cast<unsigned char>(name.back()))) name.remove_suffix(1);
        std::string normalized(name);
        std::ranges::transform(normalized, normalized.begin(),
                               [](unsigned char character) { return static_cast<char>(std::tolower(character)); });
        if (normalized == "noop")
            result = result | Noop;
        else if (normalized == "vulkan" || normalized == "vk")
            result = result | Vulkan;
        else if (normalized == "metal" || normalized == "mtl")
            result = result | Metal;
        else if (normalized == "dx12" || normalized == "d3d12")
            result = result | Dx12;
        else if (normalized == "opengl" || normalized == "gles" || normalized == "gl")
            result = result | Gl;
        else if (normalized == "webgpu")
            result = result | BrowserWebGpu;
        if (comma == std::string_view::npos) break;
        value.remove_prefix(comma + 1);
    }
    return result;
}

std::optional<Backends> Backends::from_env() noexcept {
    const char* value = std::getenv("WGPU_BACKEND");
    if (!value) return std::nullopt;
    return from_comma_list(value);
}

std::optional<std::uint32_t> epix::render::get_adreno_model(const RenderAdapterInfo& adapter_info) noexcept {
#if defined(__ANDROID__)
    constexpr std::string_view prefix = "Adreno (TM) ";
    const std::string_view name       = adapter_info.device;
    if (!name.starts_with(prefix)) return std::nullopt;
    std::uint32_t value = 0;
    bool found_digit    = false;
    for (const char character : name.substr(prefix.size())) {
        if (character < '0' || character > '9') break;
        found_digit = true;
        value       = value * 10u + static_cast<std::uint32_t>(character - '0');
    }
    return found_digit ? std::optional<std::uint32_t>{value} : std::nullopt;
#else
    (void)adapter_info;
    return std::nullopt;
#endif
}

std::optional<std::uint32_t> epix::render::get_mali_driver_version(const RenderAdapterInfo& adapter_info) noexcept {
#if defined(__ANDROID__)
    if (!adapter_info.device.contains("Mali")) return std::nullopt;
    constexpr std::string_view prefix = "v1.r";
    const auto start                  = adapter_info.description.find(prefix);
    if (start == std::string::npos) return std::nullopt;
    const auto end = adapter_info.description.find('p', start + prefix.size());
    if (end == std::string::npos) return std::nullopt;
    std::uint32_t value = 0;
    const auto digits =
        std::string_view(adapter_info.description).substr(start + prefix.size(), end - start - prefix.size());
    if (digits.empty()) return std::nullopt;
    for (const char character : digits) {
        if (character < '0' || character > '9') return std::nullopt;
        value = value * 10u + static_cast<std::uint32_t>(character - '0');
    }
    return value;
#else
    (void)adapter_info;
    return std::nullopt;
#endif
}

namespace {
void apply_extract_deferred(World& world) {
    // Scope Schedules out of World so deferred extract commands never alias resource storage.
    (void)world.resource_scope([](Schedules& schedules, World& inner_world) {
        schedules.schedule_mut(epix::extract::ExtractSchedule).apply_deferred(inner_world);
    });
}

void encode_graph(World& world) {
    const auto& read = std::as_const(world);
    const auto& root = read.resource<graph::FrameGraph>();
    if (root.node_count() == 0) return;
    auto& frame        = world.resource_mut<epix::render::detail::FrameExecution>();
    frame.graph_failed = true;
    try {
        graph::RunnerContext runner(root, read);
        if (auto result = runner.run_all(); !result) {
            spdlog::error("[render.graph] {}", graph::to_string(result.error()));
            return;
        }
        if (auto commands = runner.finish_commands(); !commands.empty()) read.resource<wgpu::Queue>().submit(commands);
        frame.graph_failed = false;
    } catch (const std::exception& error) {
        spdlog::error("[render.graph] Recording threw: {}", error.what());
    } catch (...) {
        spdlog::error("[render.graph] Recording threw an unknown exception.");
    }
}
}  // namespace

void RenderPlugin::attach(App& app) {
    app.world_mut().init_resource<RenderAssetBytesPerFrame>();
    app.add_sub_app(Render);
    auto& target = app.sub_app_mut(Render);
    target.add_plugins(extract::ExtractPlugin{});
    auto& extract_config = target.schedules().schedule_mut(extract::ExtractSchedule).default_schedule_config();
    extract_config.auto_insert_apply_deferred = false;
    extract_config.apply_final_deferred = false;
    target.add_schedule(RenderT::render_schedule());
    target.world_mut().init_resource<graph::FrameGraph>();
    target.world_mut().init_resource<phase::DrawFunctions>();
    target.world_mut().init_resource<detail::FrameExecution>();
    epix::render::detail::install_entity_lifetime(target);
    if (camera_views) {
        app.add_plugins(epix::render::camera::CameraPlugin{}, epix::render::window::WindowRenderPlugin{});
        view::detail::install_view_targets(target);
        detail::install_camera_driver(target);
    }
    target.schedule_order().insert_begin(Render);
    target.configure_sets(extract::ExtractSchedule, ecs::sets(AssetExtractionSystems{}));

    wgpu::Instance instance;
    wgpu::Adapter adapter;
    wgpu::Device device;
    wgpu::Queue queue;
    wgpu::Limits limits{};
    RenderAdapterInfo adapter_info;
    std::optional<wgpu::DeviceDescriptor> automatic_device_descriptor;

    if (auto* settings = render_creation.automatic_settings()) {
        // Bevy renderer/mod.rs:190-210 forwards backend, validation and backend
        // options to the instance. wgpu-native carries them on InstanceExtras.
        wgpu::InstanceDescriptor instance_descriptor;
        install_wgpu_log_handler();
        // Slang and explicitly authored SPIR-V both use validated ingestion.
        const std::array<wgpu::InstanceFeatureName, 1> required_instance_features{
            wgpu::InstanceFeatureName::eShaderSourceSPIRV};
        instance_descriptor.setRequiredFeatures(required_instance_features);
        instance_descriptor.setNextInChain(
            wgpu::InstanceExtras()
                .setBackends(to_instance_backend(settings->backends.value_or(Backends::all())))
                .setFlags(static_cast<wgpu::InstanceFlag>(settings->instance_flags.native_supported_bits()))
                .setDx12ShaderCompiler(settings->dx12_shader_compiler)
                .setGles3MinorVersion(settings->gles3_minor_version)
                .setGlFenceBehaviour(wgpu::GLFenceBehaviour::eNormal));
        // Native29 currently reads the creation pointer for both memory-budget
        // thresholds. Leave budgets unset until that conversion is fixed.
        instance = wgpu::createInstance(instance_descriptor);
        spdlog::debug("[render] WebGPU instance created.");
        wgpu::Surface surface = app.world()
                                    .get_resource<AnonymousSurface>()
                                    .transform([&](const AnonymousSurface& anonymous_surface) -> wgpu::Surface {
                                        return anonymous_surface.create_surface(instance);
                                    })
                                    .value_or(wgpu::Surface{});
        if (auto print_adapters = std::getenv("EPIX_PRINT_WEBGPU_ADAPTERS");
            print_adapters && print_adapters[0] != '0') {
            // enumerate all adapters
            std::size_t count = instance.enumerateAdapters(nullptr);
            std::vector<wgpu::Adapter> adapters(count);
            if (count != 0) instance.enumerateAdapters(adapters.data());
            spdlog::info("[render] Available WebGPU adapters:");
            for (const auto& adapter : adapters) {
                wgpu::AdapterInfo adapterInfo;
                adapter.getInfo(&adapterInfo);
                spdlog::info("  vender={}, architecture={}, device={}, description={}",
                             std::string_view(adapterInfo.vendor), std::string_view(adapterInfo.architecture),
                             std::string_view(adapterInfo.device), std::string_view(adapterInfo.description));
            }
        }
        // Adapter selection honors WgpuSettings (Bevy renderer/mod.rs:243-279):
        // WGPU_ADAPTER_NAME env > settings.adapter_name -> enumerate + substring
        // match; otherwise requestAdapter with the configured power preference,
        // backend and fallback flag.
        std::optional<std::string> desired_adapter_name = settings->adapter_name;
        if (const char* env_name = std::getenv("WGPU_ADAPTER_NAME"); env_name && env_name[0] != '\0') {
            desired_adapter_name = std::string(env_name);
        }
        const bool force_fallback_adapter = [](bool configured) {
            const char* value = std::getenv("WGPU_FORCE_FALLBACK_ADAPTER");
            if (!value) return configured;
            const std::string_view override_value(value);
            // Mirrors Bevy: every non-empty value other than `0` and `false`
            // enables fallback-adapter selection.
            return !(override_value.empty() || override_value == "0" || override_value == "false");
        }(settings->force_fallback_adapter);
        if (desired_adapter_name.has_value()) {
            std::size_t count = instance.enumerateAdapters(nullptr);
            std::vector<wgpu::Adapter> adapters(count);
            if (count != 0) instance.enumerateAdapters(adapters.data());
            std::string needle = *desired_adapter_name;
            std::ranges::transform(needle, needle.begin(),
                                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            for (auto& candidate : adapters) {
                wgpu::AdapterInfo info;
                candidate.getInfo(&info);
                if (surface) {
                    wgpu::SurfaceCapabilities capabilities;
                    if (surface.getCapabilities(candidate, &capabilities) != wgpu::Status::eSuccess ||
                        capabilities.formats.empty())
                        continue;
                }
                std::string device(info.device);
                std::ranges::transform(device, device.begin(),
                                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (device.find(needle) != std::string::npos) {
                    adapter = candidate;
                    break;
                }
            }
        }
        if (!adapter) {
            adapter = instance.requestAdapter(
                wgpu::RequestAdapterOptions()
                    .setCompatibleSurface(surface)
                    .setPowerPreference(settings->power_preference)
                    .setForceFallbackAdapter(force_fallback_adapter ? wgpu::Bool(true) : wgpu::Bool(false)));
        }
        surface = nullptr;  // release the temporary surface
        app.world_mut().remove_resource<AnonymousSurface>();
        if (!adapter) {
            throw std::runtime_error("Failed to request WebGPU adapter");
        }
        // show info about acquired adapter
        {
            wgpu::AdapterInfo adapterInfo;
            adapter.getInfo(&adapterInfo);
            spdlog::info("[render] Acquired WebGPU adapter: backend={}, vendor={}, architecture={}, "
                         "device={}, description={}",
                         wgpu::to_string(adapterInfo.backendType), std::string_view(adapterInfo.vendor),
                         std::string_view(adapterInfo.architecture),
                         std::string_view(adapterInfo.device), std::string_view(adapterInfo.description));
        }
        adapter_info = RenderAdapterInfo::from_adapter(adapter);

        // Bevy's Functionality priority starts from every feature/limit supported
        // by the selected adapter. Compatibility starts from the WebGPU defaults.
        std::vector<wgpu::FeatureName> required_features;
        wgpu::Limits required_limits = settings->limits;
        auto native_limits = resolved_native_limits(required_limits);
        if (settings->priority == WgpuSettingsPriority::Functionality) {
            wgpu::SupportedFeatures supported_features;
            adapter.getFeatures(&supported_features);
            required_features.assign(supported_features.features.begin(), supported_features.features.end());
            if (adapter_info.adapter_type == wgpu::AdapterType::eDiscreteGPU) {
                std::erase(required_features, wgpu::FeatureName(wgpu::NativeFeature::eMappablePrimaryBuffers));
            }
            // The runtime refuses experimental features unless the instance opted
            // into them and exposes no switch for that, so the adapter's
            // experimental entries are not auto-requested; they remain available
            // through WgpuSettings::features once it does.
            std::erase_if(required_features, [](wgpu::FeatureName feature) {
                return feature == wgpu::FeatureName(wgpu::NativeFeature::eRayQuery) ||
                       feature == wgpu::FeatureName(wgpu::NativeFeature::eCooperativeMatrix);
            });
            wgpu::Limits supported_limits;
            supported_limits.setNextInChain(wgpu::NativeLimits{});
            if (adapter.getLimits(&supported_limits) == wgpu::Status::eSuccess) {
                required_limits = supported_limits;
                // A queried UINT32_MAX can be a real unbounded maximum. Keep
                // it until constraints are applied; only settings inherit defaults.
                if (const auto queried = native_limits_from_chain(supported_limits)) native_limits = *queried;
            }
        }
        if (settings->disabled_features.has_value()) {
            for (const auto feature : *settings->disabled_features) std::erase(required_features, feature);
        }
        // Apply configured features after disabled_features, as Bevy does. Its
        // default is TextureAdapterSpecificFormatFeatures, which intentionally
        // remains enabled even when that feature appears in disabled_features.
        required_features.insert(required_features.end(), settings->features.begin(), settings->features.end());
        std::ranges::sort(required_features, {},
                          [](const wgpu::FeatureName feature) { return static_cast<std::uint32_t>(feature); });
        required_features.erase(std::unique(required_features.begin(), required_features.end()),
                                required_features.end());
        if (settings->constrained_limits.has_value()) {
            required_limits = constrain_limits(required_limits, *settings->constrained_limits);
            if (const auto constraints = native_limits_from_chain(*settings->constrained_limits)) {
                constrain_native_limits(native_limits, *constraints);
            }
        }
        automatic_device_descriptor =
            wgpu::DeviceDescriptor()
                .setDefaultQueue(wgpu::QueueDescriptor().setLabel("Render Queue"))
                .setRequiredFeatures(required_features)
                .setDeviceLostCallbackInfo(
                    wgpu::DeviceLostCallbackInfo()
                        // `mode` is not optional: a callback
                        // registered without a dispatchable
                        // `WGPUCallbackMode` is never invoked, which
                        // is why this handler had never fired for a
                        // lost device. The uncaptured-error handler
                        // needs no mode because that callback is not
                        // future-backed.
                        .setMode(wgpu::CallbackMode::eAllowSpontaneous)
                        .setCallback(
                            [](wgpu::Device const& device, wgpu::DeviceLostReason reason, wgpu::StringView message) {
                                (void)device;
                                // Report the reason first, and never let
                                // anything here escape: this runs inside the
                                // runtime's callback, where an exception
                                // replaces the real reason with an
                                // unrelated crash. Both the `StringView`
                                // conversion and the stacktrace capture
                                // have been seen to throw.
                                try {
                                    std::stacktrace stack = std::stacktrace::current();
                                    spdlog::error("WebGPU Device lost: reason={}, {}, with stack:\n{}",
                                                  wgpu::to_string(reason), std::string_view(message), stack);
                                } catch (const std::exception& e) {
                                    spdlog::error("WebGPU Device lost (message conversion failed: {})", e.what());
                                } catch (...) {
                                    spdlog::error("WebGPU Device lost (message conversion failed)");
                                }
                            }))
                .setUncapturedErrorCallbackInfo(wgpu::UncapturedErrorCallbackInfo().setCallback(
                    [](wgpu::Device const& device, wgpu::ErrorType type, wgpu::StringView message) {
                        // Report the wgpu message first, and never let anything in
                        // this handler escape: an exception thrown here (the
                        // stacktrace capture and its formatting have both been seen
                        // to throw `Bad optional access`) replaces the real
                        // validation error with an unrelated crash, which is how a
                        // pipeline-creation failure ends up reported as a render
                        // system error. Note that the `StringView` conversion itself
                        // can throw (`Bad optional access` on an empty view), so it
                        // must be inside the guard too — leaving it outside defeated
                        // this handler entirely.
                        (void)device;
                        (void)type;
                        try {
                            const std::string_view text(message);
                            std::stacktrace stack = std::stacktrace::current();
                            spdlog::error("WebGPU Uncaptured error: {}, with stack:\n{}", text, stack);
                        } catch (const std::exception& e) {
                            spdlog::error("WebGPU Uncaptured error (message conversion failed: {})", e.what());
                        } catch (...) {
                            spdlog::error("WebGPU Uncaptured error (message conversion failed)");
                        }
                    }));
        if (settings->device_label.has_value()) {
            automatic_device_descriptor->setLabel(wgpu::StringView(*settings->device_label));
        }
        // Keep the native fields alongside the selected and constrained core limits.
        required_limits.setNextInChain(native_limits);
        automatic_device_descriptor->setRequiredLimits(required_limits);
        device = adapter.requestDevice(*automatic_device_descriptor);
        spdlog::debug("[render] WebGPU device created.");
        device.getLimits(&limits);
        queue = device.getQueue();
    } else {
        const auto& resources = *render_creation.manual_resources();
        if (!resources.instance || !resources.adapter || !resources.device || !resources.queue) {
            throw std::runtime_error("RenderCreation::manual requires non-null instance, adapter, device, and queue");
        }
        instance = resources.instance.clone();
        adapter  = resources.adapter.clone();
        device   = resources.device.clone();
        queue    = resources.queue.clone();
        device.getLimits(&limits);
        adapter_info =
            resources.adapter_info.device.empty() ? RenderAdapterInfo::from_adapter(adapter) : resources.adapter_info;
        app.world_mut().remove_resource<AnonymousSurface>();
        spdlog::debug("[render] Using manually supplied WebGPU resources.");
    }
    app.world_mut().insert_resource(instance.clone());
    app.world_mut().insert_resource(adapter.clone());
    app.world_mut().insert_resource(adapter_info);
    app.world_mut().insert_resource(device.clone());
    app.world_mut().insert_resource(queue.clone());
    app.world_mut().insert_resource(limits);
    // Keep the automatic descriptor alive because it owns the callback
    // storage. For manual creation, the embedding application owns it.
    if (automatic_device_descriptor) {
        app.world_mut().insert_resource(std::move(*automatic_device_descriptor));
    }
    app.world_mut().insert_resource(PipelineServer(device.clone(), synchronous_pipeline_compilation));

    // Bevy initialize_render_app inserts a clone of AssetServer into the
    // render world so RenderStartup systems can resolve ShaderRef::Path.
    const auto asset_server = app.world().resource<assets::AssetServer>();
    app.sub_app_mut(Render).then([&, asset_server](App& render_app) {
        render_app.world_mut().insert_resource(asset_server);
        render_app.world_mut().insert_resource(instance.clone());
        render_app.world_mut().insert_resource(adapter.clone());
        render_app.world_mut().insert_resource(adapter_info);
        render_app.world_mut().insert_resource(device.clone());
        render_app.world_mut().insert_resource(queue.clone());
        render_app.world_mut().insert_resource(limits);
        render_app.world_mut().insert_resource(render_resource::TextureCache{device.clone()});
        render_app.world_mut().init_resource<RenderAssetBytesPerFrameLimiter>();
        render_app.world_mut().insert_resource(PipelineServer(device.clone(), synchronous_pipeline_compilation));

        auto begin_graph_frame = [](ResMut<detail::FrameExecution> frame, ResMut<graph::FrameGraph> graph) {
            // If the previous schedule skipped Cleanup, retire its transient nodes before Queue reuses labels.
            if (frame->needs_retirement) graph->clear_transient_nodes();
            frame->needs_retirement = true;
            frame->graph_failed = false;
        };
        auto prepare_recording = [](World& world) {
            if (auto root = world.get_resource_mut<graph::FrameGraph>()) root->get().prepare(world);
            if (auto registry = world.get_resource_mut<phase::DrawFunctions>()) registry->get().prepare(world);
        };
        auto retire_graph_frame = [](ResMut<detail::FrameExecution> frame, ResMut<graph::FrameGraph> graph) {
            graph->clear_transient_nodes();
            frame->needs_retirement = false;
        };

        render_app
            .add_systems(extract::ExtractSchedule, into(extract_render_asset_bytes_per_frame))
            .add_systems(extract::ExtractSchedule, into(PipelineServer::extract_shaders))
            .add_systems(Render, into(apply_extract_deferred)
                                     .before(RenderSystems::Begin)
                                     .set_name("apply extract commands"))
            .add_systems(Render, into(PipelineServer::process_pipeline_system)
                                     .after(RenderSystems::Queue)
                                     .before(RenderSystems::Prepare)
                                     .set_name("process pipelines"))
            .add_systems(Render, into(begin_graph_frame).in_set(RenderSystems::Begin).set_name("begin frame graph"))
            .add_systems(Render, into(prepare_recording)
                                     .after(RenderSystems::Prepare)
                                     .before(RenderSystems::Encode)
                                     .set_name("prepare frame graph and draws"))
            .add_systems(Render, into(encode_graph).in_set(RenderSystems::Encode).set_name("run frame graph"))
            .add_systems(Render, into(retire_graph_frame)
                                     .in_set(RenderSystems::Cleanup)
                                     .set_name("retire transient graph nodes"))
            .add_systems(Render, into(reset_render_asset_bytes_per_frame).in_set(RenderSystems::Cleanup))
            .add_systems(Render, into([](ResMut<render_resource::TextureCache> textures) { textures->end_frame(); })
                                     .after(RenderSystems::Cleanup)
                                     .set_name("release cached textures"))
            .add_systems(Render, into([](Res<wgpu::Device> dev) { dev->poll(false); })
                                     .in_set(RenderSystems::Cleanup)
                                     .set_name("device poll"));
    });

    app.add_systems(app::Last, into(PipelineServer::sync_main_world_shaders, PipelineServer::process_pipeline_system)
                                   .chain()
                                   .after(assets::AssetSystems::WriteEvents)
                                   .set_names(std::array{"sync main pipeline shaders", "process main pipeline"}));

    app.add_plugins(shader::ShaderPlugin{});
    if (camera_views) view::detail::install_view_uniforms(app, target);
}
void RenderPlugin::detach(App&) noexcept {}
