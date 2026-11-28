#include <array>
#include <epix/render/fallback_image.hpp>

namespace epix::render::texture {
namespace {
/** @brief The texture dimension an image of the given view dimension is
 * created with (wgpu TextureViewDimension::compatible_texture_dimension, used
 * by Bevy fallback_image.rs:90). */
wgpu::TextureDimension compatible_texture_dimension(wgpu::TextureViewDimension dimension) noexcept {
    switch (dimension) {
        case wgpu::TextureViewDimension::e1D:
            return wgpu::TextureDimension::e1D;
        case wgpu::TextureViewDimension::e3D:
            return wgpu::TextureDimension::e3D;
        default:
            return wgpu::TextureDimension::e2D;
    }
}

// All built-in fallback images use the default four-channel texture format.
GpuImage create_fallback_image(const ecs::World& world, wgpu::TextureViewDimension dimension, std::uint8_t value) {
    const auto device  = world.get_resource<wgpu::Device>();
    const auto queue   = world.get_resource<wgpu::Queue>();
    const auto sampler = world.get_resource<DefaultImageSampler>();
    if (!device || !queue || !sampler) return {};

    const bool cube =
        dimension == wgpu::TextureViewDimension::eCube || dimension == wgpu::TextureViewDimension::eCubeArray;
    const wgpu::Extent3D size{1, 1, cube ? 6u : 1u};
    const auto texture_dimension = compatible_texture_dimension(dimension);
    const auto format            = image::epix_default<wgpu::TextureFormat>();
    auto usage = wgpu::TextureUsage::eTextureBinding | wgpu::TextureUsage::eCopyDst | wgpu::TextureUsage::eCopySrc;
    if (texture_dimension == wgpu::TextureDimension::e2D) usage = usage | wgpu::TextureUsage::eRenderAttachment;

    auto texture = device->get().createTexture(wgpu::TextureDescriptor{}
                                                   .setSize(size)
                                                   .setFormat(format)
                                                   .setUsage(usage)
                                                   .setDimension(texture_dimension)
                                                   .setSampleCount(1)
                                                   .setMipLevelCount(1)
                                                   .setLabel("fallback_image"));
    if (!texture) return {};
    auto view = texture.createView(
        wgpu::TextureViewDescriptor{}.setDimension(dimension).setArrayLayerCount(size.depthOrArrayLayers));
    if (!view) return {};

    const std::array pixel{value, value, value, value};
    const auto layout =
        wgpu::TexelCopyBufferLayout{}.setBytesPerRow(static_cast<std::uint32_t>(pixel.size())).setRowsPerImage(1);
    for (std::uint32_t layer = 0; layer < size.depthOrArrayLayers; ++layer) {
        const auto dest = wgpu::TexelCopyTextureInfo{}.setTexture(texture).setOrigin({0, 0, layer});
        queue->get().writeTexture(dest, pixel.data(), pixel.size(), layout, wgpu::Extent3D{1, 1, 1});
    }
    return GpuImage{.texture        = std::move(texture),
                    .texture_view   = std::move(view),
                    .texture_format = format,
                    .sampler        = sampler->get().sampler,
                    .size           = size,
                    .had_data       = true};
}
}  // namespace

FallbackImage FallbackImage::from_world(ecs::World& world) {
    using enum wgpu::TextureViewDimension;
    return FallbackImage{
        .d1         = create_fallback_image(world, e1D, 255),
        .d2         = create_fallback_image(world, e2D, 255),
        .d2_array   = create_fallback_image(world, e2DArray, 255),
        .cube       = create_fallback_image(world, eCube, 255),
        .cube_array = create_fallback_image(world, eCubeArray, 255),
        .d3         = create_fallback_image(world, e3D, 255),
    };
}

FallbackImageZero FallbackImageZero::from_world(ecs::World& world) {
    return FallbackImageZero{create_fallback_image(world, wgpu::TextureViewDimension::e2D, 0)};
}

FallbackImageCubemap FallbackImageCubemap::from_world(ecs::World& world) {
    return FallbackImageCubemap{create_fallback_image(world, wgpu::TextureViewDimension::eCube, 255)};
}

}  // namespace epix::render::texture
