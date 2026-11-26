#pragma once

#ifndef EPIX_CXX_MODULE
#include <atomic>
#include <epix/camera/camera.hpp>
#include <epix/common.hpp>
#include <glm/glm.hpp>
#include <memory>
#include <optional>
#include <unordered_map>
#include <webgpu/webgpu.hpp>
#endif
#include <epix/render/texture_cache.hpp>

namespace epix::render::view {

/** The final destination for a frame. Copies share first-write state. */
EPIX_EXPORT class EPIX_API OutputColorAttachment {
   public:
    OutputColorAttachment(wgpu::TextureView view, wgpu::TextureFormat format);

    const wgpu::TextureView& view() const noexcept;
    wgpu::TextureFormat format() const noexcept;

    /** Clears on the first use if a color is provided; subsequent uses load. */
    wgpu::RenderPassColorAttachment color_attachment(std::optional<glm::vec4> clear_color) const;

    /** For a native pass that writes the output without calling color_attachment(). */
    void mark_as_written() const noexcept;
    bool was_written() const noexcept;

   private:
    struct State;
    std::shared_ptr<State> state_;
};

namespace detail {
struct ViewTargetSystems;
}

/** Main color storage and the separate output destination on a camera peer.
 * Resolve attachment selection in pass order before distributing recording jobs. */
EPIX_EXPORT class EPIX_API ViewTarget {
   public:
    static constexpr auto TEXTURE_FORMAT_HDR = wgpu::TextureFormat::eRGBA16Float;

    ViewTarget(ViewTarget&& other) noexcept;
    ViewTarget& operator=(ViewTarget&& other) noexcept;

    /** The current single-sample image, including the resolved result of an MSAA pass. */
    const wgpu::Texture& main_texture() const noexcept;
    const wgpu::TextureView& main_texture_view() const noexcept;
    wgpu::TextureFormat main_texture_format() const noexcept;
    bool is_hdr() const noexcept { return main_texture_format() == TEXTURE_FORMAT_HDR; }

    /** The sample count for get_color_attachment(), including MSAA. */
    std::uint32_t color_attachment_sample_count() const noexcept;
    wgpu::RenderPassColorAttachment get_color_attachment() const;
    wgpu::RenderPassColorAttachment get_unsampled_color_attachment() const;

    struct PostProcessWrite {
        render_resource::CachedTexture source;
        render_resource::CachedTexture destination;
    };
    /** Switch the current image. The caller must write the returned destination. */
    [[nodiscard]] PostProcessWrite post_process_write() const;

    const OutputColorAttachment& output() const noexcept { return output_; }

   private:
    struct MainTextures;

    ViewTarget(std::shared_ptr<MainTextures> main, OutputColorAttachment output, std::optional<glm::vec4> clear_color);

    wgpu::RenderPassColorAttachment main_attachment(bool multisampled) const;

    std::shared_ptr<MainTextures> main_;
    OutputColorAttachment output_;
    std::optional<glm::vec4> clear_color_;
    mutable std::atomic<std::uint32_t> used_main_{0};

    friend struct detail::ViewTargetSystems;
};

/** The frame's output destinations. Extensions may redirect a target in Create. */
EPIX_EXPORT struct ViewTargetAttachments {
    std::unordered_map<::epix::camera::RenderTargetId, OutputColorAttachment, ::epix::camera::RenderTargetIdHash>
        attachments;
};

}  // namespace epix::render::view
