#include <epix/render/texture_cache.hpp>

#include <algorithm>
#include <functional>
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
    // Copies descriptors only on insertion. Lookups borrow the caller's descriptor.
    std::unordered_map<wgpu::TextureDescriptor, Pool, TextureDescriptorHash, TextureDescriptorEqual> pools;
};

TextureCache::TextureCache(wgpu::Device device) : impl_(std::make_unique<Impl>(std::move(device))) {}
TextureCache::~TextureCache() = default;
TextureCache::TextureCache(TextureCache&&) noexcept = default;
TextureCache& TextureCache::operator=(TextureCache&&) noexcept = default;

CachedTexture TextureCache::get(const wgpu::TextureDescriptor& descriptor) {
    if (descriptor.nextInChain.getNext()) return create_texture(impl_->device, descriptor);

    const auto [it, inserted] = impl_->pools.try_emplace(descriptor);
    auto& pool = it->second;
    if (pool.borrowed == pool.images.size()) {
        auto image = create_texture(impl_->device, descriptor);
        if (!image.default_view) {
            if (inserted) impl_->pools.erase(it);
            return image;
        }
        pool.images.push_back(std::move(image));
    }
    return pool.images[pool.borrowed++];
}

bool TextureCache::is_empty() const noexcept { return impl_->pools.empty(); }

void TextureCache::end_frame() {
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
