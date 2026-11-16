# Clustered decal records

Include `<epix/pbr/clustered_decal_resources.hpp>` for `RenderClusteredDecals`,
`DecalsBuffer` and the `upload_decals` ECS system. These follow Bevy 0.18's
record-management methods and upload logic in `bevy_pbr/src/decal/clustered.rs`.

`insert_decal(entity, images, local_from_world, tag)` appends a 96-byte record.
Its four optional image IDs are in base-colour, normal, metallic-roughness and
emissive order. Present IDs share one scene-wide, first-seen index table;
missing slots contain -1. All padding words are initialized to zero.
`get(entity)` returns an optional record index, using the entity's full identity.
Inserting the same entity again appends a record and updates that lookup; it does
not overwrite the earlier record. Storage remains private.

`DecalsBuffer` forwards the existing raw-buffer operations and initially has no
GPU allocation. Install the resources and run `upload_decals` with a real device
and queue to replace its CPU/uploaded records. An empty resource uploads one
default record: identity matrix, zero indices and zero tag/padding, matching
Bevy. That placeholder is not a logical decal and has no entity lookup.

The extended-material example exercises this record/upload contract without
changing its six-panel scene. The permanent graphics test reads every matrix,
index, tag and padding field through a read-only storage binding on D3D12 and
Vulkan. It is diagnostic graphics, not decal projection.

This header is an independent resource foundation. For explicit per-frame
extraction/clearing, light-texture extraction and cluster-index publication, see
[clustered decal extraction](clustered-decal-extraction.md). PBR initializes the
record and buffer resources required by view preparation, even when the optional
decal rendering feature is disabled. Feature-capable view layouts bind the whole
uploaded buffer at 5, the native texture array at 6 and its shared sampler at 7.
The internal resolver preserves scene image order, substitutes a 2D fallback
for each missing image and selects the first loaded image's sampler, or the 2D
fallback sampler when no image is ready. All decal images share that sampler.
It reads the actual device's partially-bound-array feature: without it, views
are padded to eight; with it, nonempty lists stay short and an empty list binds
one fallback. An unallocated decal buffer produces no entries, so upload must
precede view preparation. Native descriptor-array extensions carry the textures.

Clustered-decal plugin scheduling, complete module/umbrella publication and actual
projected-decal/StandardMaterial shader consumers remain separate audit work.
The resource does not enforce a texture-binding capacity; insertion preserves
the native method's behavior rather than silently adding a new cap.
