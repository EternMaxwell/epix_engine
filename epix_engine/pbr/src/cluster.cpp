#include <epix/pbr/cluster_prepare.hpp>
#include <utility>
#include <stdexcept>

#include "device_capabilities.hpp"

namespace epix::pbr {

GlobalClusterSettings make_global_cluster_settings(const ecs::World& render_world) {
    const auto& device = render_world.resource<wgpu::Device>();
    const auto& adapter = render_world.resource<wgpu::Adapter>();
    wgpu::Limits limits{};
    if (device.getLimits(&limits) != wgpu::Status::eSuccess) {
        throw std::runtime_error("Cannot query device limits for cluster settings");
    }
    const bool storage = detail::supported_read_only_binding_type(
        limits, CLUSTERED_FORWARD_STORAGE_BUFFER_COUNT) == wgpu::BufferBindingType::eReadOnlyStorage;
    const bool arrays = detail::binding_arrays_are_usable(device, adapter, limits);
    return GlobalClusterSettings{
        .supports_storage_buffers = storage,
        .clustered_decals_are_usable = clustered_decals_are_usable(arrays, detail::clustered_decals_feature_enabled),
        .max_uniform_buffer_clusterable_objects = MAX_UNIFORM_BUFFER_CLUSTERABLE_OBJECTS,
        .view_cluster_bindings_max_indices = VIEW_CLUSTER_MAX_INDICES};
}

void extract_clusters(
    ecs::Commands commands,
    app::Extract<ecs::Query<
        ecs::Item<const ::epix::render::sync_world::RenderEntity&, const Clusters&, const ::epix::camera::Camera&>>>
        views,
    app::Extract<ecs::Query<
        ecs::Item<ecs::Opt<const render::sync_world::RenderEntity&>, ecs::Has<EnvironmentMapLight>,
                  ecs::Has<IrradianceVolume>, ecs::Has<ClusteredDecal>>,
        ecs::Or<ecs::With<PointLight>, ecs::With<SpotLight>, ecs::With<LightProbe>, ecs::With<ClusteredDecal>>>> mapper) {
    for (auto&& [render_entity, clusters, camera] : views.iter()) {
        auto entity_commands = commands.entity(render_entity.id());
        if (!camera.is_active) {
            entity_commands.template remove<ExtractedClusterableObjects, ExtractedClusterConfig>();
            continue;
        }

        ExtractedClusterableObjects extracted;
        using Element = ExtractedClusterableObjectElement;
        for (const auto& cluster : clusters.clusterable_objects) {
            extracted.data.push_back(Element{.kind = Element::Kind::ClusterHeader, .counts = cluster.counts});
            for (const auto main_entity : cluster.iter()) {
                const auto row = mapper.get(main_entity);
                if (!row) {
                    spdlog::error("[pbr] Couldn't find clustered object {} in the main world", main_entity.index);
                    continue;
                }
                const auto& [maybe_render, reflection, irradiance, decal] = *row;
                if (maybe_render) extracted.data.push_back(Element{
                    .kind = decal ? Element::Kind::Decal : Element::Kind::Light, .entity = maybe_render->get().id()});
                if (reflection) extracted.data.push_back(Element{
                    .kind = Element::Kind::ReflectionProbe, .main_entity = render::sync_world::MainEntity{main_entity}});
                if (irradiance) extracted.data.push_back(Element{
                    .kind = Element::Kind::IrradianceVolume, .main_entity = render::sync_world::MainEntity{main_entity}});
            }
        }
        entity_commands.insert(std::move(extracted), ExtractedClusterConfig{
            .near_plane = clusters.near_plane, .far_plane = clusters.far_plane, .dimensions = clusters.dimensions});
    }
}

std::uint32_t pack_offset_and_counts(std::size_t offset,
                                                        std::uint32_t point_count,
                                                        std::uint32_t spot_count) {
    return ((static_cast<std::uint32_t>(offset) & CLUSTER_OFFSET_MASK) << (CLUSTER_COUNT_SIZE * 2)) |
           ((point_count & CLUSTER_COUNT_MASK) << CLUSTER_COUNT_SIZE) | (spot_count & CLUSTER_COUNT_MASK);
}

GpuClusterOffsetsAndCounts pack_cluster_offsets_and_counts_storage(
    std::size_t offset, const ClusterableObjectCounts& counts) {
    return GpuClusterOffsetsAndCounts{
        glm::uvec4(static_cast<std::uint32_t>(offset), counts.point_lights, counts.spot_lights,
                   counts.reflection_probes),
        glm::uvec4(counts.irradiance_volumes, counts.decals, 0u, 0u),
    };
}

std::uint32_t pack_index_into_uniform_word(std::uint32_t word,
                                                              std::size_t n_indices,
                                                              std::uint32_t index) {
    return word | (index << (8 * uniform_index_lists_sub_index(n_indices)));
}

ViewClusterBindings prepare_view_cluster_bindings(
    const std::vector<ExtractedClusterableObjectElement>& data,
    const std::unordered_map<ecs::Entity, std::size_t>& entity_to_index,
    wgpu::BufferBindingType binding_type,
    bool supports_storage_buffers,
    const RenderViewLightProbes<EnvironmentMapLight>* environment_maps,
    const RenderViewLightProbes<IrradianceVolume>* irradiance_volumes) {
    ViewClusterBindings bindings{binding_type};
    bindings.clear();

    for (const auto& record : data) {
        if (record.kind == ExtractedClusterableObjectElement::Kind::ClusterHeader) {
            bindings.push_offset_and_counts(bindings.indices_count(), record.counts);
            continue;
        }
        using Kind = ExtractedClusterableObjectElement::Kind;
        if (record.kind == Kind::ReflectionProbe || record.kind == Kind::IrradianceVolume) {
            const auto* indices = record.kind == Kind::ReflectionProbe
                                      ? (environment_maps ? &environment_maps->main_entity_to_render_light_probe_index : nullptr)
                                      : (irradiance_volumes ? &irradiance_volumes->main_entity_to_render_light_probe_index : nullptr);
            if (indices) {
                if (const auto found = indices->find(record.main_entity); found != indices->end()) {
                    bindings.push_index(found->second);
                    continue;
                }
            }
            spdlog::trace("[pbr] Clustered light probe {} had no assigned index", record.main_entity.id().index);
            bindings.push_dummy_index();
            continue;
        }
        const auto found = entity_to_index.find(record.entity);
        if (found == entity_to_index.end()) {
            spdlog::error("[pbr] Clustered light or decal {} had no assigned index!", record.entity.index);
            bindings.push_dummy_index();
            continue;
        }
        if (bindings.indices_count() >= VIEW_CLUSTER_MAX_INDICES && !supports_storage_buffers) {
            // Bevy warns here, once per view that overflows (cluster.rs:317-325).
            spdlog::warn(
                "[pbr] Clusterable object index lists are full! The clusterable objects in the view are present in too "
                "many clusters.");
            break;
        }
        bindings.push_index(found->second);
    }
    return bindings;
}

void prepare_clusters(ecs::Commands commands, ecs::Res<wgpu::Device> render_device,
                      ecs::Res<wgpu::Queue> render_queue, ecs::Res<MeshPipeline> mesh_pipeline,
                      ecs::Res<GlobalClusterableObjectMeta> global_clusterable_object_meta,
                      ecs::Query<ecs::Item<ecs::Entity, const ExtractedClusterableObjects&,
                                           ecs::Opt<const RenderViewLightProbes<EnvironmentMapLight>&>,
                                           ecs::Opt<const RenderViewLightProbes<IrradianceVolume>&>>> views) {
    // Whether the index lists may grow past `MAX_INDICES` is a property of the
    // pipeline's binding type, which is why Bevy reads it from `MeshPipeline`
    // rather than from the view.
    const wgpu::BufferBindingType binding_type = mesh_pipeline->clustered_forward_buffer_binding_type;
    const bool supports_storage_buffers = binding_type == wgpu::BufferBindingType::eStorage ||
                                          binding_type == wgpu::BufferBindingType::eReadOnlyStorage;

    for (auto&& [entity, extracted_clusters, environment_maps, irradiance_volumes] : views.iter()) {
        ViewClusterBindings view_clusters_bindings =
            prepare_view_cluster_bindings(extracted_clusters.data, global_clusterable_object_meta->entity_to_index,
                                          binding_type, supports_storage_buffers,
                                          environment_maps ? &environment_maps->get() : nullptr,
                                          irradiance_volumes ? &irradiance_volumes->get() : nullptr);
        view_clusters_bindings.write_buffers(*render_device, *render_queue);
        commands.entity(entity).insert(std::move(view_clusters_bindings));
    }
}

void init_global_clusterable_object_meta(ecs::Commands commands, ecs::Res<wgpu::Device> render_device) {
    // Bevy `init_global_clusterable_object_meta` (`cluster.rs:153-167`): the binding type is
    // the one the device can offer for the clustered-forward array, which is the same value
    // the mesh pipeline is built with - the cluster buffers and the bind group have to agree
    // on it. `read_only_binding_type` is Bevy's `RenderDevice::get_supported_read_only_binding_type`,
    // spelled here the way the mesh pipeline and the prepass spell it.
    wgpu::Limits limits{};
    render_device->getLimits(&limits);
    const auto read_only_binding_type = [&limits](std::uint32_t buffers_per_shader_stage) {
        return limits.maxStorageBuffersPerShaderStage >= buffers_per_shader_stage
                   ? wgpu::BufferBindingType::eReadOnlyStorage
                   : wgpu::BufferBindingType::eUniform;
    };
    commands.insert_resource(
        GlobalClusterableObjectMeta(read_only_binding_type(CLUSTERED_FORWARD_STORAGE_BUFFER_COUNT)));
}

}  // namespace epix::pbr
