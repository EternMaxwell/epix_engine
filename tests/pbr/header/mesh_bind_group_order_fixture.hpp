#pragma once

#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/camera.hpp>
#include <epix/core_graph.hpp>
#include <epix/image.hpp>
#include <epix/mesh.hpp>
#include <epix/pbr/material_plugin.hpp>
#include <epix/pbr/mesh_pipeline_resource.hpp>
#include <epix/pbr/pbr_plugin.hpp>
#include <epix/render.hpp>
#include <epix/task.hpp>
#include <epix/time.hpp>
#include <epix/transform.hpp>
#include <epix/window.hpp>
#include <gtest/gtest.h>
#include <expected>
#include <memory>
#include <string>
#include <tuple>
#include <typeindex>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace mesh_bind_group_order {
namespace pbr = epix::pbr;
namespace render = epix::render;
namespace ecs = epix::ecs;
struct UnusedMaterial : pbr::Material<UnusedMaterial> {};
}

template <>
struct epix::render::render_resource::AsBindGroup<mesh_bind_group_order::UnusedMaterial>
    : epix::render::render_resource::AsBindGroupBase {
    using Data = std::monostate;
    using Param = std::tuple<>;
    static constexpr std::string_view label() { return "unused order-test material"; }
    static Data bind_group_data(const mesh_bind_group_order::UnusedMaterial&) { return {}; }
    static std::vector<wgpu::BindGroupLayoutEntry> layout_entries(const wgpu::Device&, bool) { return {}; }
    static std::expected<epix::render::render_resource::UnpreparedBindGroup,
                         epix::render::render_resource::AsBindGroupError>
    unprepared_bind_group(const wgpu::Device&, const wgpu::BindGroupLayout&,
                         const mesh_bind_group_order::UnusedMaterial&, Param&, bool) {
        return epix::render::render_resource::UnpreparedBindGroup{};
    }
};

namespace mesh_bind_group_order {
enum class Builder { CpuStorage, CpuUniform, GpuStorage };

// Native error handles can be non-null. Always inspect the validation scope,
// including when an earlier fatal assertion exits the regression.
class ValidationScope {
public:
    explicit ValidationScope(wgpu::Device device) : device_(std::move(device)) {
        device_.pushErrorScope(wgpu::ErrorFilter::eValidation);
    }
    ValidationScope(const ValidationScope&) = delete;
    ValidationScope& operator=(const ValidationScope&) = delete;
    ~ValidationScope() {
        if (open_) { EXPECT_TRUE(finish()); }
    }

    testing::AssertionResult finish() {
        struct Result {
            bool completed = false;
            wgpu::PopErrorScopeStatus status{};
            wgpu::ErrorType type{};
            std::string message;
        };
        const auto result = std::make_shared<Result>();
        open_ = false;
        device_.popErrorScope(wgpu::PopErrorScopeCallbackInfo()
            .setMode(wgpu::CallbackMode::eAllowProcessEvents)
            .setCallback(wgpu::PopErrorScopeCallback(
                [result](wgpu::PopErrorScopeStatus status, wgpu::ErrorType type, wgpu::StringView message) {
                    result->status = status;
                    result->type = type;
                    if (type != wgpu::ErrorType::eNoError || status != wgpu::PopErrorScopeStatus::eSuccess)
                        result->message = std::string(std::string_view(message));
                    result->completed = true;
                })));
        for (unsigned attempt = 0; attempt < 1000 && !result->completed; ++attempt)
            device_.poll(wgpu::Bool(true));
        if (!result->completed) return testing::AssertionFailure() << "Native validation callback did not complete";
        if (result->status != wgpu::PopErrorScopeStatus::eSuccess || result->type != wgpu::ErrorType::eNoError)
            return testing::AssertionFailure() << "Native validation rejected the bind groups: " << result->message;
        return testing::AssertionSuccess();
    }
private:
    wgpu::Device device_;
    bool open_ = true;
};

inline void exercise_first_upload_and_growth(render::Backends backend, Builder builder) {
    epix::task::IoTaskPool::get_or_init(epix::task::TaskPoolBuilder{}.num_threads(4).build());
    auto app = epix::app::App::create();
    app.add_events<epix::window::WindowClosed>();
    app.add_plugins(epix::time::TimePlugin{}, epix::transform::TransformPlugin{}, epix::camera::CameraPlugin{},
                    epix::assets::AssetPlugin{}, epix::image::ImagePlugin{}, epix::mesh::MeshPlugin{},
                    epix::shader::ShaderPlugin{}, render::FrameCountPlugin{});
    const bool gpu = builder == Builder::GpuStorage;
    const bool uniform = builder == Builder::CpuUniform;
    render::WgpuSettings settings;
    settings.backends = backend;
    if (uniform) {
        auto limits = settings.limits;
        limits.maxStorageBuffersPerShaderStage = 0;
        settings.constrained_limits = limits;
    }
    app.add_plugins(render::RenderPlugin{.render_creation = render::RenderCreation::automatic(std::move(settings)),
                                        .synchronous_pipeline_compilation = true});
    auto& render_app = app.get_sub_app_mut(render::Render)->get();
    auto& world = render_app.world_mut();
    const auto device = world.resource<wgpu::Device>();
    ValidationScope validation{device};
    wgpu::Limits limits{};
    ASSERT_EQ(device.getLimits(&limits), wgpu::Status::eSuccess);
    ASSERT_EQ(limits.maxStorageBuffersPerShaderStage == 0, uniform);
    // Exercise both actual registrations. Reserve GPU output slots, without
    // dispatching preprocessing, to isolate their bind-group preparation order.
    world.insert_resource(render::batching::GpuPreprocessingSupport{
        gpu ? render::batching::GpuPreprocessingMode::PreprocessingOnly : render::batching::GpuPreprocessingMode::None});
    app.add_plugins(epix::core_graph::CoreGraphPlugin{}, pbr::MaterialPlugin<UnusedMaterial>{},
                    pbr::PbrPlugin{.use_gpu_instance_buffer_builder = gpu, .supports_storage_buffers = !uniform});
    app.resource_scope([&](epix::app::internal::Plugins& plugins) { plugins.ready_all(app); });
    app.update();
    render_app.extract(app);
    EXPECT_FALSE(world.get_resource<pbr::MeshBindGroups>());
    using Cpu = render::batching::BatchedInstanceBuffer<pbr::MeshUniform>;
    using Gpu = render::batching::BatchedInstanceBuffers<pbr::MeshUniform, pbr::MeshInputUniform>;
    unsigned count = 1;
    // The real collector exchanges per-phase buffers into the shared map. Stage
    // strictly after it, so the test's GPU slots cannot be replaced by it.
    render_app.add_systems(render::Render,
        ecs::into([&](ecs::World& frame) {
            if (gpu) {
                auto& buffer = frame.resource_mut<Gpu>().phase_instance_buffers[typeid(epix::core_graph::core_3d::Opaque3d)].data_buffer;
                buffer.clear();
                buffer.add_multiple(count);
            } else {
                auto& buffer = frame.resource_mut<Cpu>().buffer;
                buffer.clear();
                for (unsigned index = 0; index < count; ++index) buffer.push(pbr::MeshUniform{});
            }
        }).in_set(render::RenderSystems::Prepare)
          .after(render::RenderSystems::PrepareResourcesCollectPhaseBuffers)
          .before(render::RenderSystems::PrepareResourcesFlush));
    // Proves same-frame availability and valid groups after growth, not GPU
    // readback of the replacement buffer's contents.
    for (count = 1; count <= 512; count *= 512) {
        SCOPED_TRACE(count);
        render_app.run_schedule(render::Render);
        const auto groups = world.get_resource<pbr::MeshBindGroups>();
        ASSERT_TRUE(groups) << "The first upload must be bound before drawing in the same frame";
        const pbr::MeshPhaseBindGroups* phase = nullptr;
        if (gpu) {
            const auto* phases = std::get_if<std::unordered_map<std::type_index, pbr::MeshPhaseBindGroups>>(&groups->get());
            ASSERT_NE(phases, nullptr);
            const auto found = phases->find(typeid(epix::core_graph::core_3d::Opaque3d));
            ASSERT_NE(found, phases->end());
            phase = &found->second;
        } else {
            phase = std::get_if<pbr::MeshPhaseBindGroups>(&groups->get());
        }
        ASSERT_NE(phase, nullptr);
        ASSERT_TRUE(phase->model_only);
        EXPECT_TRUE(*phase->model_only);
    }
    EXPECT_TRUE(validation.finish());
}
}
