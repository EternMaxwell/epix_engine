#include <gtest/gtest.h>

#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/camera.hpp>
#include <epix/core_graph.hpp>
#include <epix/image.hpp>
#include <epix/mesh.hpp>
#include <epix/pbr/material_plugin.hpp>
#include <epix/pbr/mesh_shaders.hpp>
#include <epix/pbr/pbr_plugin.hpp>
#include <epix/pbr/prepass.hpp>
#include <epix/render.hpp>
#include <epix/shader.hpp>
#include <epix/task.hpp>
#include <epix/time.hpp>
#include <epix/transform.hpp>
#include <epix/window.hpp>

#include <concepts>

#include "material_test_binding.hpp"

namespace {
namespace app = epix::app;
namespace pbr = epix::pbr;
namespace render = epix::render;
namespace core = epix::core_graph::core_3d;
using Flags = render::RenderDebugFlags;

struct DebugMaterial : pbr::Material<DebugMaterial> {};
}  // namespace

template <>
struct epix::render::render_resource::AsBindGroup<DebugMaterial>
    : material_test::EmptyBinding<DebugMaterial> {};

namespace {
template <class Plugin>
constexpr bool typed_flags = requires(Plugin plugin) {
    { plugin.debug_flags } -> std::same_as<Flags&>;
};

// The same permanent source must execute against the original public API too.
// Missing/wrong declarations fail explicitly, rather than preventing the red run.
template <class Plugin>
Plugin configured(Flags flags) {
    Plugin plugin;
    if constexpr (typed_flags<Plugin>) plugin.debug_flags = flags;
    return plugin;
}

template <class Plugin>
void expect_flags(const Plugin& plugin, Flags expected) {
    if constexpr (typed_flags<Plugin>) EXPECT_EQ(plugin.debug_flags.bits, expected.bits);
    else ADD_FAILURE() << "plugin lacks typed RenderDebugFlags";
}

template <class Plugin>
void declaration_contract() {
    expect_flags(Plugin{}, Flags{});
    const Flags all_bits{0xff};
    expect_flags(configured<Plugin>(all_bits), all_bits);
}

TEST(PbrDebugFlagsApi, Mesh) { declaration_contract<pbr::MeshRenderPlugin>(); }
TEST(PbrDebugFlagsApi, SharedMaterials) { declaration_contract<pbr::MaterialsPlugin>(); }
TEST(PbrDebugFlagsApi, TypedMaterial) { declaration_contract<pbr::MaterialPlugin<DebugMaterial>>(); }
TEST(PbrDebugFlagsApi, Prepass) { declaration_contract<pbr::PrepassPlugin>(); }
TEST(PbrDebugFlagsApi, Pbr) { declaration_contract<pbr::PbrPlugin>(); }

template <class Plugin>
void factory_contract() {
    const Flags flags{0x81};
    if constexpr (requires { { Plugin::make(flags) } -> std::same_as<Plugin>; }) {
        const auto plugin = Plugin::make(flags);
        expect_flags(plugin, flags);
        if constexpr (requires { plugin.use_gpu_instance_buffer_builder; })
            EXPECT_FALSE(plugin.use_gpu_instance_buffer_builder);
    } else ADD_FAILURE() << "factory must accept typed RenderDebugFlags";
}

TEST(PbrDebugFlagsApi, MeshFactory) { factory_contract<pbr::MeshRenderPlugin>(); }
TEST(PbrDebugFlagsApi, PrepassFactory) { factory_contract<pbr::PrepassPlugin>(); }

enum class Entry { Mesh, Materials, Prepass, Pbr };
class PbrDebugBuffers : public testing::TestWithParam<std::tuple<Entry, bool>> {};

template <class Phase>
void check_buffers(epix::ecs::World& world, bool copy_src) {
    auto buffers = world.get_resource_mut<render::batching::PhaseIndirectParametersBuffers<Phase>>();
    ASSERT_TRUE(buffers) << "phase buffers were not installed";
    auto& data = buffers->get().buffers;
    ASSERT_EQ(data.allocate(true, 1), 0u);
    ASSERT_EQ(data.allocate(false, 1), 0u);
    data.add_batch_set(true, 0);
    data.add_batch_set(false, 0);
    data.write_buffers(world.resource<wgpu::Device>(), world.resource<wgpu::Queue>());
    const auto command_usage = wgpu::BufferUsage::eStorage | wgpu::BufferUsage::eIndirect |
        wgpu::BufferUsage::eCopyDst | (copy_src ? wgpu::BufferUsage::eCopySrc : wgpu::BufferUsage::eNone);
    for (const auto* commands : {data.indexed_data.buffer(), data.non_indexed_data.buffer()}) {
        ASSERT_NE(commands, nullptr);
        EXPECT_EQ(commands->getUsage(), command_usage);
    }
    // The option applies to draw parameters, not unrelated metadata buffers.
    for (const auto* metadata : {data.indexed_cpu_metadata.buffer(), data.non_indexed_cpu_metadata.buffer(),
                                 data.indexed_gpu_metadata.buffer(), data.non_indexed_gpu_metadata.buffer(),
                                 data.indexed_batch_sets.buffer(), data.non_indexed_batch_sets.buffer()}) {
        ASSERT_NE(metadata, nullptr);
        EXPECT_EQ(metadata->getUsage(), wgpu::BufferUsage::eStorage | wgpu::BufferUsage::eCopyDst);
    }
}

TEST_P(PbrDebugBuffers, PropagatesToAllocatedParametersWithoutCompute) {
    const auto [entry, copy_src] = GetParam();
    epix::task::IoTaskPool::get_or_init(epix::task::TaskPoolBuilder{}.num_threads(4).build());
    auto application = app::App::create();
    application.add_events<epix::window::WindowClosed>();
    application.add_plugins(epix::time::TimePlugin{}, epix::camera::CameraPlugin{}, epix::assets::AssetPlugin{},
        epix::image::ImagePlugin{}, epix::mesh::MeshPlugin{}, epix::transform::TransformPlugin{},
        epix::shader::ShaderPlugin{}, render::FrameCountPlugin{}, render::RenderPlugin{},
        epix::core_graph::CoreGraphPlugin{});
    Flags flags;
    flags.set_allow_copies_from_indirect_parameters(copy_src);
    switch (entry) {
        case Entry::Mesh: application.add_plugins(configured<pbr::MeshRenderPlugin>(flags)); break;
        case Entry::Materials: application.add_plugins(configured<pbr::MaterialsPlugin>(flags)); break;
        case Entry::Prepass: application.add_plugins(configured<pbr::PrepassPlugin>(flags)); break;
        case Entry::Pbr: application.add_plugins(configured<pbr::PbrPlugin>(flags)); break;
    }
    application.resource_scope([&](app::internal::Plugins& plugins) { plugins.ready_all(application); });
    auto& world = application.get_sub_app_mut(render::Render)->get().world_mut();
    if (entry == Entry::Mesh || entry == Entry::Pbr) {
        check_buffers<core::Opaque3d>(world, copy_src);
        check_buffers<core::AlphaMask3d>(world, copy_src);
        check_buffers<pbr::Shadow>(world, copy_src);
        check_buffers<core::Opaque3dDeferred>(world, copy_src);
        check_buffers<core::AlphaMask3dDeferred>(world, copy_src);
        check_buffers<core::Transmissive3d>(world, copy_src);
        check_buffers<core::Transparent3d>(world, copy_src);
    }
    if (entry != Entry::Mesh) {
        check_buffers<core::Opaque3dPrepass>(world, copy_src);
        check_buffers<core::AlphaMask3dPrepass>(world, copy_src);
        const auto plugin = application.get_plugin<pbr::PrepassPlugin>();
        ASSERT_TRUE(plugin);
        expect_flags(plugin->get(), flags);
    }
    if (entry == Entry::Pbr) {
        const auto meshes = application.get_plugin<pbr::MeshRenderPlugin>();
        const auto materials = application.get_plugin<pbr::MaterialsPlugin>();
        ASSERT_TRUE(meshes);
        ASSERT_TRUE(materials);
        expect_flags(meshes->get(), flags);
        expect_flags(materials->get(), flags);
        EXPECT_FALSE(meshes->get().use_gpu_instance_buffer_builder);
    }
}

INSTANTIATE_TEST_SUITE_P(Plugins, PbrDebugBuffers,
    testing::Combine(testing::Values(Entry::Mesh, Entry::Materials, Entry::Prepass, Entry::Pbr), testing::Bool()));
}  // namespace
