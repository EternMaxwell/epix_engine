#include "lightmap_shader_fixture.hpp"

namespace {
using namespace pbr_lightmap_test;
using Options=std::tuple<render::Backends,bool,bool>;
class LightmapSampling : public LightmapGraphics,public testing::WithParamInterface<Options> {};

TEST_P(LightmapSampling, ActualLightmappedBindGroupMatchesPinnedWgsl) {
    const auto [backend,uniform,linear]=GetParam();
    initialize_lightmap(backend,uniform);
    ASSERT_TRUE(device);
    compare(false,linear);
}

std::string option_name(const testing::TestParamInfo<Options>& info) {
    const auto [backend,uniform,linear]=info.param;
    return std::string(backend==render::Backends::Vulkan?"Vulkan":"Dx12")+
        (uniform?"Uniform":"Storage")+(linear?"Linear":"Nearest");
}
INSTANTIATE_TEST_SUITE_P(DevicesAndSamplers,LightmapSampling,
    testing::Combine(testing::Values(render::Backends::Vulkan,render::Backends::Dx12),
        testing::Bool(),testing::Bool()),option_name);

class LightmapArraySampling : public LightmapGraphics,
    public testing::WithParamInterface<std::tuple<render::Backends,bool>> {};

TEST_P(LightmapArraySampling, ActualFourSlotSlabAndVaryingMeshSlotsMatchPinnedWgsl) {
    initialize_lightmap(std::get<0>(GetParam()),false,true);
    ASSERT_TRUE(device);
    compare(true,std::get<1>(GetParam()));
}

INSTANTIATE_TEST_SUITE_P(BackendsAndSamplers,LightmapArraySampling,
    testing::Combine(testing::Values(render::Backends::Vulkan,render::Backends::Dx12),testing::Bool()));
}  // namespace
