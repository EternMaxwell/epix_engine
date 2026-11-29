#pragma once

#ifndef EPIX_CXX_MODULE
#include <epix/app.hpp>
#include <epix/common.hpp>
#include <epix/ecs.hpp>
#include <epix/window.hpp>
#include <functional>
#include <optional>
#include <unordered_map>
#include <utility>
#include <webgpu/webgpu.hpp>
#endif

namespace epix::render::window {
/**
 * @brief A component for window entity, to tell how its surface should be created, cause the backend is unknown.
 */
EPIX_EXPORT using SurfaceCreation = std::function<wgpu::Surface(const wgpu::Instance&)>;
/** @brief Snapshot of a window's rendering parameters extracted into the
 * render world each frame. */
EPIX_EXPORT struct ExtractedWindow {
    /** @brief Entity ID of the source window. */
    ecs::Entity entity;
    /** @brief Functor to create a surface from a wgpu::Instance. */
    SurfaceCreation create_surface;
    /** @brief Window width in physical pixels. */
    int physical_width;
    /** @brief Window height in physical pixels. */
    int physical_height;
    /** @brief Requested present mode. */
    epix::window::PresentMode present_mode;
    /** @brief Optional frame-queue limit extracted from the window. An absent
     * value uses Bevy's default of two. */
    std::optional<std::uint32_t> desired_maximum_frame_latency;
    /** @brief Requested composite alpha mode. */
    epix::window::CompositeAlphaMode alpha_mode;

    /** @brief Texture view of the current swapchain frame. */
    wgpu::TextureView swapchain_texture_view;
    /** @brief Surface texture of the current swapchain frame. */
    wgpu::SurfaceTexture swapchain_texture;
    /** @brief Native format configured on the surface, which can differ from its view format. */
    wgpu::TextureFormat swapchain_texture_format{};
    /** @brief Format of the swapchain texture VIEW: the sRGB-suffixed twin of
     * the surface format so the final output attachment always writes through
     * hardware sRGB encoding (Bevy `swap_chain_texture_view_format`). */
    wgpu::TextureFormat swapchain_texture_view_format;

    /** @brief Whether the window size changed since last frame. */
    bool size_changed = false;
    /** @brief Whether the present mode changed since last frame. */
    bool present_mode_changed = false;
    /** @brief Present at least once, even before any camera rendered (Bevy
     * ExtractedWindow::needs_initial_present). */
    bool needs_initial_present = true;

    /** @brief Whether a swapchain texture is currently held (Bevy
     * ExtractedWindow::has_swapchain_texture). */
    bool has_swapchain_texture() const noexcept {
        return static_cast<bool>(swapchain_texture_view) &&
               (swapchain_texture.status == wgpu::SurfaceGetCurrentTextureStatus::eSuccessOptimal ||
                swapchain_texture.status == wgpu::SurfaceGetCurrentTextureStatus::eSuccessSuboptimal);
    }
    /** @brief Release the held swapchain texture after presenting (Bevy
     * ExtractedWindow::present takes the Option). */
    void release_swapchain_texture() {
        swapchain_texture      = wgpu::SurfaceTexture{};
        swapchain_texture_view = nullptr;
    }
};
/** @brief Resource collecting all extracted windows for the current
 * frame. */
EPIX_EXPORT struct ExtractedWindows {
    ExtractedWindows()                                   = default;
    ExtractedWindows(const ExtractedWindows&)            = delete;
    ExtractedWindows& operator=(const ExtractedWindows&) = delete;
    ExtractedWindows(ExtractedWindows&&)                 = default;
    ExtractedWindows& operator=(ExtractedWindows&&)      = default;

    std::optional<ecs::Entity> primary;
    std::unordered_map<ecs::Entity, ExtractedWindow> windows;
};
/** @brief Plugin that registers window surface creation, extraction,
 * preparation, and presentation systems. */
EPIX_EXPORT struct EPIX_API WindowRenderPlugin {
    void attach(app::App&);
};
}  // namespace epix::render::window
