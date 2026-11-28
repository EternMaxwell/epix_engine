#include "wgsl_conditional_pipeline_fixture.hpp"
#include <array>
#include <stdexcept>
#include <string>
#include <string_view>

namespace {
using namespace shared_shader_test;
constexpr std::string_view vertex=R"wgsl(
@vertex fn vertex(@builtin(vertex_index) id:u32)->@builtin(position) vec4<f32> {
    let positions=array(vec2(-1.0,-1.0),vec2(3.0,-1.0),vec2(-1.0,3.0));
    return vec4(positions[id],0.0,1.0);
}
@fragment fn fragment()->@location(0) vec4<f32> { return selected_color(); }
)wgsl";
class WgslConditionalPipelines : public Graphics, public testing::WithParamInterface<render::Backends> {
    void SetUp() override {
        try {
            initialize(GetParam());
        } catch (const std::runtime_error& error) {
            if (std::string_view(error.what()) != "Failed to request WebGPU adapter") throw;
            GTEST_SKIP() << error.what();
        }
        ASSERT_TRUE(device);
    }
};
TEST_P(WgslConditionalPipelines, DefinitionChainsProduceTheSelectedGraphicsOutput) {
    const std::string source=std::string{R"wgsl(
#ifdef FIRST
fn selected_color()->vec4<f32> { return vec4(1.0,0.0,0.0,1.0); }
#else ifdef SECOND
fn selected_color()->vec4<f32> { return vec4(0.0,1.0,0.0,1.0); }
#else
fn selected_color()->vec4<f32> { return vec4(0.0,0.0,1.0,1.0); }
#endif
)wgsl"}+std::string(vertex);
    for(unsigned mask=0;mask<4;++mask) {
        SCOPED_TRACE(mask);
        shader::ShaderSpecializations specialization;
        if(mask&1) specialization.add_define("FIRST", shader::ShaderSpecialization::define(false));
        if(mask&2) specialization.add_define("SECOND", shader::ShaderSpecialization::define());
        draw(shader::Shader::from_wgsl(source,"conditional_graphics/presence.wgsl"),{},
            std::span<const wgpu::BindGroup>{},1,1,std::move(specialization));
        ASSERT_EQ(pixels.size(),1u);
        const auto expected=mask&1?std::array<float,4>{1,0,0,1}:mask&2?
            std::array<float,4>{0,1,0,1}:std::array<float,4>{0,0,1,1};
        EXPECT_EQ(pixels[0],expected);
    }
}
TEST_P(WgslConditionalPipelines, CompactTypedComparisonsProduceTheSelectedGraphicsOutput) {
    const std::string source=std::string{R"wgsl(
#if QUALITY<0
fn selected_color()->vec4<f32> { return vec4(1.0,0.0,0.0,1.0); }
#else if QUALITY==0
fn selected_color()->vec4<f32> { return vec4(0.0,1.0,0.0,1.0); }
#else
fn selected_color()->vec4<f32> { return vec4(0.0,0.0,1.0,1.0); }
#endif
)wgsl"}+std::string(vertex);
    for(const auto value:std::array{-3,0,5}) {
        SCOPED_TRACE(value);
        draw(shader::Shader::from_wgsl(source,"conditional_graphics/comparison.wgsl"),{},
            std::span<const wgpu::BindGroup>{},1,1,
            shader::ShaderSpecializations{}.add_define("QUALITY", shader::ShaderSpecialization::define(value)));
        ASSERT_EQ(pixels.size(),1u);
        const auto expected=value<0?std::array<float,4>{1,0,0,1}:value==0?
            std::array<float,4>{0,1,0,1}:std::array<float,4>{0,0,1,1};
        EXPECT_EQ(pixels[0],expected);
    }
}
INSTANTIATE_TEST_SUITE_P(Backends,WgslConditionalPipelines,testing::Values(render::Backends::Vulkan,render::Backends::Dx12));
} // namespace
