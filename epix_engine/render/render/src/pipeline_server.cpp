
#include <spdlog/spdlog.h>

#include <epix/app.hpp>
#include <epix/render/pipeline_server.hpp>

using namespace epix::shader;
using namespace epix::ecs;
using namespace epix::app;

namespace epix::render {

namespace {

using Clock = std::chrono::steady_clock;

constexpr auto k_recoverable_shader_error_log_timeout            = std::chrono::seconds(2);
constexpr std::size_t k_recoverable_shader_error_log_retry_count = 120;

void note_recoverable_shader_error(PipelineStateRecoverableShaderError& state,
                                   shader::CachedPipelineId id,
                                   std::string_view pipeline_name) {
    if (state.logged) {
        return;
    }

    const auto elapsed = Clock::now() - state.first_seen;
    if (elapsed < k_recoverable_shader_error_log_timeout &&
        state.repeat_count < k_recoverable_shader_error_log_retry_count) {
        return;
    }

    spdlog::error("[render.pipeline] Shader still waiting for pipeline id={}, name='{}' after {:.3f}s ({} retries): {}",
                  id.get(), pipeline_name, std::chrono::duration<double>(elapsed).count(), state.repeat_count,
                  state.signature);
    state.logged = true;
}

PipelineStateRecoverableShaderError make_recoverable_shader_error_state(
    const ShaderCacheError& shader_error, const std::optional<PipelineStateRecoverableShaderError>& previous_state) {
    auto state = PipelineStateRecoverableShaderError{
        .error        = shader_error,
        .signature    = shader_error.message(),
        .first_seen   = Clock::now(),
        .repeat_count = 1,
        .logged       = false,
    };

    if (previous_state.has_value() && previous_state->signature == state.signature) {
        state.first_seen   = previous_state->first_seen;
        state.repeat_count = previous_state->repeat_count + 1;
        state.logged       = previous_state->logged;
    }

    return state;
}

struct ResolvedPipelineLayout {
    wgpu::PipelineLayout layout;
    std::vector<wgpu::BindGroupLayout> bind_group_layouts;
};

std::expected<ResolvedPipelineLayout, PipelineError> resolve_pipeline_layout(
    const wgpu::Device& device,
    BindGroupLayoutCache& bind_group_layout_cache,
    LayoutCache& layout_cache,
    PipelineLayoutPolicy policy,
    std::span<const std::optional<BindGroupLayoutDescriptor>> layout_overrides,
    std::span<const PushConstantRange> push_constant_ranges,
    const std::shared_ptr<const ShaderInterface>& interface,
    std::span<const shader::EntryPointId> active_entries) {
    ResolvedPipelineLayout resolved;

    if (policy == PipelineLayoutPolicy::Native) {
        if (!layout_overrides.empty()) {
            resolved.bind_group_layouts.reserve(layout_overrides.size());
            for (const auto& opt_desc : layout_overrides) {
                resolved.bind_group_layouts.push_back(
                    bind_group_layout_cache.get(device, opt_desc ? *opt_desc : BindGroupLayoutDescriptor{}));
            }
        }
        if (!resolved.bind_group_layouts.empty() || !push_constant_ranges.empty()) {
            resolved.layout = layout_cache.get(device, resolved.bind_group_layouts, push_constant_ranges);
        }
        return resolved;
    }

    if (!interface || active_entries.empty()) {
        return std::unexpected(PipelineError::IncompatibleReflectedLayout);
    }

    struct ReflectedBinding {
        shader::BindingView view;
        wgpu::ShaderStage stages = wgpu::ShaderStage::eNone;
    };
    std::vector<ReflectedBinding> active_bindings;
    for (const auto ep_id : active_entries) {
        if (ep_id.index >= interface->entry_count()) {
            return std::unexpected(PipelineError::IncompatibleReflectedLayout);
        }
        const auto ep         = (*interface)[ep_id];
        const auto stage_flag = ep.stage();
        for (const auto bv : ep.active_bindings()) {
            auto it = std::ranges::find_if(active_bindings,
                                           [&](const ReflectedBinding& item) { return item.view.id() == bv.id(); });
            if (it != active_bindings.end()) {
                it->stages |= stage_flag;
            } else {
                active_bindings.push_back(ReflectedBinding{bv, stage_flag});
            }
        }
    }
    std::ranges::sort(active_bindings,
                      [](const ReflectedBinding& lhs, const ReflectedBinding& rhs) { return lhs.view.id() < rhs.view.id(); });

    std::size_t num_sets = 0;
    for (const auto& rb : active_bindings) {
        num_sets = std::max(num_sets, static_cast<std::size_t>(rb.view.set()) + 1);
    }
    for (std::size_t s = 0; s < layout_overrides.size(); ++s) {
        if (layout_overrides[s].has_value()) {
            num_sets = std::max(num_sets, s + 1);
        }
    }

    resolved.bind_group_layouts.reserve(num_sets);
    std::size_t cursor = 0;
    for (std::uint32_t s = 0; s < num_sets; ++s) {
        std::size_t end = cursor;
        while (end < active_bindings.size() && active_bindings[end].view.set() == s) {
            ++end;
        }
        if (s < layout_overrides.size() && layout_overrides[s].has_value()) {
            resolved.bind_group_layouts.push_back(bind_group_layout_cache.get(device, *layout_overrides[s]));
        } else {
            BindGroupLayoutDescriptor synth_desc;
            synth_desc.entries.reserve(end - cursor);
            for (std::size_t i = cursor; i < end; ++i) {
                auto entry = active_bindings[i].view.to_layout_entry(active_bindings[i].stages);
                if (!entry) {
                    return std::unexpected(PipelineError::IncompatibleReflectedLayout);
                }
                synth_desc.entries.push_back(*entry);
            }
            resolved.bind_group_layouts.push_back(bind_group_layout_cache.get(device, synth_desc));
        }
        cursor = end;
    }

    resolved.layout = layout_cache.get(device, resolved.bind_group_layouts, push_constant_ranges);
    return resolved;
}

}  // namespace

std::expected<wgpu::ShaderModule, ShaderCacheError> load_module(const wgpu::Device& device,
                                                                const ShaderCacheSource& source,
                                                                ValidateShader validate_shader) {
    wgpu::ShaderModuleDescriptor desc;
    if (std::holds_alternative<ShaderCacheSource::Wgsl>(source.data)) {
        const auto& code = std::get<ShaderCacheSource::Wgsl>(source.data).source;
        desc.setNextInChain(wgpu::ShaderSourceWGSL().setCode(wgpu::StringView(std::string_view(code))));
    } else {
        // SPIR-V moved from its own descriptor and entry point to a chained
        // `ShaderSourceSPIRV` on the ordinary shader-module descriptor, which the
        // runtime now validates through naga before the backend sees it.
        const auto& bytes = std::get<ShaderCacheSource::SpirV>(source.data).bytes;
        desc.setNextInChain(wgpu::ShaderSourceSPIRV()
                                .setCode(reinterpret_cast<const std::uint32_t*>(bytes.data()))
                                .setCodeSize(static_cast<std::uint32_t>(bytes.size() / sizeof(std::uint32_t))));
    }

    // Native WebGPU may return a non-null error handle. Collect its validation
    // error before the cache can pass that handle to pipeline creation, as in
    // Bevy's load_module. Callback ownership also covers deferred completion.
    auto validation = std::make_shared<std::promise<std::optional<std::string>>>();
    auto result = validation->get_future();
    auto callback = wgpu::PopErrorScopeCallbackInfo()
        .setMode(wgpu::CallbackMode::eAllowSpontaneous)
        .setCallback(wgpu::PopErrorScopeCallback(
            [validation](wgpu::PopErrorScopeStatus status, wgpu::ErrorType type, wgpu::StringView message) {
                if (status != wgpu::PopErrorScopeStatus::eSuccess) {
                    validation->set_value(std::format("WebGPU popErrorScope failed: {}", wgpu::to_string(status)));
                } else if (type != wgpu::ErrorType::eNoError) {
                    validation->set_value(std::string(std::string_view(message)));
                } else {
                    validation->set_value(std::nullopt);
                }
            }));
    device.pushErrorScope(wgpu::ErrorFilter::eValidation);
    auto module = validate_shader == ValidateShader::Enabled
        ? device.createShaderModule(desc)
        : device.createShaderModuleTrusted(desc, wgpu::ShaderRuntimeChecks::eNone);
    device.popErrorScope(std::move(callback));

    // Match Bevy's now_or_never: native errors are immediate; asynchronous
    // implementations do not block the pipeline worker waiting for events.
    if (result.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        if (auto error = result.get()) {
            return std::unexpected(ShaderCacheError::create_module_failed(std::move(*error)));
        }
    }
    if (!module) return std::unexpected(ShaderCacheError::create_module_failed("WebGPU createShaderModule failed"));
    return module;
}

PipelineServer::PipelineServer(wgpu::Device device, bool synchronous_pipeline_compilation)
    : layout_cache(std::make_shared<utils::Mutex<LayoutCache>>()),
      shader_cache(std::make_shared<utils::Mutex<ShaderCache>>(device, load_module)),
      bind_group_layout_cache(std::make_shared<utils::Mutex<BindGroupLayoutCache>>()),
      device(std::move(device)),
      pipeline_create_task_pool(std::make_unique<BS::thread_pool<BS::tp::none>>(std::thread::hardware_concurrency())),
      synchronous_pipeline_compilation(synchronous_pipeline_compilation) {
    // Queue/descriptor-only clients may construct a server without a device;
    // do not query native limits until there is an actual device to describe.
    if (this->device) {
        wgpu::Limits limits{};
        this->device.getLimits(&limits);
        global_defines_.insert_or_assign(
            "AVAILABLE_STORAGE_BUFFER_BINDINGS",
            ShaderSpecialization::define(limits.maxStorageBuffersPerShaderStage));
        this->shader_cache->lock()->set_global_defines(global_defines_);
    }
}

wgpu::BindGroupLayout PipelineServer::get_bind_group_layout(const BindGroupLayoutDescriptor& descriptor) const {
    // Bevy keeps the interning cache private to the pipeline cache and exposes
    // only this accessor (`pipeline_cache.rs:211-220` and its callers).
    return bind_group_layout_cache->lock()->get(device, descriptor);
}

auto PipelineServer::get_render_pipeline_state(CachedRenderPipelineId id) const noexcept
    -> std::optional<std::reference_wrapper<const CachedPipelineState>> {
    if (pipelines.size() <= id.get()) {
        return std::nullopt;
    }
    return std::cref(pipelines[id.get()].state);
}
auto PipelineServer::get_compute_pipeline_state(CachedComputePipelineId id) const noexcept
    -> std::optional<std::reference_wrapper<const CachedPipelineState>> {
    if (pipelines.size() <= id.get()) {
        return std::nullopt;
    }
    return std::cref(pipelines[id.get()].state);
}
auto PipelineServer::get_render_pipeline_descriptor(CachedRenderPipelineId id) const noexcept
    -> std::optional<std::reference_wrapper<const RenderPipelineDescriptor>> {
    if (pipelines.size() <= id.get()) {
        return std::nullopt;
    }
    if (const auto* descriptor = std::get_if<RenderPipelineDescriptor>(pipelines[id.get()].descriptor.get())) {
        return std::cref(*descriptor);
    }
    return std::nullopt;
}
auto PipelineServer::get_compute_pipeline_descriptor(CachedComputePipelineId id) const noexcept
    -> std::optional<std::reference_wrapper<const ComputePipelineDescriptor>> {
    if (pipelines.size() <= id.get()) {
        return std::nullopt;
    }
    if (const auto* descriptor = std::get_if<ComputePipelineDescriptor>(pipelines[id.get()].descriptor.get())) {
        return std::cref(*descriptor);
    }
    return std::nullopt;
}
auto PipelineServer::get_render_pipeline(CachedRenderPipelineId id) const noexcept
    -> std::expected<std::reference_wrapper<const RenderPipeline>, GetPipelineError> {
    if (pipelines.size() <= id.get()) {
        if (new_pipelines.lock()->size() > (id.get() - pipelines.size())) {
            return std::unexpected(GetPipelineNotReady{});
        }
        return std::unexpected(GetPipelineInvalidId{});
    }
    const auto& state = pipelines[id.get()].state;
    if (std::holds_alternative<Pipeline>(state)) {
        const Pipeline& pipeline = std::get<Pipeline>(state);
        if (std::holds_alternative<RenderPipeline>(pipeline)) {
            return std::cref(std::get<RenderPipeline>(pipeline));
        }
        return std::unexpected(PipelineServerError{PipelineError::CreationFailure});  // wrong pipeline type
    }
    if (std::holds_alternative<PipelineServerError>(state)) {
        return std::unexpected(std::get<PipelineServerError>(state));
    }
    return std::unexpected(GetPipelineNotReady{});
}
auto PipelineServer::get_compute_pipeline(CachedComputePipelineId id) const noexcept
    -> std::expected<std::reference_wrapper<const ComputePipeline>, GetPipelineError> {
    if (pipelines.size() <= id.get()) {
        if (new_pipelines.lock()->size() > (id.get() - pipelines.size())) {
            return std::unexpected(GetPipelineNotReady{});
        }
        return std::unexpected(GetPipelineInvalidId{});
    }
    const auto& state = pipelines[id.get()].state;
    if (std::holds_alternative<Pipeline>(state)) {
        const Pipeline& pipeline = std::get<Pipeline>(state);
        if (std::holds_alternative<ComputePipeline>(pipeline)) {
            return std::cref(std::get<ComputePipeline>(pipeline));
        }
        return std::unexpected(PipelineServerError{PipelineError::CreationFailure});
    }
    if (std::holds_alternative<PipelineServerError>(state)) {
        return std::unexpected(std::get<PipelineServerError>(state));
    }
    return std::unexpected(GetPipelineNotReady{});
}
CachedRenderPipelineId PipelineServer::queue_render_pipeline(RenderPipelineDescriptor descriptor) const {
    auto shared_descriptor = std::make_shared<const PipelineDescriptor>(std::move(descriptor));
    auto queued_pipelines = new_pipelines.lock();
    CachedRenderPipelineId id{static_cast<std::uint64_t>(pipelines.size() + queued_pipelines->size())};
    queued_pipelines->push_back(CachedPipeline{std::move(shared_descriptor), PipelineStateQueued{}});
    return id;
}
CachedComputePipelineId PipelineServer::queue_compute_pipeline(ComputePipelineDescriptor descriptor) const {
    auto shared_descriptor = std::make_shared<const PipelineDescriptor>(std::move(descriptor));
    auto queued_pipelines = new_pipelines.lock();
    CachedComputePipelineId id{static_cast<std::uint64_t>(pipelines.size() + queued_pipelines->size())};
    queued_pipelines->push_back(CachedPipeline{std::move(shared_descriptor), PipelineStateQueued{}});
    return id;
}
void PipelineServer::block_on_pipeline(std::uint64_t raw_id) {
    // Only an id that has not yet entered the processed vector requires a queue
    // pass; only a creating task is synchronously joined. This is safe because
    // this resource has one owning world.
    if (pipelines.size() <= raw_id) {
        process_queue();
    }
    if (pipelines.size() <= raw_id) {
        return;
    }
    auto& state = pipelines[raw_id].state;
    if (auto* creating = std::get_if<PipelineStateCreating>(&state)) {
        auto result = creating->get();
        state       = result ? CachedPipelineState{std::move(*result)} : CachedPipelineState{std::move(result.error())};
        if (std::holds_alternative<Pipeline>(state)) {
            waiting_pipelines_.erase(raw_id);
        }
    }
}
void PipelineServer::block_on_render_pipeline(CachedRenderPipelineId id) { block_on_pipeline(id.get()); }
void PipelineServer::block_on_compute_pipeline(CachedComputePipelineId id) { block_on_pipeline(id.get()); }
void PipelineServer::set_shader(assets::AssetId<Shader> id, Shader shader) {
    // TODO: MSVC partial specialization workaround - cast AssetId<T> to UntypedAssetId
    spdlog::debug("[render.pipeline] Setting shader '{}' (path: {}).", assets::UntypedAssetId(id),
                  shader.path.string());
    auto shader_cache       = this->shader_cache->lock();
    auto affected_pipelines = shader_cache->set_shader(id, std::move(shader));
    for (shader::CachedPipelineId pipeline_id : affected_pipelines) {
        pipelines[pipeline_id].state = PipelineStateQueued{};
        waiting_pipelines_.insert(pipeline_id);
    }
}
void PipelineServer::remove_shader(assets::AssetId<Shader> id) {
    spdlog::debug("[render.pipeline] Removing shader '{}'.", assets::UntypedAssetId(id));
    auto shader_cache       = this->shader_cache->lock();
    auto affected_pipelines = shader_cache->remove(id);
    for (shader::CachedPipelineId pipeline_id : affected_pipelines) {
        pipelines[pipeline_id].state = PipelineStateQueued{};
        waiting_pipelines_.insert(pipeline_id);
    }
}

void PipelineServer::process_queue() {
    auto waiting_pipelines = std::move(waiting_pipelines_);
    {
        auto queued_pipelines = std::move(*new_pipelines.lock());
        if (!queued_pipelines.empty()) {
            spdlog::debug("[render.pipeline] Processing {} new pipelines.", queued_pipelines.size());
        }
        for (auto&& pipeline : queued_pipelines) {
            shader::CachedPipelineId id = static_cast<shader::CachedPipelineId>(pipelines.size());
            pipelines.push_back(std::move(pipeline));
            waiting_pipelines.insert(id);
        }
    }
    for (auto id : waiting_pipelines) {
        // processing pipeline
        process_pipeline(pipelines[id], id);
    }
}

void PipelineServer::process_pipeline(CachedPipeline& cached_pipeline, shader::CachedPipelineId id) {
    auto schedule_creation = [&](auto task) {
        if (synchronous_pipeline_compilation) {
            auto result           = task();
            cached_pipeline.state = result ? CachedPipelineState{std::move(result.value())}
                                           : CachedPipelineState{std::move(result.error())};
        } else {
            cached_pipeline.state = PipelineStateCreating{pipeline_create_task_pool->submit_task(std::move(task))};
        }
    };
    auto create_render_pipeline = [&](const RenderPipelineDescriptor& queued) {
        auto task = [device = this->device,
                     source = std::shared_ptr<const RenderPipelineDescriptor>(cached_pipeline.descriptor, &queued),
                     layout_cache_ptr = layout_cache,
                     bind_group_layout_cache_ptr = bind_group_layout_cache, shader_cache_ptr = shader_cache,
                     id]() mutable -> std::expected<Pipeline, PipelineServerError> {
            const auto& descriptor = *source;
            wgpu::RenderPipelineDescriptor pipelineDesc;
            wgpu::ShaderModule vertex_module;
            std::optional<wgpu::ShaderModule> fragment_module;
            std::shared_ptr<const ShaderInterface> interface;
            std::optional<shader::EntryPointId> vertex_entry;
            std::optional<shader::EntryPointId> fragment_entry;
            {
                auto shader_cache  = shader_cache_ptr->lock();
                const auto vs_name = descriptor.vertex.entry_point.value_or("main");
                auto vertex_opt    = shader_cache->get(id, descriptor.vertex.shader,
                                                       descriptor.vertex.specialization, vs_name);
                if (!vertex_opt) return std::unexpected(vertex_opt.error());
                vertex_module                 = std::move(vertex_opt->module);
                const ShaderInterface* common = vertex_opt->interface ? &vertex_opt->interface->get() : nullptr;
                if (descriptor.fragment) {
                    const auto fs_name = descriptor.fragment->entry_point.value_or("main");
                    auto fragment_opt  = shader_cache->get(id, descriptor.fragment->shader,
                                                           descriptor.fragment->specialization, fs_name);
                    if (!fragment_opt) return std::unexpected(fragment_opt.error());
                    fragment_module = std::move(fragment_opt->module);
                    const ShaderInterface* fragment =
                        fragment_opt->interface ? &fragment_opt->interface->get() : nullptr;
                    if (common != fragment) {
                        if (descriptor.layout_policy == PipelineLayoutPolicy::Reflected && common && fragment) {
                            if (auto merged = ShaderInterface::merge_disjoint(*common, vs_name, *fragment, fs_name)) {
                                interface = std::make_shared<const ShaderInterface>(std::move(*merged));
                            }
                        }
                        common = nullptr;
                    }
                }
                // Copy under the cache lock so neither the GPU task nor ShaderArguments borrows cache storage.
                if (common) interface = std::make_shared<const ShaderInterface>(*common);
                if (interface) {
                    if (auto found = interface->entry(vs_name)) vertex_entry = found->id();
                    if (descriptor.fragment) {
                        const auto fs_name = descriptor.fragment->entry_point.value_or("main");
                        if (auto found = interface->entry(fs_name)) fragment_entry = found->id();
                    }
                }
            }
            if (descriptor.layout_policy == PipelineLayoutPolicy::Reflected &&
                (!interface || !vertex_entry || (descriptor.fragment && !fragment_entry))) {
                return std::unexpected(PipelineError::IncompatibleReflectedLayout);
            }
            std::vector<shader::EntryPointId> active_entries;
            if (vertex_entry) active_entries.push_back(*vertex_entry);
            if (fragment_entry) active_entries.push_back(*fragment_entry);

            ResolvedPipelineLayout resolved_layout;
            {
                auto bind_group_layout_cache = bind_group_layout_cache_ptr->lock();
                auto layout_cache            = layout_cache_ptr->lock();
                auto resolved                = resolve_pipeline_layout(
                    device, *bind_group_layout_cache, *layout_cache, descriptor.layout_policy, descriptor.layouts,
                    descriptor.push_constant_ranges, interface, active_entries);
                if (!resolved) return std::unexpected(resolved.error());
                resolved_layout = std::move(*resolved);
            }
            pipelineDesc.setLabel(std::string_view(descriptor.label));
            pipelineDesc.setLayout(resolved_layout.layout);
            // Convert engine VertexBufferLayout entries into native wgpu descriptors.
            std::vector<wgpu::VertexBufferLayout> wgpu_vertex_buffers;
            wgpu_vertex_buffers.reserve(descriptor.vertex.buffers.size());
            for (const auto& buffer : descriptor.vertex.buffers) {
                std::vector<wgpu::VertexAttribute> attributes;
                attributes.reserve(buffer.attributes.size());
                for (const auto& attribute : buffer.attributes) {
                    attributes.push_back(wgpu::VertexAttribute()
                                             .setFormat(attribute.format)
                                             .setOffset(attribute.offset)
                                             .setShaderLocation(attribute.shader_location));
                }
                wgpu_vertex_buffers.push_back(wgpu::VertexBufferLayout()
                                                  .setArrayStride(buffer.array_stride)
                                                  .setStepMode(buffer.step_mode)
                                                  .setAttributes(attributes));
            }
            pipelineDesc.setVertex(
                wgpu::VertexState()
                    .setModule(vertex_module)
                    .setBuffers(wgpu_vertex_buffers)
                    .setEntryPoint(descriptor.vertex.entry_point.transform([](auto&& s) { return std::string_view(s); })
                                       .value_or(std::string_view("main"))));
            pipelineDesc.setPrimitive(descriptor.primitive);
            if (descriptor.depth_stencil) pipelineDesc.setDepthStencil(*descriptor.depth_stencil);
            pipelineDesc.setMultisample(descriptor.multisample);
            if (descriptor.fragment)
                pipelineDesc.setFragment(wgpu::FragmentState()
                                             .setModule(*fragment_module)
                                             .setTargets(descriptor.fragment->targets)
                                             .setEntryPoint(descriptor.fragment->entry_point
                                                                .transform([](auto&& s) { return std::string_view(s); })
                                                                .value_or(std::string_view("main"))));
            auto pipeline = device.createRenderPipeline(pipelineDesc);
            if (!pipeline) {
                spdlog::error(
                    "[render] Failed to create render pipeline '{}'",
                    descriptor.label.empty() ? std::string_view("<unnamed>") : std::string_view(descriptor.label));
                return std::unexpected(PipelineError::CreationFailure);
            }
            return Pipeline{RenderPipeline(std::move(pipeline), std::move(interface),
                                           std::move(resolved_layout.bind_group_layouts), std::move(source),
                                           vertex_entry, fragment_entry)};
        };
        schedule_creation(std::move(task));
    };
    auto create_compute_pipeline = [&](const ComputePipelineDescriptor& queued) {
        auto task = [device = this->device,
                     source = std::shared_ptr<const ComputePipelineDescriptor>(cached_pipeline.descriptor, &queued),
                     layout_cache_ptr = layout_cache,
                     bind_group_layout_cache_ptr = bind_group_layout_cache, shader_cache_ptr = shader_cache,
                     id]() mutable -> std::expected<Pipeline, PipelineServerError> {
            const auto& descriptor = *source;
            wgpu::ComputePipelineDescriptor desc;
            std::shared_ptr<const ShaderInterface> interface;
            std::optional<shader::EntryPointId> entry_id;
            wgpu::ShaderModule module;
            {
                auto shader_cache  = shader_cache_ptr->lock();
                const auto ep_name = descriptor.entry_point.value_or("main");
                auto shader_opt    = shader_cache->get(id, descriptor.shader, descriptor.specialization, ep_name);
                if (!shader_opt) return std::unexpected(shader_opt.error());
                module = std::move(shader_opt->module);
                if (shader_opt->interface) {
                    interface = std::make_shared<const ShaderInterface>(shader_opt->interface->get());
                    if (auto found = interface->entry(ep_name)) entry_id = found->id();
                }
            }
            if (descriptor.layout_policy == PipelineLayoutPolicy::Reflected && (!interface || !entry_id)) {
                return std::unexpected(PipelineError::IncompatibleReflectedLayout);
            }
            std::vector<shader::EntryPointId> active_entries;
            if (entry_id) active_entries.push_back(*entry_id);

            ResolvedPipelineLayout resolved_layout;
            {
                auto bind_group_layout_cache = bind_group_layout_cache_ptr->lock();
                auto layout_cache            = layout_cache_ptr->lock();
                auto resolved                = resolve_pipeline_layout(
                    device, *bind_group_layout_cache, *layout_cache, descriptor.layout_policy, descriptor.layouts,
                    descriptor.push_constant_ranges, interface, active_entries);
                if (!resolved) return std::unexpected(resolved.error());
                resolved_layout = std::move(*resolved);
            }
            desc.setLabel(std::string_view(descriptor.label))
                .setLayout(resolved_layout.layout)
                .setCompute(wgpu::ComputeState().setModule(module).setEntryPoint(
                    descriptor.entry_point.transform([](auto&& s) { return std::string_view(s); })
                        .value_or(std::string_view("main"))));
            auto pipeline = device.createComputePipeline(desc);
            if (!pipeline) return std::unexpected(PipelineError::CreationFailure);
            return Pipeline{ComputePipeline(std::move(pipeline), std::move(interface),
                                            std::move(resolved_layout.bind_group_layouts), std::move(source),
                                            entry_id)};
        };
        schedule_creation(std::move(task));
    };
    auto pipeline_name = std::visit(utils::visitor{
                                        [](const RenderPipelineDescriptor& desc) { return desc.label; },
                                        [](const ComputePipelineDescriptor& desc) { return desc.label; },
                                    },
                                    *cached_pipeline.descriptor);

    std::optional<PipelineStateRecoverableShaderError> previous_recoverable_shader_error;
    if (auto* recoverable_error = std::get_if<PipelineStateRecoverableShaderError>(&cached_pipeline.state)) {
        previous_recoverable_shader_error = *recoverable_error;
        cached_pipeline.state             = PipelineStateQueued{};
    }

    if (std::holds_alternative<PipelineStateQueued>(cached_pipeline.state)) {
        spdlog::trace("[render.pipeline] Creating pipeline id={} name='{}'.", id.get(), pipeline_name);
        std::visit(utils::visitor{create_render_pipeline, create_compute_pipeline}, *cached_pipeline.descriptor);
    }

    if (auto* creating_state = std::get_if<PipelineStateCreating>(&cached_pipeline.state)) {
        if (creating_state->wait_for(std::chrono::seconds(0)) != std::future_status::timeout) {
            auto result = creating_state->get();
            if (result) {
                cached_pipeline.state = std::move(result.value());
                return;
            }
            cached_pipeline.state = result.error();
        }
    }

    if (auto* error = std::get_if<PipelineServerError>(&cached_pipeline.state)) {
        if (auto pipeline_error = std::get_if<PipelineError>(error)) {
            switch (*pipeline_error) {
                case PipelineError::IncompatibleReflectedLayout:
                    spdlog::error("[render.pipeline] '{}' has no compatible reflected entry points or layout bindings", pipeline_name);
                    break;
                case PipelineError::CreationFailure: {
                    // Bevy treats creation failure as non-retryable (errors
                    // surface through the wgpu error scope); a null pipeline is
                    // a hard failure, so log once and leave the pipeline in the
                    // error state instead of requeueing forever.
                    spdlog::error("[render.pipeline] Failed to create pipeline. Id: {}, name: {}", id.get(),
                                  pipeline_name);
                    break;
                }
            }
            return;
        }

        if (auto shader_error = std::get_if<ShaderCacheError>(error)) {
            if (shader_error->is_recoverable()) {
                auto recoverable_state =
                    make_recoverable_shader_error_state(*shader_error, previous_recoverable_shader_error);
                note_recoverable_shader_error(recoverable_state, id, pipeline_name);
                cached_pipeline.state = std::move(recoverable_state);
            } else {
                spdlog::error("[render.pipeline] Shader error for pipeline id={}, name='{}': {}", id.get(),
                              pipeline_name, shader_error->message());
                return;
            }
        }
    }

    waiting_pipelines_.insert(id);
}
void PipelineServer::process_pipeline_system(ResMut<PipelineServer> pipeline_server) {
    pipeline_server->process_queue();
}
void PipelineServer::extract_shaders(ResMut<PipelineServer> pipeline_server,
                                     Extract<Res<assets::Assets<Shader>>> shaders,
                                     Extract<EventReader<assets::AssetEvent<Shader>>> shader_events) {
    pipeline_server->sync_shader_events(shader_events.read(), *shaders);
}
void PipelineServer::sync_main_world_shaders(ResMut<PipelineServer> pipeline_server,
                                             Res<assets::Assets<Shader>> shaders,
                                             EventReader<assets::AssetEvent<Shader>> shader_events) {
    pipeline_server->sync_shader_events(shader_events.read(), *shaders);
}

void PipelineServer::sync_shader_events(utils::input_iterable<assets::AssetEvent<Shader>> events,
                                        const assets::Assets<Shader>& shaders) {
    for (const auto& event : events) {
        if (event.is_added() || event.is_modified()) {
            if (auto shader = shaders.get(event.id)) set_shader(event.id, shader->get());
        } else if (event.is_removed()) {
            remove_shader(event.id);
        }
    }
}
}  // namespace epix::render
