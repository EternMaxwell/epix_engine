#include "mesh_bind_group_order_fixture.hpp"

namespace {
using namespace mesh_bind_group_order;
class MeshBindGroupOrder : public testing::TestWithParam<std::tuple<render::Backends, Builder>> {};

TEST_P(MeshBindGroupOrder, FirstUploadAndGrowthAreBoundInTheSameFrame) {
    const auto [backend, builder] = GetParam();
    exercise_first_upload_and_growth(backend, builder);
}

// The production skin-buffer policy caches its first device. Keep zero-storage
// devices in their own executable, matching that per-process native contract.
INSTANTIATE_TEST_SUITE_P(BackendsAndBuilders, MeshBindGroupOrder,
    testing::Combine(testing::Values(render::Backends::Vulkan, render::Backends::Dx12),
        testing::Values(Builder::CpuStorage, Builder::GpuStorage)));
}
