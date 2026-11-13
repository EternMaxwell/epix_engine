// Keep zero-storage devices separate from storage-backed skin-policy caching.
#include "mesh_bind_group_order_fixture.hpp"

namespace {
using namespace mesh_bind_group_order;
class MeshBindGroupUniformOrder : public testing::TestWithParam<render::Backends> {};

TEST_P(MeshBindGroupUniformOrder, FirstUploadAndGrowthAreBoundInTheSameFrame) {
    exercise_first_upload_and_growth(GetParam(), Builder::CpuUniform);
}

INSTANTIATE_TEST_SUITE_P(Backends, MeshBindGroupUniformOrder,
    testing::Values(render::Backends::Vulkan, render::Backends::Dx12));
}
