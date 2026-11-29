
#include <spdlog/spdlog.h>

#include <epix/render/fallback_image.hpp>
#include <epix/render/image.hpp>
#include <epix/render/manual_texture_view.hpp>

#include "texture_upload.hpp"

namespace epix::render {

void TexturePlugin::attach(app::App& app) {
    // Bevy texture::TexturePlugin owns image render-asset extraction and the
    // manually managed texture-view resource.
    app.add_plugins(RenderAssetPlugin<texture::GpuImage>{});
    app.world_mut().init_resource<texture::ManualTextureViews>();
    app.add_plugins(ExtractResourcePlugin<texture::ManualTextureViews>{});

    // Bevy TexturePlugin::finish obtains this configuration from the separate
    // bevy_image::ImagePlugin.  Keep that ownership boundary: RenderPlugin
    // must not silently install ImagePlugin.
    const auto image_plugin = app.get_plugin<image::ImagePlugin>();
    if (!image_plugin) {
        throw std::runtime_error(
            "render::TexturePlugin requires image::ImagePlugin to be added before render::RenderPlugin");
    }
    const image::ImageSamplerDescriptor default_sampler_descriptor = image_plugin->get().default_sampler;

    app.sub_app_mut(Render).then([default_sampler_descriptor](app::App& render_app) {
        auto& world = render_app.world_mut();
        world.init_resource<render_resource::TextureCache>();
        render_app.add_systems(Render, into(render_resource::update_texture_cache_system)
                                           .in_set(RenderSystems::Cleanup)
                                           .set_name("update texture cache"));

        const wgpu::Device device = world.resource<wgpu::Device>().clone();
        // Bevy TexturePlugin::finish creates the sampler and fallback images
        // after render resources are available. Epix initializes them during
        // attachment because RenderPlugin creates its device synchronously
        // before child plugins are attached.
        auto sampler_descriptor = default_sampler_descriptor.as_wgpu();
        sampler_descriptor.setLabel("DefaultImageSampler");
        wgpu::Sampler sampler = device.createSampler(sampler_descriptor);
        world.insert_resource(DefaultImageSampler{.sampler = std::move(sampler)});
        auto fallback = texture::FallbackImage::from_world(world);
        world.insert_resource(std::move(fallback));
        auto fallback_zero = texture::FallbackImageZero::from_world(world);
        world.insert_resource(std::move(fallback_zero));
        auto fallback_cubemap = texture::FallbackImageCubemap::from_world(world);
        world.insert_resource(std::move(fallback_cubemap));
        world.init_resource<texture::FallbackImageFormatMsaaCache>();
    });
}

std::expected<texture::GpuImage, PrepareAssetError<image::Image>> RenderAsset<texture::GpuImage>::prepare_asset(
    image::Image&& asset, assets::AssetId<image::Image> id, Param param, const texture::GpuImage* previous) {
    (void)id;
    auto& [device, queue, default_sampler] = param;
    spdlog::trace("[render.image] Processing image to GPU: {}x{}x{} format={}.", asset.width(), asset.height(),
                  asset.depth_or_layers(), static_cast<int>(asset.texture_format()));
    // The image owns its texture descriptor (Bevy `Image::texture_descriptor`), so
    // preparation consumes the declared descriptor instead of reconstructing the
    // dimension and format from image intrinsics.
    wgpu::TextureDescriptor desc = asset.texture_descriptor;

    if (desc.format == wgpu::TextureFormat::eUndefined) {
        return std::unexpected(GpuAssetCreationError::CreateTexture);
    }

    // Bevy delegates initialized images to wgpu's utility, which adds CopyDst
    // to its local descriptor without changing the source Image's usage.
    if (asset.has_data()) desc.usage = desc.usage | wgpu::TextureUsage::eCopyDst;

    texture::GpuImage gpu_image;
    gpu_image.texture = device->createTexture(desc);
    if (!gpu_image.texture) {
        return std::unexpected(GpuAssetCreationError::CreateTexture);
    }
    // Bevy takes the view format from the image's own view descriptor
    // (gpu_image.rs:130) and the mip count from the texture descriptor (:133).
    gpu_image.texture_format = desc.format;
    if (asset.texture_view_descriptor && asset.texture_view_descriptor->format != wgpu::TextureFormat::eUndefined) {
        gpu_image.texture_view_format = asset.texture_view_descriptor->format;
    }
    gpu_image.size            = wgpu::Extent3D{asset.width(), asset.height(), asset.depth_or_layers()};
    gpu_image.mip_level_count = desc.mipLevelCount;

    gpu_image.had_data = asset.has_data();

    // Bevy copy_on_resize (gpu_image.rs:80-108): when the upload has no data
    // and resizing should preserve content, copy min(old, new) extents from the
    // previous GPU image; with no previous image Bevy warns instead.
    if (!asset.has_data() && asset.copy_on_resize()) {
        if (previous && previous->texture) {
            const wgpu::Extent3D copy_size{std::min(asset.width(), previous->size.width),
                                           std::min(asset.height(), previous->size.height),
                                           std::min(asset.depth_or_layers(), previous->size.depthOrArrayLayers)};
            wgpu::CommandEncoder encoder = device->createCommandEncoder();
            wgpu::TexelCopyTextureInfo source;
            source.setTexture(previous->texture).setMipLevel(0).setOrigin(wgpu::Origin3D{0, 0, 0});
            wgpu::TexelCopyTextureInfo destination;
            destination.setTexture(gpu_image.texture).setMipLevel(0).setOrigin(wgpu::Origin3D{0, 0, 0});
            encoder.copyTextureToTexture(source, destination, copy_size);
            queue->submit(encoder.finish());
        } else {
            spdlog::warn("No previous asset to copy from for image: {}x{}x{}", asset.width(), asset.height(),
                         asset.depth_or_layers());
        }
    }

    // Use the utility's block-aware physical extents and tightly packed rows.
    // Each source slice is checked before passing its pointer across the C API.
    if (asset.has_data()) {
        detail::for_each_texture_upload(desc, asset.data_order == image::TextureDataOrder::MipMajor, asset.raw_view(),
                                        [&](const detail::TextureUpload& upload) {
                                            queue->writeTexture(wgpu::TexelCopyTextureInfo{}
                                                                    .setTexture(gpu_image.texture)
                                                                    .setMipLevel(upload.mip)
                                                                    .setOrigin({0, 0, upload.layer})
                                                                    .setAspect(wgpu::TextureAspect::eAll),
                                                                upload.data.data(), upload.data.size(), upload.layout,
                                                                upload.extent);
                                        });
    }

    // Bevy creates the view and sampler after uploading or copying old contents.
    gpu_image.texture_view =
        gpu_image.texture.createView(asset.texture_view_descriptor.value_or(wgpu::TextureViewDescriptor{}));
    if (!gpu_image.texture_view) {
        return std::unexpected(GpuAssetCreationError::CreateTextureView);
    }
    if (const auto* sampler_descriptor = asset.sampler().descriptor()) {
        gpu_image.sampler = device->createSampler(sampler_descriptor->as_wgpu());
        if (!gpu_image.sampler) {
            return std::unexpected(GpuAssetCreationError::CreateSampler);
        }
    } else {
        gpu_image.sampler = default_sampler->sampler;
    }

    return gpu_image;
}

epix::assets::RenderAssetUsages RenderAsset<texture::GpuImage>::asset_usage(const image::Image& asset) noexcept {
    return static_cast<assets::RenderAssetUsages>(asset.usage());
}

}  // namespace epix::render
