# Tilemap data images

`make_chunk_tile_data_image` matches the Image literal in Bevy 0.18's
`bevy_sprite_render/src/tilemap_chunk/tilemap_chunk_material.rs`.

It copies the packed records into a present CPU payload, independently of the
declared dimensions. Empty, short and excess payloads are retained; declaring
large dimensions does not allocate their texels. This construction does not
introduce the general Image payload constructor's debug-only length validation.
It does not make an inconsistent image valid for GPU upload.

The descriptor is 2D RGBA16Uint with one mip/sample and exactly TextureBinding
and CopyDst usages, no CopySrc. Data order is LayerMajor, sampling is nearest,
both worlds retain the asset, and copy-on-resize and view overrides are disabled.
The insertion hook and subsequent tile updates preserve this descriptor.

The tilemap example checks its live CPU image metadata without changing its
tiles, animation, scene or device profile. The module variant mirrors that
diagnostic but is not built while modules remain compiler-blocked.

Separate arithmetic review: row-major lookup widens its operands before
multiplication/addition in both pinned Bevy and Epix. The earlier tracker claim
that this lookup wraps at 32 bits was incorrect. The chunk-count overflow lead
is independent and remains open; this repair does not change its arithmetic.
