// Three real mesh materials consume the production shadow libraries. Controlled
// depth maps isolate library behavior from the unfinished shadow draw producers.
#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/camera.hpp>
#include <epix/core_graph.hpp>
#include <epix/image.hpp>
#include <epix/input.hpp>
#include <epix/mesh.hpp>
#include <epix/pbr/cluster.hpp>
#include <epix/pbr/light_meta.hpp>
#include <epix/pbr/material_plugin.hpp>
#include <epix/pbr/mesh_pipeline_resource.hpp>
#include <epix/pbr/pbr_plugin.hpp>
#include <epix/render.hpp>
#include <epix/sdl3/core.hpp>
#include <epix/sdl3/render.hpp>
#include <epix/shader.hpp>
#include <epix/time.hpp>
#include <epix/transform.hpp>
#include <epix/window.hpp>
#include <algorithm>
#include <array>
#include <expected>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <vector>

using namespace epix;
enum class ShadowFilter { Hardware,Gaussian,Temporal };
struct ShadowMaterial : pbr::Material<ShadowMaterial> {
    ShadowFilter filter=ShadowFilter::Hardware;
    static shader::ShaderRef fragment_shader() {
        return shader::ShaderRef::from_str("embedded://examples/shadow_library_panels.slang");
    }
    static std::expected<void,render::SpecializedMeshPipelineError> specialize(
        const pbr::MaterialPipeline&,render::RenderPipelineDescriptor&,
        const mesh::MeshVertexBufferLayoutRef&,pbr::MaterialPipelineKey<ShadowMaterial>);
};
template<>
struct render::render_resource::AsBindGroup<ShadowMaterial> : render::render_resource::AsBindGroupBase {
    using Data=ShadowFilter;
    using Param=std::tuple<>;
    static constexpr std::string_view label() {return "shadow library material";}
    static Data bind_group_data(const ShadowMaterial& material) {return material.filter;}
    static std::vector<wgpu::BindGroupLayoutEntry> layout_entries(const wgpu::Device&,bool) {return {};}
    static std::expected<render::render_resource::UnpreparedBindGroup,render::render_resource::AsBindGroupError>
    unprepared_bind_group(const wgpu::Device&,const wgpu::BindGroupLayout&,const ShadowMaterial&,Param&,bool) {
        return render::render_resource::UnpreparedBindGroup{};
    }
};
std::expected<void,render::SpecializedMeshPipelineError> ShadowMaterial::specialize(
    const pbr::MaterialPipeline&,render::RenderPipelineDescriptor& descriptor,
    const mesh::MeshVertexBufferLayoutRef& layout,pbr::MaterialPipelineKey<ShadowMaterial> key) {
    // Static storage avoids the MSVC 19.53 selector failure reproduced under
    // tmp; the automatic constexpr table can erase unrelated definitions.
    static constexpr std::array filters{"SHADOW_FILTER_METHOD_HARDWARE_2X2","SHADOW_FILTER_METHOD_GAUSSIAN","SHADOW_FILTER_METHOD_TEMPORAL"};
    const auto select=[&](std::vector<shader::ShaderDefVal>& defs) {
        std::erase_if(defs,[&](const auto& def) {return std::ranges::find(filters,def.name)!=filters.end();});
        defs.emplace_back(filters[static_cast<unsigned>(key.bind_group_data)]);
    };
    // The material changes only fragment filtering; retain the mesh vertex
    // pipeline's definitions and cache identity.
    if(descriptor.fragment) select(descriptor.fragment->shader_defs);
    spdlog::info("[shadow-scene] filter={} uv0={}",static_cast<unsigned>(key.bind_group_data),
        layout.value->contains(mesh::Mesh::ATTRIBUTE_UV_0));
    return {};
}

namespace {

constexpr std::string_view depth_source=R"wgsl(
struct Pattern { layer:f32,width:f32,padding:vec2<f32> }
@group(0) @binding(0) var<uniform> pattern:Pattern;
@vertex fn vertex(@builtin(vertex_index) id:u32)->@builtin(position) vec4<f32> {
    let p=array(vec2(-1.0,-1.0),vec2(3.0,-1.0),vec2(-1.0,3.0));
    return vec4(p[id],0.0,1.0);
}
@fragment fn depth(@builtin(position) p:vec4<f32>)->@builtin(frag_depth) f32 {
    return 0.1+0.025*pattern.layer+select(0.0,0.48,p.x>=pattern.width*0.5)+
        select(0.0,0.1,p.y>=pattern.width*0.5);
}
)wgsl";

constexpr std::string_view panel_source=R"slang(
import epix.shadows;
import epix.shadow_sampling;
import epix.utils;
import epix.maths;
import epix.forward_io;
[shader("fragment")]
float4 fragment(epix::forward_io::VertexOutput input):SV_Target {
    float2 uv=float2(input.uv.x,1.0-input.uv.y);
    uint row=min(uint(uv.y*4.0),3u);
    uv.y=frac(uv.y*4.0);
    if(any(uv<float2(0.06))||any(uv>float2(0.94))) return float4(0.025,0.025,0.025,1.0);
    uv=(uv-0.06)/0.88;
    float value;
    if(row==0u) {
        value=epix::shadow_sampling::sample_shadow_map(uv,0.05+uv.y*0.9,0,1.0/64.0);
    } else if(row==1u) {
        uint face=min(uint(uv.x*6.0),5u);
        float3 direction=epix::utils::sample_cube_dir(float2(frac(uv.x*6.0),uv.y),face);
        float4 receiver=float4(direction*(0.25+2.0*uv.y),1.0);
        value=epix::shadows::fetch_point_shadow(0u,receiver,float3(0.0,0.0,1.0));
    } else if(row==2u) {
        float3 forward=-float3(0.3,sqrt(0.75),0.4);
        float3x3 basis=epix::maths::orthonormalize(forward);
        float3 local=float3((uv*2.0-1.0)*1.2,-1.0)*(0.12+0.8*uv.y);
        float4 receiver=float4(mul(basis,local),1.0);
        value=epix::shadows::fetch_spot_shadow(1u,receiver,float3(0.0,0.0,1.0),0.1);
    } else {
        float4 receiver=float4(uv*2.0-1.0,0.0,1.0);
        value=epix::shadows::fetch_directional_shadow(0u,receiver,float3(0.0,0.0,1.0),-14.0*uv.x);
    }
    return float4(value,value,value,1.0);
}
)slang";

struct ControlledShadows {
    assets::Handle<shader::Shader> depth_shader;
    std::optional<render::CachedPipelineId> depth_pipeline;
    render::BindGroupLayoutDescriptor depth_layout;
    wgpu::Texture point_texture,directional_texture;
    wgpu::TextureView point_view,directional_view;
    std::vector<wgpu::Buffer> buffers;
    std::vector<wgpu::BindGroup> pattern_groups;
    std::vector<wgpu::TextureView> pattern_views;
    pbr::GpuLights lights_data;
    std::vector<pbr::GpuClusterableObject> objects_data;
    bool ready=false;

    void initialize(const wgpu::Device& device,const wgpu::Queue& queue,const render::PipelineServer& server) {
        const auto make_buffer=[&](const void* data,std::size_t size) {
            auto buffer=device.createBuffer(wgpu::BufferDescriptor{}.setSize(size)
                .setUsage(wgpu::BufferUsage::eUniform|wgpu::BufferUsage::eCopyDst));
            queue.writeBuffer(buffer,0,data,size);
            buffers.push_back(buffer);
            return buffer;
        };
    pbr::GpuLights lights{};
    lights.n_directional_lights=1;
    lights.spot_light_shadowmap_offset=2;
    auto& light=lights.directional_lights[0];
    light.num_cascades=4;
    light.cascades_overlap_proportion=0.25f;
    light.dir_to_light=glm::normalize(glm::vec3(0.3f,0.4f,1.0f));
    light.soft_shadow_size=0.3f;
    for(unsigned index=0;index<4;++index) {
        auto& cascade=light.cascades[index];
        cascade.far_bound=std::array{1.0f,3.0f,6.0f,12.0f}[index];
        cascade.texel_size=1.0f/64.0f;
        cascade.clip_from_world=glm::mat4{
            glm::vec4(1,0,0,0),glm::vec4(0,1,0,0),
            glm::vec4(0,0,0,0),glm::vec4(0,0,0.1125f,1)};
    }
    pbr::GpuClusterableObjectsUniform objects{};
    for(unsigned index=0;index<2;++index) {
        auto& object=objects.data[index];
        object.position_radius=glm::vec4(0,0,0,0.05f);
        object.spot_light_tan_angle=1.2f;
        object.shadow_map_near_z=0.1f;
        object.shadow_depth_bias=0.005f;
        object.shadow_normal_bias=0.0025f;
        object.soft_shadow_size=0.3f;
    }
    objects.data[0].light_custom_data=glm::vec4(0,-1,0.2f,0);
    objects.data[1].light_custom_data=glm::vec4(0.3f,0.4f,0,0);

        light.flags=pbr::DirectionalLightFlags::SHADOWS_ENABLED;
        lights_data=lights;
        objects_data={objects.data[0],objects.data[1]};
        const auto make_depth=[&](unsigned layers) {
            return device.createTexture(wgpu::TextureDescriptor{}.setSize({64,64,layers})
                .setFormat(wgpu::TextureFormat::eDepth32Float)
                .setUsage(wgpu::TextureUsage::eRenderAttachment|wgpu::TextureUsage::eTextureBinding));
        };
        point_texture=make_depth(12);directional_texture=make_depth(8);
        point_view=point_texture.createView(wgpu::TextureViewDescriptor{}.setDimension(wgpu::TextureViewDimension::eCubeArray));
        directional_view=directional_texture.createView(wgpu::TextureViewDescriptor{}.setDimension(wgpu::TextureViewDimension::e2DArray));
    depth_layout=render::BindGroupLayoutDescriptor::create("controlled depth pattern",std::array{
        wgpu::BindGroupLayoutEntry{}.setBinding(0).setVisibility(wgpu::ShaderStage::eFragment)
            .setBuffer(wgpu::BufferBindingLayout{}.setType(wgpu::BufferBindingType::eUniform).setMinBindingSize(16))});
    for(const auto& texture:std::array{point_texture,directional_texture}) for(unsigned layer=0;layer<texture.getDepthOrArrayLayers();++layer) {
        const std::array data{float(layer),64.0f,0.0f,0.0f};
        auto buffer=make_buffer(data.data(),sizeof(data));
        pattern_groups.push_back(device.createBindGroup(wgpu::BindGroupDescriptor{}
            .setLayout(server.get_bind_group_layout(depth_layout)).setEntries(std::array{
                wgpu::BindGroupEntry{}.setBinding(0).setBuffer(buffer).setSize(sizeof(data))})));
        pattern_views.push_back(texture.createView(wgpu::TextureViewDescriptor{}.setDimension(wgpu::TextureViewDimension::e2D)
            .setBaseArrayLayer(layer).setArrayLayerCount(1)));
    }
    depth_pipeline=server.queue_render_pipeline(render::RenderPipelineDescriptor{
        .label="controlled shadow depth pattern",.layouts={depth_layout},
        .vertex=render::VertexState{.shader=depth_shader,.entry_point=std::string("vertex")},
        .primitive=wgpu::PrimitiveState{}.setTopology(wgpu::PrimitiveTopology::eTriangleList),
        .depth_stencil=wgpu::DepthStencilState{}.setFormat(wgpu::TextureFormat::eDepth32Float)
            .setDepthWriteEnabled(wgpu::OptionalBool::eTrue).setDepthCompare(wgpu::CompareFunction::eAlways),
        .fragment=render::FragmentState{.shader=depth_shader,.entry_point=std::string("depth")}});
    }
    void render_depth(const wgpu::Device& device,const wgpu::Queue& queue,const render::PipelineServer& server) {
        if(ready) return;
        const auto pipeline=server.get_render_pipeline(*depth_pipeline);
        if(!pipeline) return;
        const auto encoder=device.createCommandEncoder();
        for(std::size_t layer=0;layer<pattern_views.size();++layer) {
            const auto pass=encoder.beginRenderPass(wgpu::RenderPassDescriptor{}.setDepthStencilAttachment(
                render::render_resource::DepthAttachment{pattern_views[layer],0.0f}.get_attachment(wgpu::StoreOp::eStore)));
            pass.setPipeline(pipeline->get().pipeline());
            pass.setBindGroup(0,pattern_groups[layer],std::span<const std::uint32_t>{});
            pass.draw(3,1,0,0);pass.end();
        }
        queue.submit(encoder.finish());
        ready=true;
    }
};
void prepare_controlled_shadows(ecs::ResMut<ControlledShadows> scene,ecs::Res<wgpu::Device> device,
    ecs::Res<wgpu::Queue> queue,ecs::Res<render::PipelineServer> server,ecs::ResMut<pbr::LightMeta> lights,
    ecs::ResMut<pbr::GlobalClusterableObjectMeta> objects,ecs::ResMut<render::GlobalsBuffer> globals,
    ecs::Query<ecs::Item<pbr::ViewShadowBindings&,pbr::ViewLightsUniformOffset&>> views) {
    if(!scene->depth_pipeline) scene->initialize(*device,*queue,*server);
    scene->render_depth(*device,*queue,*server);
    lights->view_gpu_lights.clear();
    const auto offset=lights->view_gpu_lights.push(scene->lights_data);
    lights->view_gpu_lights.write_buffer(*device,*queue);
    objects->gpu_clusterable_objects.set(scene->objects_data);
    objects->gpu_clusterable_objects.write_buffer(*device,*queue);
    // Only this reference scene's temporal seed is fixed, for stable captures.
    globals->buffer.get_mut().frame_count=19;
    globals->buffer.write_buffer(*device,*queue);
    for(auto&& [bindings,uniform]:views.iter()) {
        bindings.point_light_depth_texture=scene->point_texture;
        bindings.point_light_depth_texture_view=scene->point_view;
        bindings.directional_light_depth_texture=scene->directional_texture;
        bindings.directional_light_depth_texture_view=scene->directional_view;
        uniform.offset=offset;
    }
}
struct ControlledShadowPlugin {
    void attach(app::App& app) {
        auto depth=app.resource_mut<assets::Assets<shader::Shader>>().emplace(
            shader::Shader::from_wgsl(std::string(depth_source),"controlled-shadow-depth.wgsl"));
        app.resource_mut<assets::EmbeddedAssetRegistry>().insert_asset_static(
            "examples/shadow_library_panels.slang",std::as_bytes(std::span{panel_source}));
        if(auto render_app=app.get_sub_app_mut(render::Render)) {
            render_app->get().world_mut().insert_resource(ControlledShadows{.depth_shader=std::move(depth)});
            render_app->get().add_systems(render::Render,ecs::into(prepare_controlled_shadows)
                .in_set(render::RenderSystems::PrepareBindGroups).before(pbr::prepare_mesh_view_bind_groups)
                .set_name("prepare controlled shadow scene"));
        }
    }
};
void setup(ecs::Commands commands,ecs::ResMut<assets::Assets<mesh::Mesh>> meshes,
    ecs::ResMut<assets::Assets<ShadowMaterial>> materials) {
    const auto panel=meshes->emplace(mesh::Cuboid(2.4f,3.2f,0.01f).mesh().build());
    for(unsigned column=0;column<3;++column) {
        ShadowMaterial material;material.filter=static_cast<ShadowFilter>(column);
        commands.spawn(mesh::Mesh3d{panel},pbr::MeshMaterial3d<ShadowMaterial>{materials->emplace(material)},
            transform::Transform::from_xyz((float(column)-1.0f)*2.6f,-0.4f,0));
    }
    commands.spawn(camera::Camera3d{},
        camera::Projection::orthographic(camera::OrthographicProjection{.scaling_mode=camera::ScalingMode::FixedVertical{4.5f}}),
        transform::Transform::from_xyz(0,0,6),core_graph::Tonemapping::None,core_graph::DebandDither::Disabled,
        render::view::Msaa::Off);
}
}  // namespace

int main(int argc,char** argv) {
    bool uniform=false;
    for(int index=1;index<argc;++index) {
        if(std::string_view(argv[index])=="--uniform") uniform=true;
        else throw std::invalid_argument("Expected --uniform or no arguments");
    }
    auto app=app::App::create();
    window::Window primary;
    primary.title="Shadow filters: hardware / Gaussian / temporal; rows: map, point, spot, cascades";
    primary.size={1280,720};
    render::WgpuSettings settings;
    if(uniform) {auto limits=settings.limits;limits.maxStorageBuffersPerShaderStage=0;settings.constrained_limits=limits;}
    app.add_plugins(app::TaskPoolPlugin{},
        window::WindowPlugin{.primary_window=primary,.exit_condition=window::ExitCondition::OnPrimaryClosed},
        input::InputPlugin{},time::TimePlugin{},sdl3::SDL3Plugin{},sdl3::SDL3RenderPlugin{},transform::TransformPlugin{},
        camera::CameraPlugin{},assets::AssetPlugin{},image::ImagePlugin{},mesh::MeshPlugin{},render::FrameCountPlugin{},
        render::RenderPlugin{.render_creation=render::RenderCreation::automatic(std::move(settings)),
            .synchronous_pipeline_compilation=true},core_graph::CoreGraphPlugin{},pbr::MaterialPlugin<ShadowMaterial>{});
    wgpu::Limits limits{};
    if(app.resource<wgpu::Device>().getLimits(&limits)!=wgpu::Status::eSuccess) throw std::runtime_error("Cannot query example device");
    if(uniform&&limits.maxStorageBuffersPerShaderStage!=0) throw std::runtime_error("Uniform device limit was not applied");
    spdlog::info("[shadow-scene] maxStorageBuffersPerShaderStage={}",limits.maxStorageBuffersPerShaderStage);
    app.add_plugins(pbr::PbrPlugin{.supports_storage_buffers=limits.maxStorageBuffersPerShaderStage>=3},ControlledShadowPlugin{});
    app.add_systems(app::Startup,ecs::into(setup));
    app.run();
}
