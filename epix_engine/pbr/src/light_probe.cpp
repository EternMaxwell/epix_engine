#include <epix/pbr/light_probe.hpp>

#ifndef EPIX_CXX_MODULE
#include <cstddef>
#include <epix/ecs.hpp>
#include <epix/render.hpp>
#include <ranges>
#include <utility>
#endif

namespace epix::pbr {

std::optional<EnvironmentMapIds> LightProbeComponent<EnvironmentMapLight>::id(
    const EnvironmentMapLight& light, const render::RenderAssets<render::texture::GpuImage>& images) {
    if (!images.get(light.diffuse_map.id()) || !images.get(light.specular_map.id())) return std::nullopt;
    return EnvironmentMapIds{light.diffuse_map.id(), light.specular_map.id()};
}

std::optional<assets::AssetId<image::Image>> LightProbeComponent<IrradianceVolume>::id(
    const IrradianceVolume& light, const render::RenderAssets<render::texture::GpuImage>& images) {
    if (!images.get(light.voxels.id())) return std::nullopt;
    return light.voxels.id();
}

RenderViewLightProbes<EnvironmentMapLight> LightProbeComponent<EnvironmentMapLight>::create_render_view_light_probes(
    const EnvironmentMapLight* light, const render::RenderAssets<render::texture::GpuImage>& images) {
    RenderViewLightProbes<EnvironmentMapLight> result;
    if (!light) return result;
    const auto id = LightProbeComponent<EnvironmentMapLight>::id(*light, images);
    if (!id) return result;
    const auto* specular = images.get(id->specular);
    result.view_light_probe_info = EnvironmentMapViewLightProbeInfo{
        .cubemap_index = static_cast<std::int32_t>(result.get_or_insert_cubemap(*id)),
        .smallest_specular_mip_level = specular->mip_level_count - 1,
        .intensity = light->intensity,
        .affects_lightmapped_mesh_diffuse = light->affects_lightmapped_mesh_diffuse,
    };
    return result;
}

RenderViewLightProbes<IrradianceVolume> LightProbeComponent<IrradianceVolume>::create_render_view_light_probes(
    const IrradianceVolume*, const render::RenderAssets<render::texture::GpuImage>&) {
    return {};
}

namespace {
void add_probe_texture_view(std::vector<wgpu::TextureView>& views, wgpu::Sampler& sampler,
                            const assets::AssetId<image::Image>& id,
                            const render::RenderAssets<render::texture::GpuImage>& images,
                            const render::texture::GpuImage& fallback) {
    if (const auto* image = images.get(id)) {
        if (!sampler) sampler = image->sampler;
        views.push_back(image->texture_view);
    } else {
        views.push_back(fallback.texture_view);
    }
}
}  // namespace

RenderViewEnvironmentMapBindGroupEntries RenderViewEnvironmentMapBindGroupEntries::get(
    const RenderViewLightProbes<EnvironmentMapLight>* probes,
    const render::RenderAssets<render::texture::GpuImage>& images,
    const render::texture::FallbackImage& fallback, bool binding_arrays_are_usable) {
    if (binding_arrays_are_usable) {
        Multiple entries;
        if (probes) {
            for (const auto& id : probes->binding_index_to_textures) {
                add_probe_texture_view(entries.diffuse_texture_views, entries.sampler, id.diffuse, images, fallback.cube);
                add_probe_texture_view(entries.specular_texture_views, entries.sampler, id.specular, images, fallback.cube);
            }
        }
        entries.diffuse_texture_views.resize(MAX_VIEW_LIGHT_PROBES, fallback.cube.texture_view);
        entries.specular_texture_views.resize(MAX_VIEW_LIGHT_PROBES, fallback.cube.texture_view);
        if (!entries.sampler) entries.sampler = fallback.cube.sampler;
        return {.entries = std::move(entries)};
    }
    if (probes && !probes->binding_index_to_textures.empty()) {
        const auto& id = probes->binding_index_to_textures.front();
        const auto* diffuse = images.get(id.diffuse);
        const auto* specular = images.get(id.specular);
        if (diffuse && specular) return {.entries = Single{diffuse->texture_view, specular->texture_view, diffuse->sampler}};
    }
    return {.entries = Single{fallback.cube.texture_view, fallback.cube.texture_view, fallback.cube.sampler}};
}

RenderViewIrradianceVolumeBindGroupEntries RenderViewIrradianceVolumeBindGroupEntries::get(
    const RenderViewLightProbes<IrradianceVolume>* probes,
    const render::RenderAssets<render::texture::GpuImage>& images,
    const render::texture::FallbackImage& fallback, bool binding_arrays_are_usable) {
    if (binding_arrays_are_usable) {
        Multiple entries;
        if (probes) {
            for (const auto& id : probes->binding_index_to_textures) {
                // Irradiance bindings require a 3D fallback, including when an
                // image disappears between extraction and bind-group preparation.
                add_probe_texture_view(entries.texture_views, entries.sampler, id, images, fallback.d3);
            }
        }
        entries.texture_views.resize(MAX_VIEW_LIGHT_PROBES, fallback.d3.texture_view);
        if (!entries.sampler) entries.sampler = fallback.d3.sampler;
        return {.entries = std::move(entries)};
    }
    if (probes && !probes->render_light_probes.empty()) {
        const auto index = probes->render_light_probes.front().texture_index;
        if (index >= 0 && static_cast<std::size_t>(index) < probes->binding_index_to_textures.size()) {
            if (const auto* image = images.get(probes->binding_index_to_textures[index])) {
                return {.entries = Single{image->texture_view, image->sampler}};
            }
        }
    }
    return {.entries = Single{fallback.d3.texture_view, fallback.d3.sampler}};
}

void gather_environment_map_uniform(
    app::Extract<ecs::Query<ecs::Item<::epix::render::sync_world::RenderEntity, ecs::Opt<const EnvironmentMapLight&>>,
                            ecs::With<::epix::camera::Camera3d>>> views,
    ecs::Commands commands) {
    // Bevy `gather_environment_map_uniform` (light_probe/mod.rs:324-343): every
    // Camera3d view gets a uniform, and a view without the component gets the
    // default instance rather than nothing.
    for (auto&& [render_entity, environment_map_light] : views.iter()) {
        commands.entity(render_entity.id())
            .insert(environment_map_light.has_value()
                        ? environment_map_uniform_from(environment_map_light->get().rotation)
                        : environment_map_uniform_default());
    }
}

void prepare_environment_uniform_buffer(ecs::Commands commands,
                                        ecs::Res<wgpu::Device> render_device,
                                        ecs::Res<wgpu::Queue> render_queue,
                                        ecs::ResMut<EnvironmentMapUniformBuffer> environment_uniform_buffer,
                                        ecs::Query<ecs::Item<ecs::Entity, ecs::Opt<const EnvironmentMapUniform&>>,
                                                   ecs::With<::epix::render::view::ExtractedView>> views) {
    const auto view_count = static_cast<std::size_t>(std::ranges::distance(views.iter()));
    auto writer = environment_uniform_buffer->uniforms.get_writer(view_count, render_device.get(), render_queue.get());
    if (!writer.has_value()) {
        return;
    }

    for (auto&& [entity, maybe_uniform] : views.iter()) {
        // A view with no environment map takes offset 0 rather than a written entry:
        // the absence is the shader's business, so there is no reason to spend a slot.
        const std::uint32_t offset = maybe_uniform.has_value() ? writer->write(maybe_uniform->get()) : 0u;
        commands.entity(entity).insert(ViewEnvironmentMapUniformOffset{.offset = offset});
    }
}

bool light_probe_frustum_cull(const glm::mat4& world_from_light,
                                                 const ::epix::camera::Frustum& view_frustum) {
    const ::epix::camera::Aabb unit_cube{.center = glm::vec3(0.0f), .half_extents = glm::vec3(0.5f)};
    return view_frustum.intersects_obb(unit_cube, world_from_light, true, false);
}

float light_probe_camera_distance_sort_key(const glm::mat4& world_from_light,
                                                              glm::vec3 view_translation) {
    const glm::vec3 offset = glm::vec3(world_from_light[3]) - view_translation;
    return glm::dot(offset, offset);
}

void light_probes_gather_list(std::vector<RenderLightProbe>& out,
                                                 std::unordered_map<std::uint64_t, std::uint32_t>& indices,
                                                 const std::vector<LightProbeRecord>& probes) {
    const std::size_t count = std::min(probes.size(), MAX_VIEW_LIGHT_PROBES);
    for (std::size_t i = 0; i < count; ++i) {
        const LightProbeRecord& probe = probes[i];

        // The texture's slot, inserted on first sight; identical textures share it.
        auto [entry, inserted] = indices.try_emplace(probe.texture_id, static_cast<std::uint32_t>(indices.size()));
        (void)inserted;

        out.push_back(RenderLightProbe{
            .light_from_world_transposed      = probe.light_from_world_transposed,
            .texture_index                    = static_cast<std::int32_t>(entry->second),
            .intensity                        = probe.intensity,
            .affects_lightmapped_mesh_diffuse = probe.affects_lightmapped_mesh_diffuse ? 1u : 0u,
        });
    }
}

void upload_light_probes(ecs::Commands commands,
                         ecs::Res<wgpu::Device> render_device,
                         ecs::Res<wgpu::Queue> render_queue,
                         ecs::ResMut<LightProbesBuffer> light_probes_buffer,
                         ecs::Query<ecs::Item<ecs::Entity,
                                              ecs::Opt<const RenderViewLightProbes<EnvironmentMapLight>&>,
                                              ecs::Opt<const RenderViewLightProbes<IrradianceVolume>&>>,
                                    ecs::With<::epix::render::view::ExtractedView>> views) {
    // Bevy `upload_light_probes` (`light_probe/mod.rs:436-517`): one `LightProbesUniform` per
    // view, written in view order, each view stamped with its own offset - the offset
    // `SetMeshViewBindGroup<I>` reads at binding 13, and the last component the 3D mesh draw's
    // view query requires.
    if (std::ranges::distance(views.iter()) == 0) {
        return;
    }
    auto writer = light_probes_buffer->uniforms.get_writer(
        static_cast<std::size_t>(std::ranges::distance(views.iter())), render_device.get(), render_queue.get());
    if (!writer.has_value()) {
        return;
    }

    for (auto&& [entity, environment_maps, irradiance_volumes] : views.iter()) {
        LightProbesUniform uniform{};
        if (environment_maps) {
            const auto& maps = environment_maps->get();
            if (maps.view_light_probe_info) {
                const auto& view = *maps.view_light_probe_info;
                uniform.view_cubemap_index = view.cubemap_index;
                uniform.smallest_specular_mip_level_for_view = view.smallest_specular_mip_level;
                uniform.intensity_for_view = view.intensity;
                uniform.view_environment_map_affects_lightmapped_mesh_diffuse =
                    view.affects_lightmapped_mesh_diffuse ? 1u : 0u;
            }
            maps.add_to_uniform(uniform.reflection_probes, uniform.reflection_probe_count);
        }
        if (irradiance_volumes) {
            irradiance_volumes->get().add_to_uniform(uniform.irradiance_volumes, uniform.irradiance_volume_count);
        }
        const std::uint32_t offset = writer->write(uniform);
        commands.entity(entity).insert(ViewLightProbesUniformOffset{.offset = offset});
    }
}

void LightProbePlugin::attach(epix::app::App& app) {
    // Compute-based environment generation is separate from loading baked probes.
    app.add_plugins(render::ExtractInstancesPlugin<EnvironmentMapIds>{});
    if (auto render_app = app.get_sub_app_mut(render::Render)) {
        render_app->get().world_mut().init_resource<LightProbesBuffer>();
        render_app->get().world_mut().init_resource<EnvironmentMapUniformBuffer>();
        render_app->get().add_systems(app::ScheduleInfo(render::ExtractSchedule),
                                      ecs::into(gather_environment_map_uniform)
                                          .set_name("gather environment map uniform"));
        render_app->get().add_systems(render::Render,
                                      ecs::into(prepare_environment_uniform_buffer)
                                          .in_set(render::RenderSystems::PrepareResources)
                                          .set_name("prepare environment uniform buffer"));
        render_app->get().add_systems(render::Render,
                                      ecs::into(upload_light_probes)
                                          .in_set(render::RenderSystems::PrepareResources)
                                          .set_name("upload light probes"));
    }
}

}  // namespace epix::pbr
