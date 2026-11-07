
#include <spdlog/spdlog.h>

#include <algorithm>
#include <epix/color.hpp>
#include <epix/render.hpp>
#include <epix/render/manual_texture_view.hpp>
#include <epix/render/view.hpp>

using namespace epix::ecs;
using namespace epix::app;
using namespace epix::render;
using namespace epix::render::view;
using namespace epix::render::camera;

namespace {
struct ViewShaderLibraryHandles {
    epix::assets::Handle<epix::shader::Shader> wgsl;
    epix::assets::Handle<epix::shader::Shader> slang;
};

constexpr std::string_view kViewShaderWgsl = R"(
#define_import_path epix::view

struct EpixColorGrading {
    balance : mat3x3<f32>,
    saturation : vec3<f32>,
    contrast : vec3<f32>,
    gamma : vec3<f32>,
    gain : vec3<f32>,
    lift : vec3<f32>,
    midtone_range : vec2<f32>,
    exposure : f32,
    hue : f32,
    post_saturation : f32,
}

struct EpixView {
    clip_from_world : mat4x4<f32>,
    unjittered_clip_from_world : mat4x4<f32>,
    world_from_clip : mat4x4<f32>,
    world_from_view : mat4x4<f32>,
    view_from_world : mat4x4<f32>,
    clip_from_view : mat4x4<f32>,
    view_from_clip : mat4x4<f32>,
    world_position : vec3<f32>,
    exposure : f32,
    viewport : vec4<f32>,
    main_pass_viewport : vec4<f32>,
    frustum : array<vec4<f32>, 6>,
    color_grading : EpixColorGrading,
    mip_bias : f32,
    frame_count : u32,
}
)";

constexpr std::string_view kViewShaderSlang = R"(
module epix.view;

namespace epix::view {
public struct ColorGrading {
    public float3x3 balance;
    public float3 saturation;
    public float3 contrast;
    public float3 gamma;
    public float3 gain;
    public float3 lift;
    public float2 midtone_range;
    public float exposure;
    public float hue;
    public float post_saturation;
};

public struct View {
    public float4x4 clip_from_world;
    public float4x4 unjittered_clip_from_world;
    public float4x4 world_from_clip;
    public float4x4 world_from_view;
    public float4x4 view_from_world;
    public float4x4 clip_from_view;
    public float4x4 view_from_clip;
    public float3 world_position;
    public float exposure;
    public float4 viewport;
    public float4 main_pass_viewport;
    public float4 frustum[6];
    public ColorGrading color_grading;
    public float mip_bias;
    public uint frame_count;
};
}
)";
}  // namespace

void epix::render::view::update_manual_texture_view_cameras(
    Query<Item<Mut<::epix::camera::Camera>, Mut<::epix::camera::Projection>, const ::epix::camera::RenderTarget&>>
        cameras,
    Res<texture::ManualTextureViews> manual_texture_views) {
    for (auto&& [camera, projection, target] : cameras.iter()) {
        const auto* handle = std::get_if<::epix::camera::ManualTextureViewHandle>(&target);
        if (!handle) continue;
        const auto view_it = manual_texture_views->find(::epix::camera::ManualTextureViewHandle{handle->id});
        if (view_it == manual_texture_views->end()) continue;

        // Bevy's NormalizedRenderTarget::TextureView reports changed on every
        // camera pass: the caller owns this view and may replace it without a
        // component or asset event.
        auto& camera_mut             = camera.get_mut();
        const glm::uvec2 target_size = view_it->second.size;
        if (camera_mut.viewport) camera_mut.viewport->clamp_to_size(target_size);
        const auto viewport_size = camera_mut.viewport.transform(
            [](const ::epix::camera::Viewport& viewport) { return viewport.physical_size; });
        camera_mut.computed.target_info  = ::epix::camera::RenderTargetInfo{target_size, 1.0f};
        const glm::uvec2 projection_size = viewport_size.value_or(target_size);
        if (projection_size.x != 0 && projection_size.y != 0) {
            projection.get_mut().update(static_cast<float>(projection_size.x), static_cast<float>(projection_size.y));
            camera_mut.computed.clip_from_view =
                camera_mut.sub_camera_view ? projection.get().get_clip_from_view_for_sub(*camera_mut.sub_camera_view)
                                           : projection.get().get_clip_from_view();
        }
        if (camera_mut.computed.old_viewport_size != viewport_size)
            camera_mut.computed.old_viewport_size = viewport_size;
        if (camera_mut.computed.old_sub_camera_view != camera_mut.sub_camera_view)
            camera_mut.computed.old_sub_camera_view = camera_mut.sub_camera_view;
    }
}

void view::prepare_view_target(Query<Item<Entity,
                                          const camera::ExtractedCamera&,
                                          const ExtractedView&,
                                          const ::epix::camera::CameraMainTextureUsages&,
                                          const view::Msaa&>> views,
                               Commands cmd,
                               Res<::epix::camera::ClearColor> global_clear_color,
                               Res<wgpu::Device> device,
                               ResMut<render_resource::TextureCache> texture_cache,
                               Res<ViewTargetAttachments> view_target_attachments) {
    // NormalizedRenderTarget guarantees primary-window resolution occurred
    // during extraction. Prepare the view target for each extracted camera view: the
    // double-buffered main textures (Bevy prepare_view_targets, view/mod.rs:1061)
    // and the final output attachment (the swapchain / image view). Nodes bind
    // `target.texture_view` which aliases the CURRENT main texture; the core
    // pipeline post-process nodes blit it to the output (Bevy core_pipeline).
    struct SharedMainTextures {
        render_resource::CachedTexture a;
        render_resource::CachedTexture b;
        std::optional<render_resource::CachedTexture> sampled;
        std::shared_ptr<std::atomic<std::uint32_t>> main_texture;
    };
    // TextureCache handles reuse between frames. Bevy additionally shares
    // compatible A/B targets among cameras during one preparation pass.
    std::unordered_map<std::string, SharedMainTextures> shared_main_textures;
    for (auto&& [entity, camera, view, texture_usage, msaa] : views.iter()) {
        if (!camera.target || !camera.physical_target_size) {
            // Bevy destructures the target size and the output attachment in ONE
            // `let .. else` (view/mod.rs:1077-1090) and removes the ViewTarget when
            // either is missing, "to make sure the camera doesn't try rendering to
            // an invalid output attachment". This port had split the condition: the
            // missing-attachment case removed it (below), the missing-target/size
            // case left a stale one behind - which a camera whose target stops
            // resolving then rendered through (CAM-123).
            cmd.entity(entity).template remove<view::ViewTarget>();
            continue;
        }
        const auto& normalized_target = *camera.target;
        const auto attachment_it      = view_target_attachments->attachments.find(normalized_target.identity());
        if (attachment_it == view_target_attachments->attachments.end()) {
            // Match Bevy: an unavailable output attachment invalidates this
            // frame's ViewTarget rather than retaining a stale texture view.
            cmd.entity(entity).template remove<view::ViewTarget>();
            continue;
        }
        // Bevy prepare_view_targets sizes the main textures from the camera's
        // FULL target size (view/mod.rs:1218-1222); the camera viewport only
        // clips the render, it does not resize the target.
        const glm::uvec2 size = *camera.physical_target_size;
        // Bevy prepare_view_targets: the main texture format is Rgba16Float
        // when hdr, else TextureFormat::bevy_default() = Rgba8UnormSrgb - NOT the
        // output format (the post-process blit converts in the fragment
        // shader, view/mod.rs:1061-1093).
        const wgpu::TextureFormat main_format =
            camera.hdr ? wgpu::TextureFormat::eRGBA16Float : wgpu::TextureFormat::eRGBA8UnormSrgb;
        // View formats: the sRGB-suffixed twin when the main format is
        // non-sRGB (Bevy descriptor.view_formats).
        std::array<wgpu::TextureFormat, 1> view_formats{main_format};
        std::size_t view_format_count = 0;
        if (main_format == wgpu::TextureFormat::eRGBA8Unorm) {
            view_formats[0]   = wgpu::TextureFormat::eRGBA8UnormSrgb;
            view_format_count = 1;
        } else if (main_format == wgpu::TextureFormat::eBGRA8Unorm) {
            view_formats[0]   = wgpu::TextureFormat::eBGRA8UnormSrgb;
            view_format_count = 1;
        }
        const wgpu::TextureUsage main_usage = texture_usage.usage;
        const std::uint32_t sample_count    = view::samples(msaa);
        const auto target_identity          = normalized_target.identity();
        const auto shared_key = std::to_string(target_identity.kind) + ':' + std::to_string(target_identity.value) +
                                ':' + std::to_string(static_cast<std::uint64_t>(main_usage)) + ':' +
                                std::to_string(camera.hdr) + ':' + std::to_string(sample_count) + ':' +
                                std::to_string(size.x) + ':' + std::to_string(size.y);
        auto [shared_it, inserted] = shared_main_textures.try_emplace(shared_key);
        if (inserted) {
            auto& shared = shared_it->second;
            // MSAA sample texture shared by A and B (Bevy
            // prepare_view_targets creates main_texture_sampled).
            if (sample_count > 1) {
                wgpu::TextureDescriptor descriptor;
                descriptor.setSize({std::max<std::uint32_t>(1, size.x), std::max<std::uint32_t>(1, size.y), 1})
                    .setFormat(main_format)
                    .setUsage(wgpu::TextureUsage::eRenderAttachment)
                    .setDimension(wgpu::TextureDimension::e2D)
                    .setSampleCount(sample_count)
                    .setMipLevelCount(1)
                    .setViewFormats(std::span<const wgpu::TextureFormat>(view_formats.data(), view_format_count))
                    .setLabel("main_texture_sampled");
                shared.sampled =
                    texture_cache->get(*device,
                                       render_resource::TextureCacheKey{
                                           .format       = main_format,
                                           .width        = std::max(1u, size.x),
                                           .height       = std::max(1u, size.y),
                                           .sample_count = sample_count,
                                           .usage        = wgpu::TextureUsage::eRenderAttachment,
                                           .label        = "main_texture_sampled",
                                           .view_formats = std::vector<wgpu::TextureFormat>(
                                               view_formats.begin(), view_formats.begin() + view_format_count)},
                                       descriptor);
            }
            auto make_main_texture = [&](const char* label) {
                wgpu::TextureDescriptor descriptor;
                descriptor.setSize({std::max<std::uint32_t>(1, size.x), std::max<std::uint32_t>(1, size.y), 1})
                    .setFormat(main_format)
                    .setUsage(main_usage)
                    .setDimension(wgpu::TextureDimension::e2D)
                    .setSampleCount(1)
                    .setMipLevelCount(1)
                    .setViewFormats(std::span<const wgpu::TextureFormat>(view_formats.data(), view_format_count))
                    .setLabel(label);
                return texture_cache->get(*device,
                                          render_resource::TextureCacheKey{
                                              .format       = main_format,
                                              .width        = std::max(1u, size.x),
                                              .height       = std::max(1u, size.y),
                                              .sample_count = 1,
                                              .usage        = main_usage,
                                              .label        = label,
                                              .view_formats = std::vector<wgpu::TextureFormat>(
                                                  view_formats.begin(), view_formats.begin() + view_format_count)},
                                          descriptor);
            };
            shared.a            = make_main_texture("main_texture_a");
            shared.b            = make_main_texture("main_texture_b");
            shared.main_texture = std::make_shared<std::atomic<std::uint32_t>>(0);
        }
        const auto clear_color = [&]() -> std::optional<glm::vec4> {
            if (std::holds_alternative<::epix::camera::ClearColorConfig::None>(camera.clear_color)) return std::nullopt;
            if (const auto* custom = std::get_if<::epix::camera::ClearColorConfig::Custom>(&camera.clear_color)) {
                return ::epix::color::LinearRgba(custom->color).vec4();
            }
            return global_clear_color->to_linear_vec4();
        }();
        const auto& shared = shared_it->second;
        view::MainTargetTextures main_textures;
        main_textures.a = render_resource::ColorAttachment(shared.a, shared.sampled, std::nullopt, clear_color);
        main_textures.b = render_resource::ColorAttachment(shared.b, shared.sampled, std::nullopt, clear_color);
        main_textures.main_texture = shared.main_texture;

        view::ViewTarget target;
        target.main_textures        = std::move(main_textures);
        target.main_texture_format_ = main_format;
        target.output_attachment    = attachment_it->second;
        target.texture_view         = target.main_textures.a.texture.default_view;
        target.format               = main_format;
        cmd.entity(entity).insert(std::move(target));
    }
}

void view::clear_view_attachments(ResMut<ViewTargetAttachments> view_target_attachments) {
    // Bevy clear_view_attachments (view/mod.rs:1042-1044): the per-frame
    // output attachments are dropped before window surfaces are reconfigured.
    view_target_attachments->attachments.clear();
}

void view::cleanup_view_targets_for_resize(Commands cmd,
                                           Res<window::ExtractedWindows> windows,
                                           Query<Item<Entity, const camera::ExtractedCamera&>> cameras) {
    // Bevy cleanup_view_targets_for_resize (view/mod.rs:1046-1059): when the
    // targeted window was resized (or its present mode changed), drop the
    // camera's ViewTarget so prepare_view_target recreates the main textures
    // at the new size.
    for (auto&& [entity, camera] : cameras.iter()) {
        if (camera.target)
            if (auto* win_ref = std::get_if<::epix::window::NormalizedWindowRef>(&*camera.target)) {
                if (auto it = windows->windows.find(win_ref->entity()); it != windows->windows.end()) {
                    if (it->second.size_changed || it->second.present_mode_changed) {
                        cmd.entity(entity).template remove<view::ViewTarget>();
                    }
                }
            }
    }
}

std::size_t getOffsetInUniform(std::size_t index, std::size_t size, std::size_t alignment) {
    std::size_t stride = (size + alignment - 1) / alignment * alignment;
    return index * stride;
}

void create_uniform_for_view(Commands cmd,
                             Query<Item<Entity,
                                        const view::ExtractedView&,
                                        Opt<const camera::ExtractedCamera&>,
                                        Opt<const camera::MipBias&>,
                                        Opt<const ::epix::camera::Frustum&>,
                                        Opt<const camera::TemporalJitter&>,
                                        Opt<const ::epix::camera::MainPassResolutionOverride&>>> views,
                             Res<wgpu::Device> device,
                             ResMut<view::ViewUniforms> view_uniforms,
                             Res<wgpu::Queue> queue,
                             Res<FrameCount> frame_count) {
    // Populate the ViewUniforms dynamic uniform buffer (Bevy prepare_view_uniforms,
    // view/mod.rs:906-969) through the direct writer path.
    view_uniforms->uniforms.clear();
    view_uniforms->offsets.clear();
    // Bevy get_writer returns None when there are no views: nothing to upload
    // (uniform_buffer.rs:270) 閳?skip silently instead of logging an error.
    if (views.iter().max_remaining() == 0) {
        return;
    }
    auto writer = view_uniforms->uniforms.get_writer(views.iter().max_remaining(), device.get(), queue.get());
    if (!writer) {
        spdlog::error("Failed to create direct uniform writer for views");
        return;
    }
    for (auto&& [entity, view, opt_camera, opt_mip_bias, opt_frustum, opt_temporal_jitter, opt_resolution_override] :
         views.iter()) {
        const glm::vec4 viewport_vec = glm::vec4(view.viewport);
        glm::vec4 main_pass_viewport = viewport_vec;
        if (opt_resolution_override) {
            main_pass_viewport.z = static_cast<float>(opt_resolution_override->get().size.x);
            main_pass_viewport.w = static_cast<float>(opt_resolution_override->get().size.y);
        }
        const glm::mat4 unjittered_projection = view.clip_from_view;
        glm::mat4 clip_from_view              = unjittered_projection;
        if (opt_temporal_jitter) {
            opt_temporal_jitter->get().jitter_projection(clip_from_view, glm::vec2(main_pass_viewport.z, main_pass_viewport.w));
        }
        const glm::mat4 view_from_clip         = glm::inverse(clip_from_view);
        const glm::mat4 world_from_view_matrix = view.world_from_view.matrix;
        const glm::mat4 view_from_world        = glm::inverse(world_from_view_matrix);
        const glm::mat4 clip_from_world        = opt_temporal_jitter
                                                     ? clip_from_view * view_from_world
                                                     : view.clip_from_world.value_or(clip_from_view * view_from_world);
        // The frustum holds its planes as half-spaces now (Bevy's `Frustum` does
        // too), while the uniform carries them as `(normal.xyz, d)`.
        std::array<glm::vec4, 6> frustum_planes{};
        if (opt_frustum) {
            const auto& planes = opt_frustum->get().planes;
            for (std::size_t i = 0; i < planes.size(); ++i) frustum_planes[i] = planes[i].normal_d();
        }
        ViewUniform uniform{
            .clip_from_world            = clip_from_world,
            .unjittered_clip_from_world = unjittered_projection * view_from_world,
            .world_from_clip            = world_from_view_matrix * view_from_clip,
            .world_from_view            = world_from_view_matrix,
            .view_from_world            = view_from_world,
            .clip_from_view             = clip_from_view,
            .view_from_clip             = view_from_clip,
            .world_position             = glm::vec3(world_from_view_matrix[3]),
            .exposure                   = opt_camera ? opt_camera->get().exposure : ::epix::camera::Exposure{}.exposure(),
            .viewport                   = viewport_vec,
            .main_pass_viewport         = main_pass_viewport,
            .frustum                    = frustum_planes,
            .color_grading              = view::to_uniform(view.color_grading),
            .mip_bias                   = opt_mip_bias ? opt_mip_bias->get().bias : 0.0f,
            .frame_count                = frame_count.get().count,
        };
        const std::uint32_t offset = writer->write(uniform);
        view_uniforms->offsets.push_back(offset);
        cmd.entity(entity).insert(ViewUniformOffset{offset});
    }
    // wgpu-native lacks wgpu's mapped write-buffer view. Releasing the
    // writer queues the one staged upload before the pipelines bind it.
    writer.reset();
}

void view::ViewPlugin::attach(App& app) {
    spdlog::debug("[render.view] Attaching ViewPlugin.");

    // Register view shader libraries into the embedded asset registry
    {
        auto& world   = app.world_mut();
        auto registry = world.get_resource_mut<epix::assets::EmbeddedAssetRegistry>();
        auto server   = world.get_resource<epix::assets::AssetServer>();
        if (registry && server) {
            // WGSL
            {
                auto bytes = std::span<const std::byte>(reinterpret_cast<const std::byte*>(kViewShaderWgsl.data()),
                                                        kViewShaderWgsl.size());
                registry->get().insert_asset_static("epix/shaders/view.wgsl", bytes);
            }
            // Slang
            {
                auto bytes = std::span<const std::byte>(reinterpret_cast<const std::byte*>(kViewShaderSlang.data()),
                                                        kViewShaderSlang.size());
                registry->get().insert_asset_static("epix/shaders/view.slang", bytes);
            }
            // Strong ownership belongs to this app, not the first app created
            // in the process. Shader consumers need not keep library handles.
            world.insert_resource(ViewShaderLibraryHandles{
                server->get().load<epix::shader::Shader>("embedded://epix/shaders/view.wgsl"),
                server->get().load<epix::shader::Shader>("embedded://epix/shaders/view.slang")});
        } else {
            spdlog::warn(
                "[render.view] EmbeddedAssetRegistry or AssetServer not available. View shader library not "
                "registered.");
        }
    }
    // Bevy ViewPlugin adds RenderVisibilityRangePlugin (view/mod.rs:105-110).
    app.add_plugins(RenderVisibilityRangePlugin{});
    if (auto sub_app = app.get_sub_app_mut(render::Render)) {
        // Bevy creates this render-device-dependent state only in the RenderApp;
        // keeping it out of the main world also permits ViewPlugin to be used
        // without a renderer, as Bevy permits.
        // Bevy view/mod.rs:141-142: ViewUniforms + ViewTargetAttachments are
        // initialized in the render app (clear_view_attachments needs the latter).
        sub_app->get().world_mut().init_resource<ViewTargetAttachments>();
        // Bevy ViewUniforms::from_world (view/mod.rs:598-609): label +
        // conditional STORAGE usage when storage buffers are available.
        {
            view::ViewUniforms view_uniforms;
            if (auto limits = sub_app->get().world().get_resource<wgpu::Limits>()) {
                view_uniforms.uniforms = render_resource::DynamicUniformBuffer<view::ViewUniform>::new_with_alignment(
                    limits->get().minUniformBufferOffsetAlignment);
            }
            view_uniforms.uniforms.set_label("view_uniforms_buffer");
            if (auto limits = sub_app->get().world().get_resource<wgpu::Limits>();
                limits && limits->get().maxStorageBuffersPerShaderStage > 0) {
                view_uniforms.uniforms.add_usages(wgpu::BufferUsage::eStorage);
            }
            sub_app->get().world_mut().insert_resource(std::move(view_uniforms));
        }
        // Bevy ViewPlugin: clear_view_attachments + cleanup_view_targets_for_resize
        // run in ManageViews before create_surfaces (view/mod.rs:116-122) so
        // stale TextureViews are dropped before surface reconfiguration.
        sub_app->get().add_systems(
            Render, into(clear_view_attachments, cleanup_view_targets_for_resize)
                        .before(window::create_surfaces)
                        .in_set(RenderSystems::ManageViews)
                        .set_names(std::array{"clear view attachments", "cleanup view targets for resize"}));
        sub_app->get().add_systems(Render, into(prepare_view_attachments)
                                               .after(window::prepare_windows)
                                               .before(prepare_view_target)
                                               .in_set(RenderSystems::ManageViews)
                                               .set_name("prepare view attachments"));
        sub_app->get().add_systems(Render, into(prepare_view_target)
                                               .after(prepare_view_attachments)
                                               .in_set(RenderSystems::ManageViews)
                                               .set_name("prepare view targets"));
        sub_app->get().add_systems(Render, into(create_uniform_for_view)
                                               .in_set(render::RenderSystems::PrepareResources)
                                               .set_name("create view uniforms"));
    }
}

void epix::render::camera::CameraPlugin::attach(App& app) {
    // Bevy render::camera::CameraPlugin owns render-facing requirements.
    // Keep them distinct from epix::camera::CameraPlugin, which owns only
    // camera-module projection and visibility setup.
    app.world_mut().register_required_components_with<::epix::camera::Camera>([] { return view::Msaa::Sample4; });
    app.world_mut().register_required_components_with<::epix::camera::Camera>(
        [] { return sync_world::SyncToRenderWorld{}; });
    app.world_mut().register_required_components_with<::epix::camera::Camera3d>([] { return view::ColorGrading{}; });
    app.world_mut().register_required_components_with<::epix::camera::Camera3d>(
        [] { return ::epix::camera::Exposure{}; });

    app.sub_app_mut(Render).then([](App& render_app) {
        render_app.world_mut().init_resource<SortedCameras>();
        render_app.add_systems(ExtractSchedule, into(extract_cameras).set_name("extract cameras"));
        render_app.add_systems(Render, into(sort_cameras).in_set(RenderSystems::ManageViews).set_name("sort cameras"));
        if (auto render_graph = render_app.get_resource_mut<graph::RenderGraph>()) {
            render_graph->get().add_node(CameraDriverNodeLabel, CameraDriverNode{});
        }
    });

    // Bevy render::camera::CameraPlugin extracts ClearColor and owns the
    // main-world camera target update path, including manual texture views.
    app.add_plugins(ExtractResourcePlugin<::epix::camera::ClearColor>{});
    app.add_systems(app::PostUpdate, into(view::update_manual_texture_view_cameras)
                                         .after(::epix::camera::CameraUpdateSystems::CameraUpdateSystem)
                                         .set_name("update manual texture view cameras"));
}

void camera::extract_cameras(
    Commands cmd,
    Extract<Query<Item<Entity,
                       sync_world::RenderEntity,
                       const ::epix::camera::Camera&,
                       const ::epix::camera::RenderTarget&,
                       const CameraRenderGraph&,
                       const transform::GlobalTransform&,
                       const ::epix::camera::VisibleEntities&,
                       const ::epix::camera::Frustum&,
                       Opt<const ::epix::camera::RenderLayers&>,
                       Opt<const camera::MipBias&>,
                       Opt<const camera::TemporalJitter&>,
                       Opt<const view::Hdr&>,
                       Opt<const view::ColorGrading&>,
                       Opt<const ::epix::camera::Exposure&>,
                       Opt<const ::epix::camera::MainPassResolutionOverride&>,
                       const view::Msaa&,
                       const ::epix::camera::CameraMainTextureUsages&,
                       Opt<const ::epix::camera::Projection&>,
                       Opt<const view::NoIndirectDrawing&>>>> cameras,
    Res<batching::GpuPreprocessingSupport> gpu_preprocessing_support,
    Extract<Query<sync_world::RenderEntity>> mapper,
    Extract<Query<Entity, With<::epix::window::PrimaryWindow, ::epix::window::Window>>> primary_window) {
    // Bevy extract_cameras (bevy_render-0.18.0/src/camera.rs:473-601): cameras
    // are synchronized to the render world (SyncToRenderWorld) and the extracted
    // camera components are inserted onto the camera's synced render entity --
    // the SAME entity that later carries ViewTarget, so the extracted camera
    // components (e.g. ExtractComponentPlugin's Tonemapping/DebandDither) and
    // the render targets live on one entity, exactly as Bevy. Epix previously
    // spawned a separate TemporaryRenderEntity, splitting them.
    auto primary = primary_window.single();

    for (auto&& [entity, render_entity, camera, target, graph, gtransform, visible_entities, frustum, opt_render_layer,
                 opt_mip_bias, opt_temporal_jitter, opt_hdr, opt_color_grading, opt_exposure, opt_resolution_override,
                 msaa, main_texture_usages, opt_projection, opt_no_indirect_drawing] : cameras.iter()) {
        const auto remove_camera_view = [&] {
            cmd.entity(render_entity.id())
                .remove<ExtractedCamera, view::ExtractedView, view::RenderVisibleEntities, view::Msaa,
                        ::epix::camera::CameraMainTextureUsages, ::epix::camera::Frustum, camera::MipBias,
                        camera::TemporalJitter, ::epix::camera::RenderLayers, ::epix::camera::Projection,
                        ::epix::camera::MainPassResolutionOverride, view::NoIndirectDrawing>();
        };
        if (!camera.is_active) {
            remove_camera_view();
            continue;
        }
        const auto target_size   = camera.physical_target_size();
        const auto viewport_size = camera.physical_viewport_size();
        const auto viewport_rect = camera.physical_viewport_rect();
        if (!target_size || !viewport_size || !viewport_rect) {
            // Bevy destructures these three facts in one `if let` with no `else`
            // (camera.rs:489-506), so a camera that cannot resolve its sizes is left
            // exactly as the previous frame extracted it. This port used to remove
            // the view here, which dropped the camera for that frame (CAM-122);
            // `prepare_view_target` removes the ViewTarget in the same situation
            // (CAM-123), so nothing renders to the stale target in the meantime.
            continue;
        }
        if (target_size->x == 0 || target_size->y == 0) {
            remove_camera_view();
            continue;
        }
        // Bevy normalizes the target inside the insert and keeps the camera even
        // when it answers `None` (camera.rs:405,532): the extracted camera, view and
        // visible entities all exist with a null target, and the downstream systems
        // skip it - `sort_cameras` assigns no per-target index, `prepare_view_target`
        // removes the ViewTarget so nothing renders to a stale output attachment
        // (CAM-123), and `CameraDriverNode` still runs the graph because only a
        // *window* target can veto it (camera_driver_node.rs:43-55).
        auto normalized_target      = target.normalize(primary);
        const auto viewport_origin = viewport_rect->min;

        // Bevy represents HDR as a dedicated marker component.
        const bool hdr = opt_hdr.has_value();
        view::RenderVisibleEntities render_visible_entities;
        for (const auto& [visibility_class, main_entities] : visible_entities.entities) {
            auto& render_entities = render_visible_entities.entities[visibility_class];
            render_entities.reserve(main_entities.size());
            for (const Entity main_entity : main_entities) {
                const Entity mapped = mapper.get(main_entity)
                                          .transform([](const sync_world::RenderEntity& re) { return re.id(); })
                                          .value_or(Entity::PLACEHOLDER);
                render_entities.emplace_back(mapped, sync_world::MainEntity{main_entity});
            }
        }
        auto commands = cmd.entity(render_entity.id());
        // single call to insert to reduce overhead
        commands.insert(
            ExtractedCamera{
                .target                 = normalized_target,
                .physical_viewport_size = *viewport_size,
                .physical_target_size   = *target_size,
                .viewport               = camera.viewport,
                .render_graph           = static_cast<const graph::GraphLabel&>(graph),
                .order                  = camera.order,
                .clear_color            = camera.clear_color,
                .hdr                    = hdr,
                .exposure       = opt_exposure ? opt_exposure->get().exposure() : ::epix::camera::Exposure{}.exposure(),
                .output_mode    = camera.output_mode,
                .msaa_writeback = camera.msaa_writeback,
            },
            view::ExtractedView{
                .retained_view_entity =
                    view::RetainedViewEntity::create(sync_world::MainEntity{entity}, std::nullopt, 0),
                .clip_from_view  = camera.computed.clip_from_view,
                .world_from_view = gtransform,
                .hdr             = hdr,
                .viewport        = glm::uvec4(viewport_origin.x, viewport_origin.y, viewport_size->x, viewport_size->y),
                .invert_culling  = camera.invert_culling,
                .color_grading   = opt_color_grading ? opt_color_grading->get() : view::ColorGrading{},
            },
            std::move(render_visible_entities),
            // Bevy extracts render::view::Msaa via ExtractComponentPlugin.
            view::Msaa{msaa}, ::epix::camera::CameraMainTextureUsages{main_texture_usages},
            ::epix::camera::Frustum{frustum});
        // Bevy extracts MipBias only when the camera has one (ExtractComponentPlugin);
        // prepare_view_uniforms then falls back to 0.0 when absent.
        if (opt_mip_bias) {
            commands.insert(camera::MipBias{opt_mip_bias->get().bias});
        }
        if (opt_temporal_jitter) {
            commands.insert(camera::TemporalJitter{opt_temporal_jitter->get().offset});
        }
        if (opt_render_layer) {
            commands.insert(::epix::camera::RenderLayers{opt_render_layer->get()});
        }
        if (opt_projection) {
            commands.insert(::epix::camera::Projection{opt_projection->get()});
        }
        if (opt_resolution_override) {
            commands.insert(::epix::camera::MainPassResolutionOverride{opt_resolution_override->get().size});
        }
        // Bevy insert/remove NoIndirectDrawing based on the culling support
        // (camera.rs:591-600): insert when the camera requests no indirect
        // drawing or the platform can't cull, otherwise REMOVE a stale marker.
        if (opt_no_indirect_drawing || !gpu_preprocessing_support->is_culling_supported()) {
            commands.insert(view::NoIndirectDrawing{});
        } else {
            commands.remove<view::NoIndirectDrawing>();
        }
    }
}

void epix::render::camera::CameraDriverNode::update(World& world) {
    if (!cameras) {
        cameras = world.try_query<Item<const ExtractedCamera&>>();
    } else {
        cameras->update_archetypes(world);
    }
}

std::expected<void, graph::NodeRunError> epix::render::camera::CameraDriverNode::run(graph::GraphContext& graph,
                                                                                     graph::RenderContext& render_ctx,
                                                                                     const World& world) {
    // Bevy CameraDriverNode owns this persistent query state instead of
    // recreating an ad-hoc query for every graph run.
    auto sorted  = world.get_resource<SortedCameras>();
    auto windows = world.get_resource<window::ExtractedWindows>();
    if (!sorted || !windows || !cameras) return {};

    std::unordered_set<Entity> camera_windows;
    for (const auto& sorted_camera : sorted->get().cameras) {
        auto opt = cameras->query(world).get(sorted_camera.entity);
        if (!opt) continue;
        const auto& [camera] = *opt;

        bool run_graph = true;
        if (const auto* window_ref = camera.target
                                         .transform([](const auto& target) {
                                             return std::get_if<::epix::window::NormalizedWindowRef>(&target);
                                         })
                                         .value_or(nullptr)) {
            const auto window = windows->get().windows.find(window_ref->entity());
            if (window != windows->get().windows.end() && window->second.physical_width > 0 &&
                window->second.physical_height > 0) {
                camera_windows.insert(window_ref->entity());
            } else {
                run_graph = false;
            }
        }
        if (run_graph && !graph.run_sub_graph(camera.render_graph, {}, sorted_camera.entity)) {
            spdlog::warn("Failed to run camera render graph for entity {:#x}, with render graph label {}",
                         sorted_camera.entity.index, camera.render_graph.type_index().short_name());
            return std::unexpected(graph::NodeRunError::RunSubGraphError);
        }
    }

    // Bevy also clears every acquired swapchain image that no camera graph
    // will touch. WGPU requires work before a presented acquired frame.
    const auto global_clear_color = world.get_resource<::epix::camera::ClearColor>();
    if (!global_clear_color) return {};
    for (const auto& [entity, window] : windows->get().windows) {
        if (camera_windows.contains(entity) && render_ctx.has_command_encoder()) continue;
        if (!window.swapchain_texture_view) continue;
        // The resource stores Bevy's color; a swapchain clear writes linear values.
        const glm::vec4 clear = global_clear_color->get().to_linear_vec4();
        auto attachment = wgpu::RenderPassColorAttachment()
                              .setView(window.swapchain_texture_view)
                              .setDepthSlice(~0u)
                              .setLoadOp(wgpu::LoadOp::eClear)
                              .setStoreOp(wgpu::StoreOp::eStore)
                              .setClearValue(wgpu::Color(clear.r, clear.g, clear.b, clear.a));
        auto pass       = render_ctx.command_encoder().beginRenderPass(
            wgpu::RenderPassDescriptor().setColorAttachments(std::array{attachment}));
        pass.end();
    }
    return {};
}

void view::prepare_view_attachments(Res<window::ExtractedWindows> extracted_windows,
                                    Res<texture::ManualTextureViews> manual_texture_views,
                                    Query<Item<const camera::ExtractedCamera&>> cameras,
                                    ResMut<ViewTargetAttachments> view_target_attachments) {
    // Bevy view/mod.rs:1012-1039: prepare the default output once per target,
    // leaving a later extension (such as ScreenshotPlugin) free to override it.
    for (const auto& [extracted_camera] : cameras.iter()) {
        if (!extracted_camera.target) continue;
        const auto& target   = *extracted_camera.target;
        const auto target_id = target.identity();
        if (view_target_attachments->attachments.contains(target_id)) continue;
        auto texture_view =
            camera::NormalizedRenderTargetExt::get_texture_view(target, *extracted_windows, *manual_texture_views);
        auto texture_format = camera::NormalizedRenderTargetExt::get_texture_view_format(target, *extracted_windows,
                                                                                         *manual_texture_views);
        if (!texture_view || !*texture_view || !texture_format) continue;
        view_target_attachments->attachments.emplace(
            target_id, view::OutputColorAttachment::create(std::move(*texture_view), *texture_format));
    }
}

namespace epix::render::camera {
void sort_cameras(epix::ecs::ResMut<SortedCameras> sorted_cameras,
                  epix::ecs::Query<epix::ecs::Item<epix::ecs::Entity, epix::ecs::Mut<ExtractedCamera>>> cameras) {
    sorted_cameras->cameras.clear();
    for (auto&& [entity, camera] : cameras.iter()) {
        sorted_cameras->cameras.push_back(
            SortedCamera{entity, camera.get().order, camera.get().target, camera.get().hdr});
    }
    // Bevy uses a stable sort (sort_by): cameras with equal (order, target)
    // keep their extraction order.
    std::ranges::stable_sort(sorted_cameras->cameras,
                             [](const SortedCamera& a, const SortedCamera& b) { return a.sort_key() < b.sort_key(); });
    // Assign per-target indices in sorted order, keyed by (target, hdr)
    // (Bevy camera.rs:744-763). Textures have a distinct identity per handle,
    // so cameras targeting different textures never share a counter.
    std::unordered_map<std::uint64_t, std::size_t> counts;
    std::unordered_map<epix::ecs::Entity, std::size_t> index_for_entity;
    // Bevy camera.rs:633-663: a repeated (order, target) pair cannot be ordered
    // by the sort, so it is collected and reported once below. The list is
    // sorted so the message is the same whichever order extraction ran in.
    std::optional<std::pair<std::ptrdiff_t, std::optional<::epix::camera::RenderTargetId>>> previous_order_target;
    std::vector<std::pair<std::ptrdiff_t, std::optional<::epix::camera::RenderTargetId>>> ambiguities;
    for (const auto& cam : sorted_cameras->cameras) {
        const auto new_order_target =
            std::pair{cam.order, cam.target.transform([](const auto& target) { return target.identity(); })};
        if (previous_order_target && *previous_order_target == new_order_target &&
            std::ranges::find(ambiguities, new_order_target) == ambiguities.end()) {
            ambiguities.push_back(new_order_target);
        }
        previous_order_target = new_order_target;
        if (!cam.target) continue;
        const std::uint64_t key      = (cam.target->identity().value << 1) | static_cast<std::uint64_t>(cam.hdr);
        index_for_entity[cam.entity] = counts[key]++;
    }
    if (!ambiguities.empty()) {
        std::string listed;
        for (const auto& [order, target] : ambiguities) {
            if (!listed.empty()) listed += ", ";
            if (target) {
                listed += std::format("({}, {}:{})", order, target->kind, target->value);
            } else {
                listed += std::format("({}, None)", order);
            }
        }
        spdlog::warn(
            "Camera order ambiguities detected for active cameras with the following priorities: [{}]. To fix this, "
            "ensure there is exactly one Camera entity spawned with a given order for a given RenderTarget. "
            "Ambiguities should be resolved because either (1) multiple active cameras were spawned accidentally, "
            "which will result in rendering multiple instances of the scene or (2) for cases where multiple active "
            "cameras is intentional, ambiguities could result in unpredictable render results.",
            listed);
    }
    for (auto&& [entity, camera] : cameras.iter()) {
        if (auto it = index_for_entity.find(entity); it != index_for_entity.end()) {
            camera.get_mut().sorted_camera_index_for_target = it->second;
        }
    }
}

std::optional<wgpu::TextureView> NormalizedRenderTargetExt::get_texture_view(
    const ::epix::camera::NormalizedRenderTarget& target,
    const window::ExtractedWindows& windows,
    const texture::ManualTextureViews& manual_texture_views) {
    return std::visit(
        utils::visitor{
            [&](const ::epix::window::NormalizedWindowRef& window_ref) -> std::optional<wgpu::TextureView> {
                auto it = windows.windows.find(window_ref.entity());
                return it != windows.windows.end() && it->second.swapchain_texture_view
                           ? std::optional<wgpu::TextureView>{it->second.swapchain_texture_view}
                           : std::nullopt;
            },
            [](const ::epix::camera::ImageRenderTarget& image) -> std::optional<wgpu::TextureView> {
                return image.texture ? std::optional<wgpu::TextureView>{image.texture.createView()} : std::nullopt;
            },
            [&](const ::epix::camera::ManualTextureViewHandle& handle) -> std::optional<wgpu::TextureView> {
                auto it = manual_texture_views.find(handle);
                return it != manual_texture_views.end() && it->second.texture_view
                           ? std::optional<wgpu::TextureView>{it->second.texture_view}
                           : std::nullopt;
            },
            [](const ::epix::camera::NoColorTarget&) -> std::optional<wgpu::TextureView> { return std::nullopt; },
        },
        target);
}

std::optional<wgpu::TextureFormat> NormalizedRenderTargetExt::get_texture_view_format(
    const ::epix::camera::NormalizedRenderTarget& target,
    const window::ExtractedWindows& windows,
    const texture::ManualTextureViews& manual_texture_views) {
    return std::visit(
        utils::visitor{
            [&](const ::epix::window::NormalizedWindowRef& window_ref) -> std::optional<wgpu::TextureFormat> {
                auto it = windows.windows.find(window_ref.entity());
                return it != windows.windows.end() && it->second.swapchain_texture_view
                           ? std::optional<wgpu::TextureFormat>{it->second.swapchain_texture_view_format}
                           : std::nullopt;
            },
            [](const ::epix::camera::ImageRenderTarget& image) -> std::optional<wgpu::TextureFormat> {
                return image.texture ? std::optional<wgpu::TextureFormat>{image.texture.getFormat()} : std::nullopt;
            },
            [&](const ::epix::camera::ManualTextureViewHandle& handle) -> std::optional<wgpu::TextureFormat> {
                auto it = manual_texture_views.find(handle);
                return it != manual_texture_views.end() ? std::optional<wgpu::TextureFormat>{it->second.view_format}
                                                        : std::nullopt;
            },
            [](const ::epix::camera::NoColorTarget&) -> std::optional<wgpu::TextureFormat> { return std::nullopt; },
        },
        target);
}
}  // namespace epix::render::camera
