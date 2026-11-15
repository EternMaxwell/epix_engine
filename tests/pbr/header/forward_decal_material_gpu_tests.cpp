#include <epix/pbr/forward_decal_material.hpp>
#include "../../render/header/shared_shader_libraries_fixture.hpp"
#include <limits>

namespace {
using namespace epix;
namespace rr = render::render_resource;
using Extension = pbr::ForwardDecalMaterialExt;
using Group = rr::AsBindGroup<Extension>;

class ForwardDecalMaterialGpu : public shared_shader_test::Graphics {
   protected:
    void run_binding_case(render::Backends backend, bool force) {
        initialize(backend); ASSERT_TRUE(device);
        const auto entries = Group::layout_entries(device, force);
        const auto layout = render::BindGroupLayoutDescriptor::create("decal uniform", entries);
        const auto native_layout = app.resource<render::PipelineServer>().get_bind_group_layout(layout);
        ecs::World world{2};
        world.insert_resource(render::RenderAssets<render::texture::GpuImage>{});
        world.insert_resource(render::texture::FallbackImage{});
        world.insert_resource(render::RenderAssets<render::GpuShaderStorageBuffer>{});
        for (const auto [factor, expected] : std::array<std::pair<float, float>, 5>{
                 {{8.0f, 0.125f}, {2.0f, 0.5f}, {0.25f, 4.0f}, {-1.0f, 1.0f / 0.001f},
                  {std::numeric_limits<float>::quiet_NaN(), 1.0f / 0.001f}}}) {
            std::optional<rr::PreparedBindGroup> prepared;
            auto system = ecs::make_system_unique([&](Group::Param param) {
                auto unprepared = Group::unprepared_bind_group(device, native_layout,
                    Extension{.depth_fade_factor = factor}, param, force);
                ASSERT_TRUE(unprepared); const auto resources = unprepared->bindings.resources();
                ASSERT_EQ(resources.size(), 1u); EXPECT_EQ(resources[0].first, 200u);
                const auto* buffer = std::get_if<wgpu::Buffer>(&resources[0].second);
                ASSERT_NE(buffer, nullptr); EXPECT_EQ(buffer->getSize(), 4u);
                EXPECT_EQ(buffer->getUsage(), wgpu::BufferUsage::eUniform);
                auto value = Group::as_bind_group(device, native_layout, Extension{.depth_fade_factor = factor}, param);
                ASSERT_TRUE(value); prepared = std::move(*value);
            });
            system->initialize(world); ASSERT_TRUE(system->run({}, world)); ASSERT_TRUE(prepared);
            const std::array groups{prepared->bind_group};
            draw(shader::Shader::from_slang(R"slang(
struct Fade { float inv_depth_fade_factor; };
[[vk::binding(200,0)]] ConstantBuffer<Fade> fade;
[shader("vertex")] float4 vertex(uint id:SV_VulkanVertexID):SV_Position {
    return float4(id==1u?3.0:-1.0,id==2u?3.0:-1.0,0.0,1.0);
}
[shader("fragment")] float4 fragment():SV_Target {
    return float4(fade.inv_depth_fade_factor,2.0*fade.inv_depth_fade_factor,0.25,1.0);
}
)slang", "forward_decal_material/binding200.slang"), {layout}, groups, 4, 2);
            ASSERT_EQ(pixels.size(), 8u);
            for (const auto& pixel : pixels) {
                EXPECT_EQ(pixel[0], expected); EXPECT_EQ(pixel[1], 2.0f * expected);
                EXPECT_EQ(pixel[2], 0.25f); EXPECT_EQ(pixel[3], 1.0f);
            }
        }
    }
};

TEST_F(ForwardDecalMaterialGpu, VulkanUnforced) { run_binding_case(render::Backends::Vulkan, false); }
TEST_F(ForwardDecalMaterialGpu, VulkanForcedScalar) { run_binding_case(render::Backends::Vulkan, true); }
TEST_F(ForwardDecalMaterialGpu, Dx12Unforced) { run_binding_case(render::Backends::Dx12, false); }
TEST_F(ForwardDecalMaterialGpu, Dx12ForcedScalar) { run_binding_case(render::Backends::Dx12, true); }
}  // namespace
