# Light-probe view resources

Reference: Bevy 0.18 `bevy_pbr/src/light_probe/{mod,environment_map,
irradiance_volume}.rs` and `render/mesh_view_bindings.rs`.

`EnvironmentMapIds` retains both full image asset IDs. `LightProbeComponent<C>`
provides associated identities, lighting settings and a per-view record factory;
its concepts reject mismatched result types at the declaration boundary.
`RenderViewLightProbes<C>` keeps texture slots separate from ordered probe
records: shared textures reuse a binding, not a record. Affine rows and probe
flags preserve the existing 64-byte record and 1,056-byte view uniform layouts.

`upload_light_probes` writes the optional environment and irradiance records for
each extracted view, preserving the absent-environment defaults and aligned
dynamic offsets. Removing the components returns that view to its empty state.
Environment-map instance extraction is registered independently of gathering.

`prepare_mesh_view_bind_groups` resolves the view's actual prepared textures.
Array layouts receive eight entries in original texture-slot order; missing
images and padding receive dimensional fallbacks. The first loaded image chooses
the sampler. Scalar environment maps require both first-pair images or use the
cube fallback. Scalar irradiance follows the first ordered probe's texture index,
which need not be texture slot zero. Returned handles own their references.

## Approved intentional differences

The November 15, 2026 upstream-first review found no merged fix for these two
Bevy edge cases. The user explicitly approved both differences:

- Respect the eight-pair environment binding capacity. A view environment leaves
  seven additional distinct pairs among the first eight local candidates. Shared
  pairs can still supply eight probe records; exceeding capacity never emits an
  unbound texture index.
- If an irradiance image disappears after gathering, use the 3D fallback, not
  Bevy's cubemap fallback, for the 3D texture binding.

These are not Naga workarounds. The upstream evidence and decisions are recorded
in `documentation/tmp/pbr-probe-gather-2026-11-15.md`.

## Integration boundary

This resource path does not complete probe rendering. Production gathering,
clustered identities/index routing and the associated shader guards remain a
separate integration batch based on Bevy #22621. The populated shader-query
example and native-ingestion failures remain open. The existing plugin still
schedules rotation extraction and uniform preparation; adding view-resource types
does not claim that committed schedules already gather local probes.

The record tests cover identity, readiness, factories, transforms, capacity and
uniform copies. Graphics tests exercise scalar/array layouts, native sampled
textures, missing-image fallback and GPU upload/readback across storage/uniform
device profiles. Their WGSL sampling controls do not validate the blocked
production Slang clustered query. Modules and compute execution are excluded.
