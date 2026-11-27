#pragma once

#ifndef EPIX_CXX_MODULE
#include <epix/app/plugin.hpp>
#include <epix/common.hpp>
#include <memory>
#include <webgpu/webgpu.hpp>
#endif

namespace epix::render::detail {
struct TextureCachePlugin {
    void attach(app::App& main) const;
};
}  // namespace epix::render::detail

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

    /** Borrow an exclusive texture for the current frame from a render system or
     * graph node. Calls on the same cache may run concurrently. The loan carries
     * no contents guarantee. A copied handle keeps the object alive, but the pool
     * can lend the same texture again after Cleanup. Descriptors with extension
     * chains bypass the pool. */
    [[nodiscard]] CachedTexture get(const wgpu::TextureDescriptor& descriptor) const;
    [[nodiscard]] bool is_empty() const;

   private:
    friend struct epix::render::detail::TextureCachePlugin;

    void end_frame();

    struct Impl;
    std::unique_ptr<Impl> impl_;
};
}  // namespace epix::render::render_resource
