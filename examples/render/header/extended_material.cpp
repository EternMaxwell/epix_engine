// Top row: three ordinary base materials. Bottom: the same values composed
// with independent extension uniforms and specialization keys.
#include "extended_material_types.hpp"
#include <epix/core_graph.hpp>
#include <epix/input.hpp>
#include <epix/pbr/material_plugin.hpp>
#include <epix/pbr/forward_decal_material.hpp>
#include <epix/pbr/clustered_decal_resources.hpp>
#include <epix/pbr/clustered_decal_extract.hpp>
#include <epix/pbr/light_meta.hpp>
#include <epix/pbr/shadow_phase.hpp>
#include <epix/pbr/pbr_plugin.hpp>
#include <epix/pbr/mesh_view_key.hpp>
#include <epix/sdl3/core.hpp>
#include <epix/sdl3/render.hpp>
#include <epix/time.hpp>
#include <epix/window.hpp>
#include <stdexcept>

using namespace epix;
namespace demo = extended_material_demo;

namespace {
void verify_clustered_decal_resource_contract(const wgpu::Device& device, const wgpu::Queue& queue) {
    ecs::World world{2};
    world.insert_resource(device); world.insert_resource(queue);
    world.init_resource<pbr::RenderClusteredDecals>();
    auto& records = world.resource_mut<pbr::RenderClusteredDecals>();
    world.init_resource<pbr::DecalsBuffer>();
    const auto entity = ecs::Entity::from_index(1);
    const auto image = image::DEFAULT_IMAGE_HANDLE.id();
    records.insert_decal(entity, {image, {}, image, {}}, glm::mat4(1), 7);
    records.insert_decal(entity, {}, glm::mat4(2), 9);
    auto upload = ecs::make_system_unique(pbr::upload_decals);
    upload->initialize(world);
    if (!upload->run({}, world)) throw std::runtime_error("Clustered decal upload failed");
    const auto& buffer = world.resource<pbr::DecalsBuffer>();
    if (records.get(entity) != 1u || buffer.len() != 2 || !buffer.buffer() ||
        buffer.get(0)->image_indices != std::array<std::int32_t, 4>{0, -1, 0, -1} ||
        buffer.get(1)->image_indices != std::array<std::int32_t, 4>{-1, -1, -1, -1} ||
        buffer.get(1)->local_from_world != glm::mat4(2) || buffer.get(1)->tag != 9)
        throw std::runtime_error("Clustered decal record contract failed");
    // The six-panel scene is unchanged. This is record/upload coverage, not
    // projected decals, automatic extraction, binding arrays or plugin support.
    spdlog::info("[clustered-decal-records] records=2 images=deduplicated latest=1 scene=unchanged");
}

void verify_clustered_decal_extraction_contract(const wgpu::Device& device, const wgpu::Queue& queue) {
    ecs::World main{2}, render{2};
    render.insert_resource(app::ExtractedWorld{main}); render.insert_resource(device); render.insert_resource(queue);
    render.init_resource<pbr::RenderClusteredDecals>(); render.init_resource<pbr::DecalsBuffer>();
    render.init_resource<pbr::GlobalClusterableObjectMeta>();
    camera::ViewVisibility visible; visible.set_visible();
    const auto target = render.spawn().id();
    const auto source = main.spawn(render::sync_world::RenderEntity{target}, pbr::ClusteredDecal{.tag = 17},
        transform::GlobalTransform{}, visible).id();
    const auto run = [&]<typename F>(F function) {
        auto system = ecs::make_system_unique(function); system->initialize(render);
        if (!system->run({}, render)) throw std::runtime_error("Decal extraction system failed");
        system->apply_deferred(render);
    };
    run(pbr::extract_decals); run(pbr::extract_clustered_decal); run(pbr::prepare_decals); run(pbr::upload_decals);
    if (render.resource<pbr::RenderClusteredDecals>().get(target) != 0u ||
        render.resource<pbr::GlobalClusterableObjectMeta>().entity_to_index.at(target) != 0u ||
        render.resource<pbr::DecalsBuffer>().get(0)->tag != 17)
        throw std::runtime_error("Decal extraction/index contract failed");
    main.entity_mut(source).despawn(); run(pbr::extract_decals); run(pbr::upload_decals);
    if (render.resource<pbr::RenderClusteredDecals>().get(target) ||
        render.resource<pbr::DecalsBuffer>().get(0)->tag != 0)
        throw std::runtime_error("Decal extraction did not clear removed records");
    spdlog::info("[clustered-decal-extraction] copied=true index=0 removed=true scene=unchanged");
}

void verify_light_decal_indices(const wgpu::Device& device, const wgpu::Queue& queue) {
    ecs::World world{2};
    world.insert_resource(device); world.insert_resource(queue);
    world.init_resource<render::render_resource::TextureCache>();
    world.init_resource<pbr::GlobalAmbientLight>(); world.init_resource<pbr::LightMeta>();
    world.insert_resource(pbr::PointLightShadowMap{.size = 16});
    world.insert_resource(pbr::DirectionalLightShadowMap{.size = 16});
    world.init_resource<render::camera::SortedCameras>();
    world.init_resource<render::batching::GpuPreprocessingSupport>();
    world.init_resource<render::phase::ViewBinnedRenderPhases<pbr::Shadow>>();
    world.init_resource<pbr::RenderClusteredDecals>();
    wgpu::Limits limits{}; device.getLimits(&limits);
    const bool uniform = limits.maxStorageBuffersPerShaderStage == 0;
    world.insert_resource(pbr::GlobalClusterableObjectMeta{uniform
        ? wgpu::BufferBindingType::eUniform : wgpu::BufferBindingType::eStorage});
    const auto main = render::sync_world::MainEntity{ecs::Entity::from_index(1000)};
    const auto view = world.spawn(camera::Camera3d{}, main, pbr::ExtractedClusterConfig{},
        render::view::ExtractedView{.retained_view_entity = render::view::RetainedViewEntity{main},
            .clip_from_view = glm::mat4(1), .world_from_view = {}, .viewport = {0, 0, 16, 16}}).id();
    world.resource_mut<render::camera::SortedCameras>().cameras.push_back({.entity = view});
    pbr::ExtractedPointLight light; light.range = 4; light.shadow_map_near_z = 0.1f;
    const auto point = world.spawn(light, main, camera::CubemapFrusta{}).id();
    light.spot_light_angles = std::pair{0.2f, 0.5f};
    const auto spot = world.spawn(light, main, camera::Frustum{}).id();
    auto& records = world.resource_mut<pbr::RenderClusteredDecals>();
    records.insert_decal(spot, {}, glm::mat4(1), 0);
    records.insert_decal(point, {}, glm::mat4(1), 0);
    auto system = ecs::make_system_unique(pbr::prepare_lights); system->initialize(world);
    const auto prepare = [&] {
        if (!system->run({}, world)) throw std::runtime_error("Light decal preparation failed");
        system->apply_deferred(world);
    };
    prepare();
    const auto check = [&](std::uint32_t point_index, std::uint32_t spot_index) {
        const auto& meta = world.resource<pbr::GlobalClusterableObjectMeta>();
        return std::visit([&](const auto& buffer) {
            return buffer.get().data[meta.entity_to_index.at(point)].decal_index == point_index &&
                   buffer.get().data[meta.entity_to_index.at(spot)].decal_index == spot_index;
        }, meta.gpu_clusterable_objects.buffer);
    };
    if (!check(1, 0)) throw std::runtime_error("Light decal indices lost render identity");
    world.remove_resource<pbr::RenderClusteredDecals>(); prepare();
    if (!check(pbr::NO_CLUSTERED_DECAL, pbr::NO_CLUSTERED_DECAL))
        throw std::runtime_error("Light decal indices were not cleared");
    spdlog::info("[light-decal-indices] point=1 spot=0 removed=true uniform={} scene=unchanged", uniform);
}

void verify_forward_decal_material_contract() {
    using Decal = pbr::ForwardDecalMaterial<demo::Base>;
    using Uniform = pbr::ForwardDecalMaterialExtUniform;
    using Group = render::render_resource::AsBindGroup<Decal>;
    static_assert(pbr::MaterialImpl<Decal>);
    const Decal material;
    const render::RenderAssets<render::texture::GpuImage> images;
    const auto uniform = render::render_resource::as_bind_group_shader_type<Uniform>(material.extension, images);
    const auto entries = Group::layout_entries({}, false);
    render::RenderPipelineDescriptor descriptor;
    descriptor.label = "contract"; descriptor.depth_stencil.emplace();
    const auto specialized = Decal::specialize({}, descriptor, {}, {});
    if (material.alpha_mode() != render::AlphaMode::blend() || Decal::enable_shadows() ||
        !Decal::enable_prepass() || uniform.inv_depth_fade_factor != 0.125f ||
        entries.size() != 2 || entries.back().binding != 200 || entries.back().buffer.minBindingSize != 4 ||
        !specialized || descriptor.depth_stencil->depthCompare != wgpu::CompareFunction::eAlways)
        throw std::runtime_error("Forward decal material contract failed");
    // This checks the material contract only. The six-panel scene stays
    // unchanged; it does not claim projected-decal or depth-prepass support.
    spdlog::info("[forward-decal-material-contract] fade=8 reciprocal=0.125 binding=200 bytes=4");
}

void setup(ecs::Commands commands, ecs::ResMut<assets::Assets<mesh::Mesh>> meshes,
    ecs::ResMut<assets::Assets<demo::Base>> bases, ecs::ResMut<assets::Assets<demo::Combined>> combined) {
    const auto rectangle = meshes->emplace(mesh::Rectangle{1.6f, 1.6f}.mesh().build());
    auto values = demo::materials();
    for (unsigned n = 0; n < values.size(); ++n) {
        const float x = (float(n) - 1.0f) * 1.9f;
        commands.spawn(mesh::Mesh3d{rectangle}, pbr::MeshMaterial3d<demo::Base>{bases->emplace(values[n].base)},
            transform::Transform::from_xyz(x, .95f, 0));
        commands.spawn(mesh::Mesh3d{rectangle}, pbr::MeshMaterial3d<demo::Combined>{combined->emplace(values[n])},
            transform::Transform::from_xyz(x, -.95f, 0));
    }
    commands.spawn(camera::Camera3d{}, camera::Projection::orthographic(camera::OrthographicProjection{
        .scaling_mode = camera::ScalingMode::FixedVertical{4.5f}}),
        transform::Transform::from_xyz(0, 0, 6), core_graph::Tonemapping::None,
        core_graph::DebandDither::Disabled, render::view::Msaa::Off);
}
void report_ready(ecs::Res<pbr::SpecializedMaterialPipelineCache> cache,
    ecs::Res<render::PipelineServer> pipelines,
    ecs::Res<pbr::ViewKeyCache> view_keys,
    ecs::Query<ecs::Item<const render::view::ExtractedView&>> views,
    ecs::Res<render::erased_render_asset::ErasedRenderAssets<pbr::PreparedMaterial>> materials,
    ecs::Local<unsigned> consecutive, ecs::Local<bool> reported) {
    if (*reported) return;
    unsigned meshes = 0, bases = 0, extensions = 0;
    bool ready = true;
    for (const auto& [view, entries] : cache->map) for (const auto& [entity, entry] : entries.map) {
        ++meshes; ready = ready && pipelines->get_render_pipeline(entry.second).has_value();
    }
    for (const auto& [id, material] : materials->iter()) {
        if (id.type == meta::type_id<demo::Base>()) ++bases;
        if (id.type == meta::type_id<demo::Combined>()) {
            ++extensions;
            const auto data = material.properties->material_key.to_key<render::render_resource::AsBindGroup<demo::Combined>::Data>();
            if (!material.properties->material_layout || material.properties->material_layout->entries.size() != 2 ||
                material.properties->bindless || material.properties->shadows_enabled)
                throw std::runtime_error("Extended material preparation contract failed");
            if (data.base != data.extension)
                throw std::runtime_error("Example's two known matching specialization keys were mixed");
        }
    }
    if (meshes != 6 || bases != 3 || extensions != 3 || !ready) { *consecutive = 0; return; }
    if (++*consecutive < 2) return;
    unsigned checked_views = 0;
    for (auto&& [view] : views.iter()) {
        const auto found = view_keys->keys.find(view.retained_view_entity);
        if (found == view_keys->keys.end()) throw std::runtime_error("View specialization key is missing");
        using Key = pbr::MeshPipelineKey;
        const auto mask = Key::VIEW_PROJECTION_RESERVED_BITS | Key::TONEMAP_IN_SHADER |
                          Key::TONEMAP_METHOD_RESERVED_BITS | Key::DEBAND_DITHER;
        const auto expected = Key::VIEW_PROJECTION_ORTHOGRAPHIC |
                              (view.hdr ? Key::NONE : Key::TONEMAP_IN_SHADER);
        if ((found->second & mask) != expected)
            throw std::runtime_error("Live view projection/tonemapping key differs from the scene");
        ++checked_views;
    }
    if (checked_views != 1) throw std::runtime_error("Expected one live specialization view");
    spdlog::info("[mesh-view-key] views=1 projection=orthographic tonemap=hdr-gated scene=unchanged");
    *reported = true;
    spdlog::info("[extended-material-ready] meshes=6 bases=3 extensions=3 ready=true");
}
}  // namespace

int main(int argc, char** argv) {
    bool uniform = false;
    for (int n = 1; n < argc; ++n) {
        if (std::string_view(argv[n]) == "--uniform") uniform = true;
        else throw std::invalid_argument("Expected --uniform");
    }
    auto app = app::App::create();
    window::Window primary;
    primary.title = "ExtendedMaterial: base values / composed uniforms and keys";
    primary.size = {1280, 720};
    render::WgpuSettings settings;
    if (uniform) {
        // The complete mesh fallback consumes eleven fragment uniforms. This
        // example deliberately uses two independent material buffers, so its
        // zero-storage profile needs thirteen, not the minimum/default twelve.
        // This is an explicit application budget, not an engine-limit change.
        settings.limits.maxUniformBuffersPerShaderStage = 13;
        auto limits = settings.limits; limits.maxStorageBuffersPerShaderStage = 0;
        settings.constrained_limits = limits;
    }
    app.add_plugins(app::TaskPoolPlugin{},
        window::WindowPlugin{.primary_window = primary, .exit_condition = window::ExitCondition::OnPrimaryClosed},
        input::InputPlugin{}, time::TimePlugin{}, sdl3::SDL3Plugin{}, sdl3::SDL3RenderPlugin{},
        transform::TransformPlugin{}, camera::CameraPlugin{}, assets::AssetPlugin{}, image::ImagePlugin{},
        mesh::MeshPlugin{}, render::FrameCountPlugin{},
        render::RenderPlugin{.render_creation = render::RenderCreation::automatic(std::move(settings)),
            .synchronous_pipeline_compilation = true}, core_graph::CoreGraphPlugin{},
        pbr::MaterialPlugin<demo::Base>{}, pbr::MaterialPlugin<demo::Combined>{}, pbr::PbrPlugin{});
    wgpu::Limits limits;
    if (app.resource<wgpu::Device>().getLimits(&limits) != wgpu::Status::eSuccess ||
        (uniform && (limits.maxStorageBuffersPerShaderStage != 0 || limits.maxUniformBuffersPerShaderStage < 13)))
        throw std::runtime_error("Example device profile differs");
    spdlog::info("[extended-material-profile] storage={} uniform_buffers={}",
        limits.maxStorageBuffersPerShaderStage, limits.maxUniformBuffersPerShaderStage);
    demo::register_shaders(app);
    auto& render_world = app.get_sub_app_mut(render::Render)->get().world_mut();
    if (!render_world.get_resource<pbr::DecalsBuffer>() ||
        !render_world.get_resource<pbr::RenderClusteredDecals>())
        throw std::runtime_error("PBR is missing the required decal view resources");
    spdlog::info("[clustered-decal-view-resources] ready=true scene=unchanged");
    verify_forward_decal_material_contract();
    verify_clustered_decal_resource_contract(app.resource<wgpu::Device>(), app.resource<wgpu::Queue>());
    verify_clustered_decal_extraction_contract(app.resource<wgpu::Device>(), app.resource<wgpu::Queue>());
    verify_light_decal_indices(app.resource<wgpu::Device>(), app.resource<wgpu::Queue>());
    app.add_systems(app::Startup, ecs::into(setup));
    app.get_sub_app_mut(render::Render)->get().add_systems(render::Render,
        ecs::into(report_ready).in_set(render::RenderSystems::Cleanup));
    app.run();
}
