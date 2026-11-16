# Clustered decal extraction

Include `<epix/pbr/clustered_decal_extract.hpp>` for Bevy 0.18's decal extraction
and cluster-index systems. This header includes the independent
[record/upload resource](clustered-decal-resources.md).

`extract_decals` reads the main-world snapshot through `app::Extract`. Each frame
it clears the private record and image tables, then gathers visible clustered
decals, spot-light textures, point-light textures and directional-light textures
in that order. Every record uses the mapped render entity, the affine inverse of
the global transform, and first-seen image IDs. Images need not be uploaded yet.
All four query families require `RenderEntity`, `GlobalTransform` and
`ViewVisibility`. Within a family the order is ECS iteration order, not an entity
sorting guarantee. A repeated entity retains its last appended record index.

Decal tags are copied unchanged. Spot-light textures use tag zero; point-light
textures use the `CubemapLayout` value; directional-light textures use one when
tiled, zero otherwise. This is native record encoding, not a new lighting model.

`extract_clustered_decal` separately copies the complete component to its render
entity using deferred batch insertion. Visibility and transform availability do
not filter that copy. Render mappings must already exist; the eventual plugin
must install `SyncComponentPlugin<ClusteredDecal>`. This system does not itself
remove old render components or despawn mappings.

`prepare_decals` publishes extracted indices only for render entities carrying
`ClusteredDecal`, without changing existing light entries. It must run after
`prepare_lights` has reset/populated `GlobalClusterableObjectMeta::entity_to_index`.
It does not clear stale indices independently. `upload_decals` runs after
extraction to upload the records, or one default placeholder for an empty scene.

Permanent tests exercise separate main/render worlds, all texture families,
visibility/removal, image-table reset, component copying and the actual
assignment → cluster extraction → index preparation → view-buffer consumer.
Graphics-backed upload tests check CPU records after native upload; the separate
record tests read uploaded fields in graphics draws. Neither claims projected
decal rendering. The extended-material example checks extraction and removal
without changing its six-panel scene.

`prepare_lights` optionally reads `RenderClusteredDecals`. It writes point,
spot and directional GPU `decal_index` fields using each light's render entity,
not its main-world identity or its sorted light-buffer position. Missing resources,
missing entries and indices not representable as `u32` use `NO_CLUSTERED_DECAL`.
Directional layer filtering and per-view caps do not change that lookup identity.
The record extraction must precede light preparation; the optional resource does
not itself install extraction or enable the production clustered-decal feature.
Permanent tests read the uploaded storage/uniform clusterable records and each
view's directional-light uniform, including changes and removal between frames.

View preparation resolves and binds the uploaded decal buffer, texture array
and sampler; see [binding behavior](clustered-decal-resources.md). The production
feature remains disabled. Automatic extraction/upload/plugin scheduling,
complete umbrella/module publication and projected shading remain open.
The explicit test settings do not enable clustered decals on production devices
or bypass native compiler limitations.
