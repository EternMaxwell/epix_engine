#include "../../render/header/shared_shader_libraries_fixture.hpp"
#include "tonemapping_reference.hpp"
#include <epix/core_graph.hpp>
#include <cmath>
#include <string>
#include <unordered_set>

namespace {
using namespace shared_shader_test;
namespace cg = epix::core_graph;
namespace rr = render::render_resource;
struct Method { cg::Tonemapping value; const char* definition; };
constexpr std::array methods{
    Method{cg::Tonemapping::None,"TONEMAP_METHOD_NONE"},
    Method{cg::Tonemapping::Reinhard,"TONEMAP_METHOD_REINHARD"},
    Method{cg::Tonemapping::ReinhardLuminance,"TONEMAP_METHOD_REINHARD_LUMINANCE"},
    Method{cg::Tonemapping::AcesFitted,"TONEMAP_METHOD_ACES_FITTED"},
    Method{cg::Tonemapping::AgX,"TONEMAP_METHOD_AGX"},
    Method{cg::Tonemapping::SomewhatBoringDisplayTransform,"TONEMAP_METHOD_SOMEWHAT_BORING_DISPLAY_TRANSFORM"},
    Method{cg::Tonemapping::TonyMcMapface,"TONEMAP_METHOD_TONY_MC_MAPFACE"},
    Method{cg::Tonemapping::BlenderFilmic,"TONEMAP_METHOD_BLENDER_FILMIC"}};

constexpr std::string_view slang_consumer = R"slang(
import epix.tonemapping;
import epix.view;
struct Inputs { float4 colors[16]; float4 grading[10]; };
[[vk::binding(0,0)]] ConstantBuffer<Inputs> inputs;
[[vk::binding(1,0)]] Texture3D<float4> dt_lut_texture;
[[vk::binding(2,0)]] SamplerState dt_lut_sampler;
epix::view::ColorGrading make_grading() {
    epix::view::ColorGrading g;
    g.balance=transpose(float3x3(inputs.grading[0].xyz,inputs.grading[1].xyz,inputs.grading[2].xyz));
    g.saturation=inputs.grading[3].xyz;g.contrast=inputs.grading[4].xyz;
    g.gamma=inputs.grading[5].xyz;g.gain=inputs.grading[6].xyz;g.lift=inputs.grading[7].xyz;
    g.midtone_range=inputs.grading[8].xy;g.exposure=inputs.grading[8].z;
    g.hue=inputs.grading[8].w;g.post_saturation=inputs.grading[9].x;
    return g;
}
[shader("vertex")] float4 vertex(uint id:SV_VulkanVertexID):SV_Position {
    return float4(id==1u?3.0:-1.0,id==2u?3.0:-1.0,0.0,1.0);
}
[shader("fragment")] float4 fragment(float4 pos:SV_Position):SV_Target {
    float4 color=inputs.colors[uint(pos.x)];
#ifdef TEST_EXPORTED_HELPERS
    float3 rgb=epix::tonemapping::convertNormalizedLog2ToOpenDomain(color.rgb,-3.0,4.0);
    rgb+=epix::tonemapping::rgb_to_srgb_simple(color.rgb);
    rgb+=epix::tonemapping::tonemap_curve3_(color.rgb);
    rgb+=epix::tonemapping::saturation(color.rgb,0.6);
    rgb+=float3(epix::tonemapping::LEVEL_MARGIN,epix::tonemapping::LEVEL_MARGIN_DIV,
        epix::tonemapping::TONY_MC_MAPFACE_LUT_DIMS)*0.01;
    return float4(rgb,color.a);
#else
#ifdef TEST_TEMPORARY_GRADING
    return epix::tonemapping::tone_mapping(color,make_grading(),dt_lut_texture,dt_lut_sampler);
#else
    epix::view::ColorGrading g=make_grading();
#ifdef TEST_INVERSE
    return epix::tonemapping::approximate_inverse_tone_mapping(color,g,dt_lut_texture,dt_lut_sampler);
#else
    return epix::tonemapping::tone_mapping(color,g,dt_lut_texture,dt_lut_sampler);
#endif
#endif
#endif
}
)slang";

constexpr std::string_view native_consumer = R"wgsl(
struct Inputs { colors:array<vec4<f32>,16>, grading:array<vec4<f32>,10>, }
@group(0) @binding(0) var<uniform> inputs:Inputs;
@group(0) @binding(1) var dt_lut_texture:texture_3d<f32>;
@group(0) @binding(2) var dt_lut_sampler:sampler;
fn make_grading()->ColorGrading {
    return ColorGrading(mat3x3(inputs.grading[0].xyz,inputs.grading[1].xyz,inputs.grading[2].xyz),
        inputs.grading[3].xyz,inputs.grading[4].xyz,inputs.grading[5].xyz,
        inputs.grading[6].xyz,inputs.grading[7].xyz,inputs.grading[8].xy,
        inputs.grading[8].z,inputs.grading[8].w,inputs.grading[9].x);
}
@vertex fn vertex(@builtin(vertex_index) id:u32)->@builtin(position) vec4<f32> {
    let p=array(vec2(-1.0,-1.0),vec2(3.0,-1.0),vec2(-1.0,3.0));return vec4(p[id],0.0,1.0);
}
@fragment fn fragment(@builtin(position) pos:vec4<f32>)->@location(0) vec4<f32> {
    let color=inputs.colors[u32(pos.x)];
)wgsl";

struct Inputs {
    std::array<std::array<float,4>,16> colors{{
        {0.8f,0.25f,0.5f,0.3f},{1,0.1f,0.5f,0.4f},{0.2f,0.8f,0.4f,0.5f},{0.3f,0.2f,0.9f,0.6f},
        {4,2,0.5f,0.7f},{0.1f,3,0.2f,0.8f},{0.05f,0.2f,8,0.9f},{16,0.4f,2,1},
        {0.02f,0.04f,0.01f,0.1f},{0.2f,0.6f,0.9f,0.2f},{0.9f,0.8f,0.7f,0.3f},{0.1f,0.2f,0.3f,0.4f},
        {0.7f,0.3f,0.2f,0.5f},{0.25f,0.8f,0.125f,0.6f},{0.00001f,0.00003f,0.0001f,0.7f},
        {0.1f,0.08f,0.12f,0.8f}}};
    std::array<std::array<float,4>,10> grading{{
        {1,0,0,0},{0,1,0,0},{0,0,1,0},{1,1,1,0},{1,1,1,0},
        {1,1,1,0},{1,1,1,0},{0,0,0,0},{0.2f,0.8f,0,0},{1,0,0,0}}};
};

class TonemappingConsumers : public Graphics, public testing::WithParamInterface<render::Backends> {
 protected:
    Inputs values;
    void start() {
        initialize(GetParam());
        ASSERT_TRUE(device);
        ASSERT_TRUE(device.hasFeature(wgpu::FeatureName::eFloat32Filterable));
        app.add_plugins(cg::TonemappingPlugin{});
    }
    void grade() {
        values.grading={{{1,0.4f,0.2f,0},{0.2f,1,0.3f,0},{0.3f,0.1f,1.1f,0},
            {0.8f,1.1f,0.9f,0},{1.05f,0.95f,1.1f,0},{1.1f,0.95f,1.05f,0},
            {0.9f,1.1f,1.02f,0},{0.01f,0.02f,-0.01f,0},{0.2f,0.8f,0.35f,0.1f},{0.85f,0,0,0}}};
    }
    void compare(Method method,std::vector<shader::ShaderDefVal> extra={},std::string mode="forward") {
        SCOPED_TRACE(method.definition);
        SCOPED_TRACE(mode);
        const auto& luts=app.resource<cg::TonemappingLuts>();
        const epix::image::Image* image=nullptr;
        const auto& images=app.resource<assets::Assets<epix::image::Image>>();
        if(method.value==cg::Tonemapping::AgX) image=&images.get(luts.agx.id())->get();
        if(method.value==cg::Tonemapping::TonyMcMapface) image=&images.get(luts.tony_mc_mapface.id())->get();
        if(method.value==cg::Tonemapping::BlenderFilmic) image=&images.get(luts.blender_filmic.id())->get();
        const wgpu::Extent3D size=image?wgpu::Extent3D{image->width(),image->height(),image->depth()}:wgpu::Extent3D{1,1,1};
        const auto texture=device.createTexture(wgpu::TextureDescriptor{}.setDimension(wgpu::TextureDimension::e3D)
            .setSize(size).setFormat(wgpu::TextureFormat::eRGBA32Float)
            .setUsage(wgpu::TextureUsage::eTextureBinding|wgpu::TextureUsage::eCopyDst));
        const std::array<float,4> placeholder{1,0,1,1};
        const auto bytes=image?image->raw_view():std::as_bytes(std::span{placeholder});
        queue.writeTexture(wgpu::TexelCopyTextureInfo{}.setTexture(texture),bytes.data(),bytes.size(),
            wgpu::TexelCopyBufferLayout{}.setBytesPerRow(size.width*16).setRowsPerImage(size.height),size);
        const auto view=texture.createView();
        const auto sampler=device.createSampler(wgpu::SamplerDescriptor{}.setMinFilter(wgpu::FilterMode::eLinear)
            .setMagFilter(wgpu::FilterMode::eLinear).setAddressModeU(wgpu::AddressMode::eClampToEdge)
            .setAddressModeV(wgpu::AddressMode::eClampToEdge).setAddressModeW(wgpu::AddressMode::eClampToEdge));
        const auto uniform=device.createBuffer(wgpu::BufferDescriptor{}.setSize(sizeof(values))
            .setUsage(wgpu::BufferUsage::eUniform|wgpu::BufferUsage::eCopyDst));
        queue.writeBuffer(uniform,0,&values,sizeof(values));
        const auto layout=render::BindGroupLayoutDescriptor::create("native tonemapping consumer",
            std::array{rr::binding_types::uniform_buffer(false,sizeof(values)).build(0,wgpu::ShaderStage::eFragment),
                rr::binding_types::texture_3d(wgpu::TextureSampleType::eFloat).build(1,wgpu::ShaderStage::eFragment),
                rr::binding_types::sampler(wgpu::SamplerBindingType::eFiltering).build(2,wgpu::ShaderStage::eFragment)});
        const auto group=device.createBindGroup(wgpu::BindGroupDescriptor{}.setLayout(
            app.resource<render::PipelineServer>().get_bind_group_layout(layout)).setEntries(std::array{
                wgpu::BindGroupEntry{}.setBinding(0).setBuffer(uniform).setSize(sizeof(values)),
                wgpu::BindGroupEntry{}.setBinding(1).setTextureView(view),wgpu::BindGroupEntry{}.setBinding(2).setSampler(sampler)}));
        std::unordered_set<std::string> definitions{method.definition};
        for(const auto& def:extra) definitions.insert(def.name);
        auto native=tonemapping_reference::specialize(definitions)+std::string(native_consumer);
        if(mode=="helpers") native+=R"wgsl(
    var rgb=convertNormalizedLog2ToOpenDomain(color.rgb,-3.0,4.0);
    rgb+=rgb_to_srgb_simple(color.rgb);rgb+=tonemap_curve3_(color.rgb);rgb+=saturation(color.rgb,0.6);
    rgb+=vec3(LEVEL_MARGIN,LEVEL_MARGIN_DIV,TONY_MC_MAPFACE_LUT_DIMS)*0.01;
    return vec4(rgb,color.a);
})wgsl";
        else native+=mode=="inverse"?"return approximate_inverse_tone_mapping(color,make_grading());}\n":
            "return tone_mapping(color,make_grading());}\n";
        draw(shader::Shader::from_wgsl(std::move(native),"tonemapping_reference/consumer.wgsl"),{layout},std::array{group},16,1);
        ASSERT_EQ(pixels.size(),16u);
        const auto reference=pixels;
        extra.emplace_back(method.definition);
        draw(shader::Shader::from_slang(std::string(slang_consumer),"tonemapping_consumer/imported.slang"),
            {layout},std::array{group},16,1,std::move(extra));
        ASSERT_EQ(pixels.size(),reference.size());
        for(unsigned i=0;i<16;++i) for(unsigned c=0;c<4;++c) {
            if(std::isnan(reference[i][c])) {EXPECT_TRUE(std::isnan(pixels[i][c]))<<i<<':'<<c;continue;}
            if(std::isinf(reference[i][c])) {EXPECT_EQ(pixels[i][c],reference[i][c])<<i<<':'<<c;continue;}
            ASSERT_TRUE(std::isfinite(reference[i][c]))<<i<<':'<<c;
            EXPECT_NEAR(pixels[i][c],reference[i][c],3e-4f*std::max(1.0f,std::abs(reference[i][c])))<<i<<':'<<c;
        }
    }
};

TEST_P(TonemappingConsumers, ForwardMethodsMatchNative) {
    start();ASSERT_TRUE(device);
    for(const auto method:methods) { compare(method); if(HasFatalFailure()) return; }
}
TEST_P(TonemappingConsumers, GradedForwardMethodsMatchNative) {
    start();ASSERT_TRUE(device);grade();
    for(const auto method:methods) {
        compare(method,{shader::ShaderDefVal{"WHITE_BALANCE"},
            shader::ShaderDefVal{"HUE_ROTATE"},shader::ShaderDefVal{"SECTIONAL_COLOR_GRADING"}});
        if(HasFatalFailure()) return;
    }
}
TEST_P(TonemappingConsumers, InverseMethodsMatchNative) {
    start();ASSERT_TRUE(device);
    for(const auto method:methods) {
        compare(method,{shader::ShaderDefVal{"TEST_INVERSE"}},"inverse");
        if(HasFatalFailure()) return;
    }
    grade();
    for(const auto method:methods) {
        compare(method,{shader::ShaderDefVal{"TEST_INVERSE"},shader::ShaderDefVal{"WHITE_BALANCE"},
            shader::ShaderDefVal{"HUE_ROTATE"},shader::ShaderDefVal{"SECTIONAL_COLOR_GRADING"}},"inverse");
        if(HasFatalFailure()) return;
    }
}
TEST_P(TonemappingConsumers, ReturnedGradingMayBePassedByValue) {
    start();ASSERT_TRUE(device);
    compare(methods[0],{shader::ShaderDefVal{"TEST_TEMPORARY_GRADING"}});
}
TEST_P(TonemappingConsumers, HueRotationMatchesNative) {
    start();ASSERT_TRUE(device);
    for(const float hue:std::array{-3.0f,-1.0f,0.1f,3.0f}) {
        SCOPED_TRACE(hue);values.grading[8][3]=hue;
        compare(methods[0],{shader::ShaderDefVal{"HUE_ROTATE"}});
        if(HasFatalFailure()) return;
    }
}
TEST_P(TonemappingConsumers, BlackInverseMatchesNative) {
    start();ASSERT_TRUE(device);values.colors[0]={0,0,0,0.37f};
    compare(methods[0],{shader::ShaderDefVal{"TEST_INVERSE"}},"inverse");
}
TEST_P(TonemappingConsumers, ImportedHelpersMatchNative) {
    start();ASSERT_TRUE(device);
    compare(methods[0],{shader::ShaderDefVal{"TEST_EXPORTED_HELPERS"}},"helpers");
}
INSTANTIATE_TEST_SUITE_P(Backends,TonemappingConsumers,testing::Values(render::Backends::Vulkan,render::Backends::Dx12));
} // namespace
