#include <gtest/gtest.h>
#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/camera.hpp>
#include <epix/image.hpp>
#include <epix/mesh.hpp>
#include <epix/render.hpp>
#include <epix/shader.hpp>
#include <epix/task.hpp>
#include <epix/time.hpp>
#include <epix/window.hpp>

namespace {
namespace render=epix::render;

epix::app::App renderer(render::WgpuSettings settings) {
    epix::task::IoTaskPool::get_or_init(epix::task::TaskPoolBuilder{}.num_threads(4).build());
    settings.backends=render::Backends::Vulkan;
    auto app=epix::app::App::create();
    app.add_events<epix::window::WindowClosed>();
    app.add_plugins(epix::time::TimePlugin{},epix::camera::CameraPlugin{},epix::assets::AssetPlugin{},
        epix::image::ImagePlugin{},epix::mesh::MeshPlugin{},epix::shader::ShaderPlugin{},render::FrameCountPlugin{});
    app.add_plugins(render::RenderPlugin{.render_creation=render::RenderCreation::automatic(std::move(settings)),
                                        .synchronous_pipeline_compilation=true});
    return app;
}

struct NativeLimits {
    WGPULimits core=WGPU_LIMITS_INIT;
    WGPUNativeLimits extra=WGPU_NATIVE_LIMITS_INIT;
};
NativeLimits limits(const wgpu::Adapter& adapter) {
    NativeLimits result;result.core.nextInChain=&result.extra.chain;
    EXPECT_EQ(wgpuAdapterGetLimits(adapter,&result.core),WGPUStatus_Success);
    return result;
}
NativeLimits limits(const wgpu::Device& device) {
    NativeLimits result;result.core.nextInChain=&result.extra.chain;
    EXPECT_EQ(wgpuDeviceGetLimits(device,&result.core),WGPUStatus_Success);
    return result;
}

TEST(RendererNativeLimits, FunctionalityUsesAdapterLimitsWithNativeRequestSemantics) {
    render::WgpuSettings settings;settings.priority=render::WgpuSettingsPriority::Functionality;
    auto app=renderer(std::move(settings));
    const auto supported=limits(app.resource<wgpu::Adapter>());
    const auto requested=limits(app.resource<wgpu::Device>());
    EXPECT_EQ(requested.extra.maxBindingArrayElementsPerShaderStage,supported.extra.maxBindingArrayElementsPerShaderStage);
    EXPECT_EQ(requested.extra.maxBindingArraySamplerElementsPerShaderStage,supported.extra.maxBindingArraySamplerElementsPerShaderStage);
    // UINT32_MAX is both Vulkan's unbounded adapter maximum and the C request
    // sentinel for an unspecified limit. Compare that field with an independent
    // direct device request; the C ABI cannot request its literal maximum.
    wgpu::NativeLimits transport;
    transport.maxNonSamplerBindings=supported.extra.maxNonSamplerBindings;
    const auto reference=app.resource<wgpu::Adapter>().requestDevice(wgpu::DeviceDescriptor()
        .setRequiredLimits(wgpu::Limits().setNextInChain(transport)));
    ASSERT_TRUE(reference);
    EXPECT_EQ(requested.extra.maxNonSamplerBindings,limits(reference).extra.maxNonSamplerBindings);
    EXPECT_EQ(requested.extra.maxMultiviewViewCount,supported.extra.maxMultiviewViewCount);
    EXPECT_EQ(requested.core.maxSamplersPerShaderStage,supported.core.maxSamplersPerShaderStage);
}

TEST(RendererNativeLimits, CompatibilityRetainsUnspecifiedNativeDefaults) {
    render::WgpuSettings settings;settings.priority=render::WgpuSettingsPriority::Compatibility;
    auto app=renderer(std::move(settings));
    const auto requested=limits(app.resource<wgpu::Device>());
    EXPECT_EQ(requested.extra.maxBindingArrayElementsPerShaderStage,0u);
    EXPECT_EQ(requested.extra.maxBindingArraySamplerElementsPerShaderStage,0u);
    EXPECT_EQ(requested.extra.maxNonSamplerBindings,1'000'000u);
    EXPECT_EQ(requested.extra.maxMultiviewViewCount,0u);
    EXPECT_EQ(requested.core.maxSamplersPerShaderStage,16u);
}

TEST(RendererNativeLimits, CompatibilityHonorsExplicitNativeLimits) {
    render::WgpuSettings settings;settings.priority=render::WgpuSettingsPriority::Compatibility;
    settings.features.push_back(wgpu::FeatureName::eTextureBindingArray);
    settings.features.push_back(wgpu::FeatureName::eBufferBindingArray);
    wgpu::NativeLimits explicit_limits;
    explicit_limits.maxBindingArrayElementsPerShaderStage=64;
    explicit_limits.maxBindingArraySamplerElementsPerShaderStage=32;
    settings.limits.setNextInChain(explicit_limits);
    auto app=renderer(std::move(settings));
    const auto requested=limits(app.resource<wgpu::Device>());
    EXPECT_EQ(requested.extra.maxBindingArrayElementsPerShaderStage,64u);
    EXPECT_EQ(requested.extra.maxBindingArraySamplerElementsPerShaderStage,32u);
}

TEST(RendererNativeLimits, FunctionalityAppliesNativeConstraints) {
    render::WgpuSettings settings;settings.priority=render::WgpuSettingsPriority::Functionality;
    wgpu::NativeLimits constraints;
    constraints.maxBindingArrayElementsPerShaderStage=64;
    constraints.maxBindingArraySamplerElementsPerShaderStage=32;
    constraints.maxNonSamplerBindings=2'000'000;
    settings.constrained_limits.emplace();
    settings.constrained_limits->setNextInChain(constraints);
    auto app=renderer(std::move(settings));
    const auto requested=limits(app.resource<wgpu::Device>());
    EXPECT_EQ(requested.extra.maxBindingArrayElementsPerShaderStage,64u);
    EXPECT_EQ(requested.extra.maxBindingArraySamplerElementsPerShaderStage,32u);
    EXPECT_EQ(requested.extra.maxNonSamplerBindings,2'000'000u);
}

TEST(RendererNativeLimits, FunctionalityAppliesCoreImmediateConstraints) {
    render::WgpuSettings settings;settings.priority=render::WgpuSettingsPriority::Functionality;
    settings.constrained_limits.emplace();settings.constrained_limits->maxImmediateSize=0;
    auto app=renderer(std::move(settings));
    const auto requested=limits(app.resource<wgpu::Device>());
    EXPECT_EQ(requested.core.maxImmediateSize,0u);
}

TEST(RendererNativeLimits, CompatibilityConstraintsReduceDefaultsWithoutEnablingArrays) {
    render::WgpuSettings settings;settings.priority=render::WgpuSettingsPriority::Compatibility;
    wgpu::NativeLimits constraints;
    constraints.maxBindingArrayElementsPerShaderStage=64;
    constraints.maxBindingArraySamplerElementsPerShaderStage=32;
    constraints.maxNonSamplerBindings=64;
    settings.constrained_limits.emplace();settings.constrained_limits->setNextInChain(constraints);
    auto app=renderer(std::move(settings));
    const auto requested=limits(app.resource<wgpu::Device>());
    EXPECT_EQ(requested.extra.maxBindingArrayElementsPerShaderStage,0u);
    EXPECT_EQ(requested.extra.maxBindingArraySamplerElementsPerShaderStage,0u);
    EXPECT_EQ(requested.extra.maxNonSamplerBindings,64u);
}

TEST(RendererNativeLimits, CompatibilityHonorsBorrowedCNativeLimits) {
    render::WgpuSettings settings;settings.priority=render::WgpuSettingsPriority::Compatibility;
    settings.features.push_back(wgpu::FeatureName::eTextureBindingArray);
    settings.features.push_back(wgpu::FeatureName::eBufferBindingArray);
    WGPUNativeLimits explicit_limits=WGPU_NATIVE_LIMITS_INIT;
    explicit_limits.maxBindingArrayElementsPerShaderStage=64;
    explicit_limits.maxBindingArraySamplerElementsPerShaderStage=32;
    settings.limits.setNextInChain(&explicit_limits.chain);
    auto app=renderer(std::move(settings));
    const auto requested=limits(app.resource<wgpu::Device>());
    EXPECT_EQ(requested.extra.maxBindingArrayElementsPerShaderStage,64u);
    EXPECT_EQ(requested.extra.maxBindingArraySamplerElementsPerShaderStage,32u);
}
}  // namespace
