#include <spdlog/spdlog.h>

#include <algorithm>
#include <array>
#include <epix/extract.hpp>
#include <epix/render/schedule.hpp>
#include <ranges>
#include <unordered_set>

#include "camera_systems.hpp"

using namespace epix::render::window;
using namespace epix::window;
using namespace epix::ecs;
using namespace epix::app;

namespace {
constexpr std::uint32_t kDefaultDesiredMaximumFrameLatency = 2;

struct SurfaceData {
    wgpu::Surface surface;
    wgpu::SurfaceConfiguration config;
};
using WindowSurfaces = std::unordered_map<Entity, SurfaceData>;

/** @brief sRGB-suffixed variant of a surface format, or nullopt when the
 * format is already sRGB (Bevy
 * TextureFormat::add_srgb_suffix). Defined below in this namespace alongside resolve_present_mode. */
std::optional<wgpu::TextureFormat> srgb_suffix(wgpu::TextureFormat format);

bool needs_surface_reconfigure(const ExtractedWindow& window) noexcept {
    return window.size_changed || window.present_mode_changed;
}

void extract_windows(ResMut<ExtractedWindows> extracted_windows,
                     Extract<Query<Item<Entity, const Window&, const SurfaceCreation&, Has<PrimaryWindow>>>> windows,
                     ResMut<WindowSurfaces> window_surfaces,
                     Extract<EventReader<WindowClosed>> closed) {
    auto& cached_windows = extracted_windows->windows;
    extracted_windows->primary.reset();
    // Update existing windows and add new ones
    for (auto&& [entity, window, surface_fn, primary] : windows.iter()) {
        auto it = cached_windows.find(entity);
        if (it != cached_windows.end()) {
            // Update existing window
            auto& extracted = it->second;
            // Bevy clamps the physical size to at least 1 pixel (a 0-size
            // minimized window would fail surface configuration).
            const int physical_width  = std::max(1, window.physical_size.first);
            const int physical_height = std::max(1, window.physical_size.second);
            if (extracted.physical_width != physical_width || extracted.physical_height != physical_height) {
                extracted.physical_width  = physical_width;
                extracted.physical_height = physical_height;
                extracted.size_changed    = true;
            }
            if (extracted.present_mode != window.present_mode) {
                extracted.present_mode         = window.present_mode;
                extracted.present_mode_changed = true;
            }
            // Bevy window/mod.rs:159-165: if we called present on the previous
            // swap-chain texture last update (so swapchain_texture was taken),
            // drop the swap chain frame here; otherwise we can keep it for the
            // next update as an optimization (prepare_windows reuses it).
            if (!extracted.has_swapchain_texture()) {
                extracted.swapchain_texture_view = nullptr;
            }
        } else {
            // Not extracted, extract.
            cached_windows.emplace(
                entity, ExtractedWindow{
                            .entity                        = entity,
                            .create_surface                = surface_fn,
                            .physical_width                = std::max(1, window.physical_size.first),
                            .physical_height               = std::max(1, window.physical_size.second),
                            .present_mode                  = window.present_mode,
                            .desired_maximum_frame_latency = window.desired_maximum_frame_latency,
                            .alpha_mode                    = window.composite_alpha_mode,
                        });
        }
        if (primary) {
            extracted_windows->primary = entity;
        }
    }

    // Windows can leave the source query without a WindowClosed event.
    for (auto it = cached_windows.begin(); it != cached_windows.end();) {
        const auto entity = it->first;
        if (windows.contains(entity)) {
            ++it;
        } else {
            it = cached_windows.erase(it);
            window_surfaces->erase(entity);
        }
    }

    // Remove closed windows
    for (auto&& event : closed.read()) {
        Entity closed_entity = event.window;
        spdlog::debug("[render.window] Window entity {} closed, removing.", closed_entity.index);
        cached_windows.erase(closed_entity);
        window_surfaces->erase(closed_entity);
        if (extracted_windows->primary == closed_entity) {
            extracted_windows->primary.reset();
        }
    }
}

void release_view_attachments(
    Commands commands,
    Res<ExtractedWindows> windows,
    ResMut<epix::render::view::ViewTargetAttachments> outputs,
    Query<Item<Entity, const epix::render::view::ViewTarget&>> views) {
    // Drop references to the old swapchain views before reconfiguring their surfaces.
    // A camera can already have changed targets or become inactive in Extract.
    std::unordered_set<WGPUTextureView> retiring_views;
    for (const auto& window : windows->windows | std::views::values) {
        if (!needs_surface_reconfigure(window)) continue;
        if (window.swapchain_texture_view) retiring_views.insert(window.swapchain_texture_view.raw());

        // A presented image no longer has a handle in ExtractedWindow, but last
        // frame's attachments can still share its view with a ViewTarget.
        const ::epix::camera::NormalizedRenderTarget target{NormalizedWindowRef{window.entity}};
        if (const auto output = outputs->attachments.find(target.identity()); output != outputs->attachments.end())
            retiring_views.insert(output->second.view().raw());
    }
    outputs->attachments.clear();
    if (retiring_views.empty()) return;
    for (auto&& [entity, view] : views.iter()) {
        if (retiring_views.contains(view.output().view().raw()))
            commands.entity(entity).remove<epix::render::view::ViewTarget>();
    }
}

void prepare_windows(ResMut<ExtractedWindows> windows, Res<WindowSurfaces> window_surfaces) {
    std::vector<std::pair<Entity, std::string>> errors;
    for (auto&& window : windows->windows | std::views::values) {
        auto it = window_surfaces->find(window.entity);
        if (it == window_surfaces->end()) continue;

        // Bevy window/mod.rs:272-275: if the previous frame was not presented
        // (swapchain texture still held), keep using it instead of acquiring a
        // new one. Re-acquiring an unpresented texture would exhaust the
        // swapchain and surface as a ~1s Timeout/"Unknown" error.
        if (window.has_swapchain_texture() && !needs_surface_reconfigure(window)) {
            continue;
        }

        window.size_changed         = false;
        window.present_mode_changed = false;

        const auto& surface_data = it->second;

        const auto& surface = surface_data.surface;
        if (!surface) continue;

        using Status = wgpu::SurfaceGetCurrentTextureStatus;
        surface.getCurrentTexture(&window.swapchain_texture);
        const bool outdated = window.swapchain_texture.status == Status::eOutdated;
        if (outdated) {
            window.release_swapchain_texture();
            surface.configure(surface_data.config);
            surface.getCurrentTexture(&window.swapchain_texture);
        }
        const auto status = window.swapchain_texture.status;
        if (status != Status::eSuccessOptimal && status != Status::eSuccessSuboptimal) {
            window.release_swapchain_texture();
            const auto reason = outdated ? "Failed to acquire swapchain image after reconfiguration: "
                                         : "Error acquiring swapchain image: ";
            errors.emplace_back(window.entity, reason + std::string(wgpu::to_string(status)));
            continue;
        }

        // Bevy set_swapchain_texture: use the sRGB view when available so the
        // output attachment encodes linear shader output in hardware.
        const auto format      = surface_data.config.format;
        const auto view_format = srgb_suffix(format).value_or(format);
        wgpu::TextureViewDescriptor view_desc;
        view_desc.setFormat(view_format)
            .setDimension(wgpu::TextureViewDimension::e2D)
            .setBaseMipLevel(0)
            .setMipLevelCount(1)
            .setBaseArrayLayer(0)
            .setArrayLayerCount(1)
            .setAspect(wgpu::TextureAspect::eAll);
        window.swapchain_texture_view        = window.swapchain_texture.texture.createView(view_desc);
        window.swapchain_texture_format      = format;
        window.swapchain_texture_view_format = view_format;
    }
    if (!errors.empty()) {
        std::string error_msg = "Failed to acquire swapchain images for windows: ";
        for (auto&& [entity, error] : errors) {
            error_msg += "\n  Entity: " + std::to_string(entity.index) + ", Error: " + error;
        }
        throw std::runtime_error(error_msg);
    }
}

/** @brief Resolve the requested present mode against the surface
 * capabilities using Bevy's fallback chains (window/mod.rs
 * `present_mode`); always ends in Fifo so a supported mode is guaranteed. */
wgpu::PresentMode resolve_present_mode(::epix::window::PresentMode requested,
                                       const wgpu::SurfaceCapabilities& capabilities) {
    // wgpu-native has no AutoVsync/AutoNoVsync values; map the requested mode
    // directly to Bevy's fallback chains (window/mod.rs present_mode).
    std::vector<wgpu::PresentMode> fallbacks;
    switch (requested) {
        case ::epix::window::PresentMode::AutoNoVsync:
            fallbacks = {wgpu::PresentMode::eImmediate, wgpu::PresentMode::eMailbox, wgpu::PresentMode::eFifo};
            break;
        case ::epix::window::PresentMode::AutoVsync:
            fallbacks = {wgpu::PresentMode::eFifoRelaxed, wgpu::PresentMode::eFifo};
            break;
        case ::epix::window::PresentMode::Mailbox:
            fallbacks = {wgpu::PresentMode::eMailbox, wgpu::PresentMode::eImmediate, wgpu::PresentMode::eFifo};
            break;
        case ::epix::window::PresentMode::Immediate:
            fallbacks = {wgpu::PresentMode::eImmediate, wgpu::PresentMode::eFifo};
            break;
        case ::epix::window::PresentMode::FifoRelaxed:
            fallbacks = {wgpu::PresentMode::eFifoRelaxed, wgpu::PresentMode::eFifo};
            break;
        case ::epix::window::PresentMode::Fifo:
        default:
            fallbacks = {wgpu::PresentMode::eFifo};
            break;
    }
    for (auto mode : fallbacks) {
        for (auto available : capabilities.presentModes) {
            if (available == mode) {
                return mode;
            }
        }
    }
    return wgpu::PresentMode::eFifo;
}

/** @brief sRGB-suffixed variant of a surface format, or nullopt when the
 * format is already sRGB (Bevy TextureFormat::add_srgb_suffix). */
std::optional<wgpu::TextureFormat> srgb_suffix(wgpu::TextureFormat format) {
    switch (format) {
        case wgpu::TextureFormat::eBGRA8Unorm:
            return wgpu::TextureFormat::eBGRA8UnormSrgb;
        case wgpu::TextureFormat::eRGBA8Unorm:
            return wgpu::TextureFormat::eRGBA8UnormSrgb;
        default:
            return std::nullopt;
    }
}

void create_surfaces(ResMut<ExtractedWindows> windows,
                     ResMut<WindowSurfaces> window_surfaces,
                     Res<wgpu::Instance> instance,
                     Res<wgpu::Adapter> adapter,
                     Res<wgpu::Device> device) {
    for (auto&& window : windows->windows | std::views::values) {
        if (!window_surfaces->contains(window.entity)) {
            spdlog::debug("[render.window] Creating surface for window entity {}.", window.entity.index);
            wgpu::Surface surface = window.create_surface(*instance);
            wgpu::SurfaceCapabilities capabilities;
            auto status = surface.getCapabilities(*adapter, &capabilities);
            if (status != wgpu::Status::eSuccess) {
                throw std::runtime_error("Failed to get surface capabilities");
            }
            // Bevy: start with the first available format, prefer sRGB
            // (window/mod.rs:374-383).
            if (capabilities.formats.empty()) {
                throw std::runtime_error("No supported formats for surface");
            }
            wgpu::TextureFormat format = capabilities.formats[0];
            for (auto available : capabilities.formats) {
                if (available == wgpu::TextureFormat::eBGRA8UnormSrgb ||
                    available == wgpu::TextureFormat::eRGBA8UnormSrgb) {
                    format = available;
                    break;
                }
            }
            // View formats: the sRGB-suffixed twin when the main format is
            // non-sRGB (Bevy create_surfaces:396-406).
            const auto srgb = srgb_suffix(format);
            auto config =
                wgpu::SurfaceConfiguration()
                    .setDevice(*device)
                    // Bevy's window surface is an output attachment only.
                    // Screenshot/readback paths render into a separate
                    // copyable texture, so requesting copy usage here is both
                    // unnecessary and incompatible with that contract.
                    .setUsage(wgpu::TextureUsage::eRenderAttachment)
                    .setFormat(format)
                    .setWidth(window.physical_width)
                    .setHeight(window.physical_height)
                    // Bevy validates the requested present mode against
                    // capabilities with fallbacks (window/mod.rs:439-483).
                    .setPresentMode(resolve_present_mode(window.present_mode, capabilities))
                    // Bevy's optional NonZeroU32 setting defaults to two.
                    .setNextInChain(wgpu::SurfaceConfigurationExtras().setDesiredMaximumFrameLatency(
                        window.desired_maximum_frame_latency.value_or(kDefaultDesiredMaximumFrameLatency)))
                    .setAlphaMode([&]() {
                        switch (window.alpha_mode) {
                            case CompositeAlphaMode::Auto:
                                return wgpu::CompositeAlphaMode::eAuto;
                            case CompositeAlphaMode::Opacity:
                                return wgpu::CompositeAlphaMode::eOpaque;
                            case CompositeAlphaMode::PreMultiplied:
                                return wgpu::CompositeAlphaMode::ePremultiplied;
                            case CompositeAlphaMode::PostMultiplied:
                                return wgpu::CompositeAlphaMode::eUnpremultiplied;
                            case CompositeAlphaMode::Inherit:
                                return wgpu::CompositeAlphaMode::eInherit;
                            default:
                                return wgpu::CompositeAlphaMode::eAuto;
                        }
                    }());
            if (srgb) config.setViewFormats(std::span{&*srgb, 1});
            surface.configure(config);
            window_surfaces->emplace(window.entity, SurfaceData{std::move(surface), std::move(config)});
        }

        if (needs_surface_reconfigure(window)) {
            spdlog::debug(
                "[render.window] Reconfiguring surface for window entity {} (size_changed={}, "
                "present_mode_changed={}).",
                window.entity.index, window.size_changed, window.present_mode_changed);
            auto& data = window_surfaces->at(window.entity);
            data.config.setWidth(window.physical_width);
            data.config.setHeight(window.physical_height);
            // Re-validate the present mode against current capabilities
            // (Bevy reconfiguration path does the same, window/mod.rs:410-437).
            // Bevy window/mod.rs:447-455: the swapchain texture is normally
            // released on present, but double-check here — reconfiguring a
            // surface while a frame is still acquired triggers wgpu validation
            // errors (e.g. when the previous frame never presented).
            window.release_swapchain_texture();
            wgpu::SurfaceCapabilities reconfig_capabilities;
            data.surface.getCapabilities(*adapter, &reconfig_capabilities);
            data.config.setPresentMode(resolve_present_mode(window.present_mode, reconfig_capabilities));
            data.surface.configure(data.config);
        }
    }
}

void present_windows(ResMut<ExtractedWindows> windows,
                     Res<WindowSurfaces> window_surfaces,
                     Res<epix::render::view::ViewTargetAttachments> outputs) {
    for (auto&& [entity, surface_data] : *window_surfaces) {
        auto& window = windows->windows.at(entity);
        // Gate on whether a texture is actually held: after a failed acquire
        // swapchain_texture is reset to a default SurfaceTexture whose status
        // is eSuccessOptimal (enum 0) but whose texture is null — presenting
        // that would hit wgpu with no acquired frame (Bevy ExtractedWindow::present
        // takes the Option and no-ops when None).
        if (!window.has_swapchain_texture()) continue;
        if (!window.needs_initial_present) {
            // A logical window target can be redirected to an offscreen view in Create.
            // Only count a write to the actually acquired view as a window write.
            const auto& attachments = outputs->attachments;
            const auto id = ::epix::camera::NormalizedRenderTarget{::epix::window::NormalizedWindowRef{entity}};
            const auto it = attachments.find(id.identity());
            if (it == attachments.end() || !it->second.was_written() ||
                it->second.view().raw() != window.swapchain_texture_view.raw())
                continue;
        }
        // Bevy ExtractedWindow::present: present + take the texture;
        // when not presenting, keep the texture so prepare_windows
        // skips re-acquiring next frame.
        const auto status = surface_data.surface.present();
        window.release_swapchain_texture();
        if (status == wgpu::Status::eSuccess) {
            window.needs_initial_present = false;
        } else {
            spdlog::error("[render.window] Failed to present window {}: {}", entity.index, wgpu::to_string(status));
        }
    }
}
}  // namespace

void WindowRenderPlugin::attach(App& app) {
    // A headless app need not install the main-world WindowPlugin.
    app.add_events<WindowClosed>();
    auto& render_app = app.sub_app_mut(epix::render::Render);
    render_app.world_mut().insert_resource(ExtractedWindows{});
    render_app.world_mut().insert_resource(WindowSurfaces{});
    render_app.world_mut().init_resource<epix::render::view::ViewTargetAttachments>();
    render_app.add_systems(::epix::extract::ExtractSchedule, into(extract_windows).set_name("extract windows"));
    render_app.add_systems(epix::render::Render,
                           into(release_view_attachments, create_surfaces, prepare_windows,
                                epix::render::view::detail::prepare_view_attachments)
                               .chain()
                               .in_set(epix::render::RenderSystems::Begin)
                               .set_names(std::array{"release view attachments", "create surfaces", "prepare windows",
                                                     "prepare view attachments"}));
    render_app.add_systems(epix::render::Render, into(present_windows).in_set(epix::render::RenderSystems::Cleanup));
}
