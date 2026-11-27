#include <epix/render/texture_cache.hpp>

#include <algorithm>
#include <epix/app.hpp>
#include <epix/render/schedule.hpp>
#include <functional>
#include <mutex>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace epix::render::render_resource {
namespace {
auto descriptor_fields(const wgpu::TextureDescriptor& d) {
    return std::tuple{std::string_view(d.label), d.format, d.dimension, d.size.width, d.size.height,
                      d.size.depthOrArrayLayers, d.mipLevelCount, d.sampleCount, d.usage};
}

struct TextureDescriptorHash {
    std::size_t operator()(const wgpu::TextureDescriptor& descriptor) const noexcept {
        std::size_t hash = 0;
        const auto combine = [&hash](auto field) {
            hash ^= std::hash<decltype(field)>{}(field) + 0x9e3779b9u + (hash << 6) + (hash >> 2);
        };
        std::apply([&](auto... fields) { (combine(fields), ...); }, descriptor_fields(descriptor));
        for (const auto format : descriptor.viewFormats) combine(format);
        return hash;
    }
};

struct TextureDescriptorEqual {
    bool operator()(const wgpu::TextureDescriptor& a, const wgpu::TextureDescriptor& b) const {
        return descriptor_fields(a) == descriptor_fields(b) && std::ranges::equal(a.viewFormats, b.viewFormats);
    }
};

CachedTexture create_texture(const wgpu::Device& device, const wgpu::TextureDescriptor& descriptor) {
    auto texture = device.createTexture(descriptor);
    if (!texture) return {};
    auto view = texture.createView();
    return {std::move(texture), std::move(view)};
}
}  // namespace

struct TextureCache::Impl {
    struct Pool {
        std::vector<CachedTexture> images;
        std::size_t borrowed = 0;
        std::size_t previous_borrowed = 0;
    };

    explicit Impl(wgpu::Device device) : device(std::move(device)) {}

    wgpu::Device device;
    std::mutex mutex;
    // Copies descriptors only on insertion. Lookups borrow the caller's descriptor.
    std::unordered_map<wgpu::TextureDescriptor, Pool, TextureDescriptorHash, TextureDescriptorEqual> pools;
};

TextureCache::TextureCache(wgpu::Device device) : impl_(std::make_unique<Impl>(std::move(device))) {}
TextureCache::~TextureCache() = default;
TextureCache::TextureCache(TextureCache&&) noexcept = default;
TextureCache& TextureCache::operator=(TextureCache&&) noexcept = default;

CachedTexture TextureCache::get(const wgpu::TextureDescriptor& descriptor) const {
    if (descriptor.nextInChain.getNext()) return create_texture(impl_->device, descriptor);

    {
        std::lock_guard lock(impl_->mutex);
        if (const auto it = impl_->pools.find(descriptor); it != impl_->pools.end()) {
            auto& pool = it->second;
            if (pool.borrowed < pool.images.size()) return pool.images[pool.borrowed++];
        }
    }

    // Allocation can be expensive. Other nodes can borrow or allocate while it runs.
    auto image = create_texture(impl_->device, descriptor);
    if (!image.default_view) return image;
    std::lock_guard lock(impl_->mutex);
    auto& pool = impl_->pools.try_emplace(descriptor).first->second;
    pool.images.push_back(image);
    // Cleanup cannot run until the graph and systems join. A full borrowed
    // prefix can only grow while this allocation is in progress.
    ++pool.borrowed;
    return image;
}

bool TextureCache::is_empty() const {
    std::lock_guard lock(impl_->mutex);
    return impl_->pools.empty();
}

void TextureCache::end_frame() {
    // Called through exclusive resource access after Cleanup.
    for (auto it = impl_->pools.begin(); it != impl_->pools.end();) {
        auto& pool = it->second;
        // Borrows consume a prefix. Keep the union of this frame's and the
        // previous frame's prefixes; older entries have reached three cleanups.
        const auto keep = std::max(pool.borrowed, pool.previous_borrowed);
        if (keep == 0) {
            it = impl_->pools.erase(it);
            continue;
        }
        pool.images.resize(keep);
        pool.previous_borrowed = std::exchange(pool.borrowed, std::size_t{0});
        ++it;
    }
}
}  // namespace epix::render::render_resource

void epix::render::detail::TextureCachePlugin::attach(app::App& main) const {
    using render_resource::TextureCache;
    auto& target = main.sub_app_mut(Render);
    auto& world  = target.world_mut();
    world.insert_resource(TextureCache{world.resource<wgpu::Device>().clone()});
    target.add_systems(Render, ecs::into([](ecs::ResMut<TextureCache> cache) { cache->end_frame(); })
                                  .after(RenderSystems::Cleanup)
                                  .set_name("release cached textures"));
}
