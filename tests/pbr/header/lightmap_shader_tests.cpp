#include <gtest/gtest.h>
#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/pbr/mesh_shaders.hpp>
#include <epix/shader.hpp>
#include <epix/task.hpp>

#include <array>
#include <chrono>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

namespace {
namespace assets = epix::assets;
namespace shader = epix::shader;
using Options = std::tuple<bool, bool, bool>;

class LightmapShaderCompile : public testing::TestWithParam<Options> {};

TEST_P(LightmapShaderCompile, ActualEmbeddedLibraryCompilesWithGlobalPublicSymbols) {
    const auto [uniform, arrays, bicubic] = GetParam();
    epix::task::IoTaskPool::get_or_init(epix::task::TaskPoolBuilder{}.num_threads(4).build());
    auto app = epix::app::App::create();
    app.add_plugins(assets::AssetPlugin{}, shader::ShaderPlugin{});
    epix::pbr::register_mesh_shaders(app.world_mut());
    const auto& handles = app.resource<epix::pbr::MeshShaderHandles>();
    const std::array ids{handles.mesh_types.id(), handles.mesh_bindings.id(), handles.lightmap.id()};
    const auto loaded = [&] {
        const auto& shaders = app.resource<assets::Assets<shader::Shader>>();
        return std::ranges::all_of(ids, [&](auto id) { return shaders.get(id).has_value(); });
    };
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!loaded() && std::chrono::steady_clock::now() < deadline) {
        app.run_schedule(epix::app::PreUpdate);
        app.run_schedule(epix::app::PostUpdate);
        app.run_schedule(epix::app::Last);
        std::this_thread::yield();
    }
    ASSERT_TRUE(loaded()) << "The real embedded lightmap and mesh dependencies must load";
    unsigned loads = 0;
    shader::ShaderCache cache{wgpu::Device{},
        [&](const wgpu::Device& device, const shader::ShaderCacheSource& source, shader::ValidateShader)
            -> std::expected<wgpu::ShaderModule, shader::ShaderCacheError> {
            EXPECT_FALSE(device);
            ++loads;
            const auto* spirv = std::get_if<shader::ShaderCacheSource::SpirV>(&source.data);
            EXPECT_NE(spirv, nullptr);
            if (spirv) {
                EXPECT_GT(spirv->bytes.size(), 20u);
                const std::array<std::uint8_t, 4> magic{0x03, 0x02, 0x23, 0x07};
                EXPECT_TRUE(std::ranges::equal(spirv->bytes.first(4), magic));
            }
            return wgpu::ShaderModule{};
        }};
    const auto& shaders = app.resource<assets::Assets<shader::Shader>>();
    for (auto id : ids) cache.set_shader(id, shaders.get(id)->get());
    const auto root = assets::AssetId<shader::Shader>{
        uuids::uuid::from_string("00000000-0000-0000-0000-0000a11c0001").value()};
    cache.set_shader(root, shader::Shader::from_slang(R"slang(
import epix.lightmap;
[shader("fragment")]
float4 fragment(float4 position : SV_Position) : SV_Target {
    return float4(lightmap(position.xy, position.z, uint(position.w)), 1.0);
}
)slang", "lightmap-global-public-consumer.slang"));
    std::vector<shader::ShaderDefVal> defs;
    if (uniform) defs.push_back(shader::ShaderDefVal::from_uint("PER_OBJECT_BUFFER_BATCH_SIZE", 8));
    if (arrays) defs.emplace_back("MULTIPLE_LIGHTMAPS_IN_ARRAY");
    if (bicubic) defs.emplace_back("LIGHTMAP_BICUBIC_SAMPLING");
    const auto result = cache.get(shader::CachedPipelineId{1}, root, defs);
    ASSERT_TRUE(result) << result.error().message();
    EXPECT_EQ(loads, 1u);
}

std::string option_name(const testing::TestParamInfo<Options>& info) {
    const auto [uniform, arrays, bicubic] = info.param;
    return std::string(uniform ? "Uniform" : "Storage") + (arrays ? "Array" : "Scalar") +
           (bicubic ? "Bicubic" : "Direct");
}

INSTANTIATE_TEST_SUITE_P(StorageUniformScalarArrayDirectBicubic, LightmapShaderCompile,
    testing::Combine(testing::Bool(), testing::Bool(), testing::Bool()), option_name);
}  // namespace
