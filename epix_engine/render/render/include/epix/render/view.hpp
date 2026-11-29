#pragma once

#ifndef EPIX_CXX_MODULE
#include <array>
#include <cstdint>
#include <epix/app.hpp>
#include <epix/camera/camera.hpp>
#include <epix/common.hpp>
#include <epix/render/frame_graph.hpp>
#include <epix/transform.hpp>
#include <epix/window.hpp>
#include <glm/glm.hpp>
#include <optional>
#include <stdexcept>
#include <vector>
#include <webgpu/webgpu.hpp>
#endif

namespace epix::render::camera {
/** @brief Render-side camera integration (Bevy
 * `bevy_render::camera::CameraPlugin`). This is distinct from the
 * camera-module `epix::camera::CameraPlugin`: it owns render-facing camera
 * requirements, extraction, view membership and sorting. */
EPIX_EXPORT struct EPIX_API CameraPlugin {
    void attach(epix::app::App& app) const;
};

/** Select a direct child of the root FrameGraph for this Main-world camera. */
EPIX_EXPORT struct CameraRenderGraph {
    graph::GraphLabel graph;
};

/** Camera graph entry points. Driver is at the root; Output belongs to each routed child. */
EPIX_EXPORT enum class CameraNode { Driver, Output };

EPIX_EXPORT struct ExtractedCamera {
    // This render target is normalized before extraction: a window target is
    // therefore always a window::NormalizedWindowRef containing a concrete entity.
    std::optional<::epix::camera::NormalizedRenderTarget> target;
    std::optional<graph::GraphLabel> render_graph;
    std::optional<glm::uvec2> physical_viewport_size;
    std::optional<glm::uvec2> physical_target_size;
    std::optional<::epix::camera::Viewport> viewport;
    std::ptrdiff_t order = 0;
    ::epix::camera::ClearColorConfig clear_color{};
    /** @brief Whether the camera renders through an HDR intermediate texture
     * (Bevy ExtractedCamera::hdr). */
    bool hdr = false;
    /** @brief Index of this camera among cameras targeting the same render
     * target and HDR mode, assigned after extraction (Bevy
     * ExtractedCamera::sorted_camera_index_for_target). */
    std::size_t sorted_camera_index_for_target = 0;
    /** @brief Linear exposure multiplier (Bevy ExtractedCamera::exposure). */
    float exposure = ::epix::camera::Exposure{}.exposure();
    /** @brief Final output policy (Bevy ExtractedCamera::output_mode). */
    ::epix::camera::CameraOutputMode output_mode{};
    /** @brief MSAA writeback policy (Bevy ExtractedCamera::msaa_writeback). */
    ::epix::camera::MsaaWriteback msaa_writeback = ::epix::camera::MsaaWriteback::Auto;
};
}  // namespace epix::render::camera

namespace epix::render::view {
/** @brief Number of samples for multisample anti-aliasing (Bevy
 * `bevy_render::view::Msaa`). The render-side camera
 * plugin supplies
 * `Sample4` when a Camera is spawned without an explicit value. */
EPIX_EXPORT enum class Msaa : std::uint32_t {
    Off     = 1,
    Sample2 = 2,
    Sample4 = 4,
    Sample8 = 8,
};

/** @brief C++ equivalent of Bevy `Msaa::samples`. */
EPIX_EXPORT inline std::uint32_t samples(Msaa msaa) noexcept { return static_cast<std::uint32_t>(msaa); }

/** @brief C++ equivalent of Bevy `Msaa::from_samples`. */
EPIX_EXPORT inline Msaa msaa_from_samples(std::uint32_t sample_count) {
    switch (sample_count) {
        case 1:
            return Msaa::Off;
        case 2:
            return Msaa::Sample2;
        case 4:
            return Msaa::Sample4;
        case 8:
            return Msaa::Sample8;
        default:
            throw std::runtime_error("Unsupported MSAA sample count: " + std::to_string(sample_count));
    }
}

EPIX_EXPORT struct Hdr {};

/** @brief Marker component: the view does not support indirect drawing (Bevy NoIndirectDrawing). */
EPIX_EXPORT struct NoIndirectDrawing {};
/** @brief Extracted view data: projection, transform, viewport and HDR
 * state for a single camera (Bevy ExtractedView). */
EPIX_EXPORT struct ExtractedView {
    /** @brief Clip-from-view (projection) matrix (Bevy clip_from_view). */
    glm::mat4 clip_from_view{1.f};
    /** @brief World-from-view transform (Bevy world_from_view). */
    transform::GlobalTransform world_from_view;
    /** @brief Optional pre-computed clip-from-world matrix; overrides the
     * derived value when set (Bevy clip_from_world). */
    std::optional<glm::mat4> clip_from_world;
    /** @brief Whether this view renders through an HDR intermediate texture
     * (Bevy hdr). */
    bool hdr = false;
    /** @brief Viewport as (origin.x, origin.y, width, height) (Bevy viewport). */
    glm::uvec4 viewport = glm::uvec4(0, 0, 0, 0);
    /** @brief Invert culling for mirrored views (Bevy invert_culling). */
    bool invert_culling = false;

    /** @brief The clip-from-world matrix, either the cached one or derived. */
    glm::mat4 clip_from_world_or_derived() const noexcept {
        if (clip_from_world) return *clip_from_world;
        return clip_from_view * glm::inverse(world_from_view.matrix);
    }
};

/** @brief CPU layout of Slang epix::view::View. Matrices are column-major. */
EPIX_EXPORT struct alignas(16) ViewUniform {
    glm::mat4 clip_from_world;
    glm::mat4 unjittered_clip_from_world;
    glm::mat4 world_from_clip;
    glm::mat4 world_from_view;
    glm::mat4 view_from_world;
    glm::mat4 clip_from_view;
    glm::mat4 view_from_clip;
    glm::vec3 world_position;
    float exposure;
    glm::vec4 viewport;
    glm::vec4 main_pass_viewport;
    std::array<glm::vec4, 6> frustum;
    float mip_bias;
    std::uint32_t frame_count;
    std::uint32_t padding[2]{};
};
static_assert(sizeof(ViewUniform) == 608);

/** @brief Shared uniform buffer prepared before graph execution. */
EPIX_EXPORT struct ViewUniforms {
    wgpu::Buffer buffer;
};

/** @brief Aligned byte offset into ViewUniforms::buffer for this frame. */
EPIX_EXPORT struct ViewUniformOffset {
    std::uint32_t offset;
};
}  // namespace epix::render::view

namespace epix::render::camera {
/** @brief Render-world camera entities in draw order.
 * Read camera and view data from the corresponding entities. */
EPIX_EXPORT struct SortedCameras {
    std::vector<ecs::Entity> cameras;
};

/** @brief Per-frame temporal jitter in texels (Bevy TemporalJitter). */
EPIX_EXPORT struct TemporalJitter {
    /** @brief Jitter offset in texels. */
    glm::vec2 offset = glm::vec2(0.0f);
    /** @brief Applies Bevy's temporal sub-pixel projection adjustment. */
    void jitter_projection(glm::mat4& clip_from_view, glm::vec2 view_size) const noexcept {
        glm::vec2 jitter = (offset * glm::vec2(2.0f, -2.0f)) / view_size;
        if (clip_from_view[3][3] == 1.0f) {
            jitter *= glm::vec2(clip_from_view[0][0], clip_from_view[1][1]) * 0.5f;
        }
        clip_from_view[2][0] += jitter.x;
        clip_from_view[2][1] += jitter.y;
    }
};

/** @brief Manual mip bias for the camera's textures (Bevy MipBias). */
EPIX_EXPORT struct MipBias {
    /** @brief Bias applied to mip selection (Bevy default -1.0, camera.rs:698-702). */
    float bias = -1.0f;
};

}  // namespace epix::render::camera
