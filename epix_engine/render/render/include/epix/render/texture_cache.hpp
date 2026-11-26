#pragma once

#ifndef EPIX_CXX_MODULE
#include <epix/common.hpp>
#include <memory>
#include <webgpu/webgpu.hpp>
#endif

namespace epix::render {
EPIX_EXPORT struct RenderPlugin;
}

namespace epix::render::render_resource {
/** A GPU texture and its default view. */
EPIX_EXPORT struct CachedTexture {
    wgpu::Texture texture;
    wgpu::TextureView default_view;
};

/** Render-world pool for textures used within one frame. */
EPIX_EXPORT class EPIX_API TextureCache {
   public:
    explicit TextureCache(wgpu::Device device);
    ~TextureCache();
    TextureCache(TextureCache&&) noexcept;
    TextureCache& operator=(TextureCache&&) noexcept;

    /** Borrow an exclusive texture for the current frame. A copied handle does not
     * extend the loan. Descriptors with extension chains bypass the pool. */
    [[nodiscard]] CachedTexture get(const wgpu::TextureDescriptor& descriptor);
    [[nodiscard]] bool is_empty() const noexcept;

   private:
    friend struct epix::render::RenderPlugin;

    void end_frame();

    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace epix::render::render_resource
