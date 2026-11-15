// Real lightmapped mesh panels: nearest, linear, bicubic and an atlas rectangle.
// The baked image is synthetic; extraction, upload, mesh records and bind groups
// are production paths. StandardMaterial and shadow producers are not required.
// --limited-arrays and --no-nonuniform exercise scalar fallback without changing
// the panels, despite TextureBindingArray remaining enabled on the device.
#include <epix/app.hpp>
#include <epix/assets.hpp>
#include <epix/camera.hpp>
#include <epix/core_graph.hpp>
#include <epix/image.hpp>
#include <epix/input.hpp>
#include <epix/mesh.hpp>
#include <epix/pbr/clustered_decal.hpp>
#include <epix/pbr/directional_light.hpp>
#include <epix/pbr/light_cluster.hpp>
#include <epix/pbr/lightmap.hpp>
#include <epix/pbr/light_probe.hpp>
#include <epix/pbr/material_plugin.hpp>
#include <epix/pbr/mesh_pipeline_resource.hpp>
#include <epix/pbr/pbr_plugin.hpp>
#include <epix/pbr/point_light.hpp>
#include <epix/pbr/spot_light.hpp>
#include <epix/render.hpp>
#include <epix/sdl3/core.hpp>
#include <epix/sdl3/render.hpp>
#include <epix/shader.hpp>
#include <epix/time.hpp>
#include <epix/transform.hpp>
#include <epix/window.hpp>
#include <array>
#include <expected>
#include <span>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <vector>

using namespace epix;

struct LightmapMaterial : pbr::Material<LightmapMaterial> {
    static shader::ShaderRef fragment_shader() {
        return shader::ShaderRef::from_str("embedded://examples/lightmap_library_panels.slang");
    }
};
struct LightmapSceneSettings { bool batch=false; };
template<>
struct render::render_resource::AsBindGroup<LightmapMaterial> : render::render_resource::AsBindGroupBase {
    using Data=std::monostate;
    using Param=std::tuple<>;
    static constexpr std::string_view label() {return "lightmap library material";}
    static Data bind_group_data(const LightmapMaterial&) {return {};}
    static std::vector<wgpu::BindGroupLayoutEntry> layout_entries(const wgpu::Device&,bool) {return {};}
    static std::expected<render::render_resource::UnpreparedBindGroup,render::render_resource::AsBindGroupError>
    unprepared_bind_group(const wgpu::Device&,const wgpu::BindGroupLayout&,const LightmapMaterial&,Param&,bool) {
        return render::render_resource::UnpreparedBindGroup{};
    }
};

namespace {
constexpr std::string_view panel_shader=R"slang(
import epix.lightmap;
import epix.forward_io;
[shader("fragment")]
float4 fragment(epix::forward_io::VertexOutput input):SV_Target {
    float2 uv=input.uv_b;
    uint row=min(uint(uv.y*3.0),2u);
    uv.y=frac(uv.y*3.0);
    if(any(uv<float2(0.04))||any(uv>float2(0.96))) return float4(0.025,0.025,0.025,1.0);
    uv=(uv-0.04)/0.92;
    float exposure=row==0u?0.3:(row==1u?0.8:1.4);
    return float4(lightmap(uv,exposure,input.instance_index),1.0);
}
)slang";

void verify_lightmap_capabilities(ecs::Res<pbr::RenderLightmaps> lightmaps, ecs::Res<pbr::MeshPipeline> pipeline,
                                  ecs::Res<pbr::SpecializedMaterialPipelineCache> cache,
                                  ecs::Res<render::PipelineServer> pipelines,
                                  ecs::Local<unsigned> consecutive, ecs::Local<bool> reported) {
    if (*reported || lightmaps->render_lightmaps.size()!=4 || !lightmaps->pending_lightmaps.empty()) return;
    if (lightmaps->bindless_supported || pipeline->binding_arrays_are_usable || lightmaps->slabs.size()!=4) {
        throw std::runtime_error("Lightmap and mesh pipeline must agree on scalar lightmap bindings");
    }
    for (const auto& slab:lightmaps->slabs) {
        if (slab.lightmaps.size()!=1) throw std::runtime_error("Scalar lightmaps require one slot per slab");
    }
    unsigned meshes=0;
    bool ready=true;
    for (const auto& [view,entries]:cache->map) {
        for (const auto& [entity,entry]:entries.map) {
            ++meshes;
            ready=ready&&pipelines->get_render_pipeline(entry.second).has_value();
        }
    }
    if (meshes!=4||!ready) {*consecutive=0;return;}
    // Require complete ready frames, not merely uploaded images, before capture.
    if (++*consecutive<3) return;
    spdlog::info("[lightmap-capabilities-ready] meshes=4 bindless=false slabs=4 slots_per_slab=1 unchanged_scene=true");
    *reported=true;
}

void setup(ecs::Commands commands,ecs::ResMut<assets::Assets<mesh::Mesh>> meshes,
    ecs::ResMut<assets::Assets<image::Image>> images,ecs::ResMut<assets::Assets<LightmapMaterial>> materials,
    ecs::Res<LightmapSceneSettings> settings) {
    // Check intrinsic light/decal metadata in an independent World; keep these
    // panels' lights, geometry and materials unchanged.
    ecs::World metadata_world(3);
    const auto clusterable=metadata_world.spawn(pbr::PointLight{},pbr::SpotLight{},
        pbr::DirectionalLight{},pbr::ClusteredDecal{}).id();
    const auto& classes=metadata_world.entity(clusterable).get<camera::VisibilityClass>()->get().classes;
    const auto cluster_class=meta::type_index(meta::type_id<pbr::ClusterVisibilityClass>());
    if(classes!=std::vector<meta::type_index>(4,cluster_class)) {
        throw std::runtime_error("All four clusterable add hooks must append the shared visibility class");
    }
    spdlog::info("[cluster-visibility-hooks] shared_class=true additions=4 unchanged_scene=true");
    // This scene has no environment map. Keep the public default consistent with
    // the no-probe uniform uploaded by LightProbePlugin, without changing the panels.
    const pbr::LightProbesUniform probes{};
    if (probes.reflection_probe_count!=0 || probes.irradiance_volume_count!=0 ||
        probes.view_cubemap_index!=-1 || probes.smallest_specular_mip_level_for_view!=0 ||
        probes.intensity_for_view!=1.0f || probes.view_environment_map_affects_lightmapped_mesh_diffuse!=1) {
        throw std::runtime_error("Default light-probe uniform must describe a view without an environment map");
    }
    spdlog::info("[light-probe-defaults] reflection=0 irradiance=0 cubemap=-1 intensity=1 lightmapped_diffuse=1 unchanged_scene=true");
    // Check the independent decal record contract without altering these panels.
    const pbr::RenderClusteredDecal decal{};
    if (decal.local_from_world!=glm::mat4(1.0f) || decal.image_indices!=std::array<std::int32_t,4>{} ||
        decal.tag!=0 || decal.pad_a!=0 || decal.pad_b!=0 || decal.pad_c!=0) {
        throw std::runtime_error("Default clustered decal must use identity with zero indices and scalars");
    }
    spdlog::info("[clustered-decal-defaults] matrix=identity indices=zero scalars=zero unchanged_scene=true");
    auto panel=mesh::Rectangle{1.6f,3.0f}.mesh().build();
    panel.insert_attribute(mesh::Mesh::ATTRIBUTE_UV_1,panel.attribute(mesh::Mesh::ATTRIBUTE_UV_0)->get());
    const auto panel_handle=meshes->emplace(std::move(panel));
    const auto material=materials->emplace(LightmapMaterial{});
    std::vector<assets::Handle<image::Image>> lightmaps;
    for (unsigned filter=0;filter<2;++filter) {
        std::vector<std::byte> bytes(8*8*4);
        for (unsigned y=0;y<8;++y) for (unsigned x=0;x<8;++x) {
            const unsigned at=(y*8+x)*4;
            bytes[at]=std::byte((x*31+y*13)%240);
            bytes[at+1]=std::byte((x*7+y*47)%240);
            bytes[at+2]=std::byte((x*53+y*11)%240);
            bytes[at+3]=std::byte{255};
        }
        image::Image image{{8,8,1},wgpu::TextureDimension::e2D,std::move(bytes),
            wgpu::TextureFormat::eRGBA8Unorm,static_cast<assets::RenderAssetUsages>(
                assets::RenderAssetUsages::MAIN_WORLD|assets::RenderAssetUsages::RENDER_WORLD)};
        image.set_sampler(filter?image::ImageSampler::linear():image::ImageSampler::nearest());
        lightmaps.push_back(images->emplace(std::move(image)));
    }
    for (unsigned column=0;column<4;++column) {
        const image::Rect rect=column==3?image::Rect{{0.17f,0.23f},{0.83f,0.76f}}:image::Rect{{0,0},{1,1}};
        auto entity=commands.spawn(mesh::Mesh3d{panel_handle},pbr::MeshMaterial3d<LightmapMaterial>{material},
            pbr::Lightmap{.image=lightmaps[column==0?0:1],.uv_rect=rect,.bicubic_sampling=column>=2},
            transform::Transform::from_xyz(-2.7f+1.8f*float(column),-0.4f,0));
        // Isolate the library from the separately tracked CPU opaque-bin slab
        // lead. --batch preserves the shared-mesh reproducer for that audit.
        if (!settings->batch) entity.insert(render::phase::NoAutomaticBatching{});
    }
    commands.spawn(camera::Camera3d{},camera::Projection::orthographic(camera::OrthographicProjection{
        .scaling_mode=camera::ScalingMode::FixedVertical{4.5f}}),transform::Transform::from_xyz(0,0,6),
        core_graph::Tonemapping::None,core_graph::DebandDither::Disabled,render::view::Msaa::Off);
}
}  // namespace

int main(int argc,char** argv) {
    bool uniform=false,batch=false,limited_arrays=false,no_nonuniform=false;
    for (int i=1;i<argc;++i) {
        if (std::string_view(argv[i])=="--uniform") uniform=true;
        else if (std::string_view(argv[i])=="--batch") batch=true;
        else if (std::string_view(argv[i])=="--limited-arrays") limited_arrays=true;
        else if (std::string_view(argv[i])=="--no-nonuniform") no_nonuniform=true;
        else throw std::invalid_argument("Expected --uniform, --batch, --limited-arrays or --no-nonuniform");
    }
    if (limited_arrays&&no_nonuniform) throw std::invalid_argument("Choose one binding-array capability profile");
    auto app=app::App::create();
    app.world_mut().insert_resource(LightmapSceneSettings{.batch=batch});
    window::Window primary;
    primary.title="Lightmaps: nearest / linear / bicubic / atlas; exposure 0.3 / 0.8 / 1.4";
    primary.size={1280,720};
    render::WgpuSettings settings;
    // Demonstrate the scalar fallback explicitly. The graphics regression
    // separately covers actual four-slot lightmap arrays on both backends.
    if (no_nonuniform) settings.disabled_features.emplace(std::initializer_list<wgpu::FeatureName>{
        wgpu::FeatureName::eSampledTextureAndStorageBufferArrayNonUniformIndexing});
    else if (!limited_arrays) settings.disabled_features.emplace(
        std::initializer_list<wgpu::FeatureName>{wgpu::FeatureName::eTextureBindingArray});
    if (uniform||limited_arrays) {
        auto limits=settings.limits;
        if (uniform) limits.maxStorageBuffersPerShaderStage=0;
        if (limited_arrays) limits.maxStorageTexturesPerShaderStage=23;
        settings.constrained_limits=limits;
    }
    app.add_plugins(app::TaskPoolPlugin{},
        window::WindowPlugin{.primary_window=primary,.exit_condition=window::ExitCondition::OnPrimaryClosed},
        input::InputPlugin{},time::TimePlugin{},sdl3::SDL3Plugin{},sdl3::SDL3RenderPlugin{},transform::TransformPlugin{},
        camera::CameraPlugin{},assets::AssetPlugin{},image::ImagePlugin{},mesh::MeshPlugin{},render::FrameCountPlugin{},
        render::RenderPlugin{.render_creation=render::RenderCreation::automatic(std::move(settings)),
            .synchronous_pipeline_compilation=true},core_graph::CoreGraphPlugin{},pbr::MaterialPlugin<LightmapMaterial>{});
    wgpu::Limits limits{};
    if (app.resource<wgpu::Device>().getLimits(&limits)!=wgpu::Status::eSuccess) throw std::runtime_error("Cannot query example device");
    if (uniform&&limits.maxStorageBuffersPerShaderStage!=0) throw std::runtime_error("Uniform device limit was not applied");
    if (limited_arrays&&limits.maxStorageTexturesPerShaderStage!=23) throw std::runtime_error("Storage-texture limit was not applied");
    const auto& device=app.resource<wgpu::Device>();
    if ((limited_arrays||no_nonuniform)&&!device.hasFeature(wgpu::FeatureName::eTextureBindingArray)) {
        throw std::runtime_error("The selected profile requires TextureBindingArray support");
    }
    if ((limited_arrays||no_nonuniform)&&
        bool(device.hasFeature(wgpu::FeatureName::eSampledTextureAndStorageBufferArrayNonUniformIndexing))==no_nonuniform) {
        throw std::runtime_error("Nonuniform-indexing capability profile was not applied");
    }
    spdlog::info("[lightmap-scene] maxStorageBuffersPerShaderStage={} arrays={}",limits.maxStorageBuffersPerShaderStage,
        bool(app.resource<wgpu::Device>().hasFeature(wgpu::FeatureName::eTextureBindingArray)));
    spdlog::info("[lightmap-capability-profile] limited_arrays={} no_nonuniform={} storage_textures={}",
        limited_arrays,no_nonuniform,limits.maxStorageTexturesPerShaderStage);
    app.add_plugins(pbr::PbrPlugin{});
    app.resource_mut<assets::EmbeddedAssetRegistry>().insert_asset_static(
        "examples/lightmap_library_panels.slang",std::as_bytes(std::span{panel_shader}));
    app.add_systems(app::Startup,ecs::into(setup));
    app.get_sub_app_mut(render::Render)->get().add_systems(render::Render,
        ecs::into(verify_lightmap_capabilities).in_set(render::RenderSystems::PrepareBindGroups)
            .set_name("verify scalar lightmap capabilities"));
    app.run();
}
