# Forward decal material contract

Include `<epix/pbr/forward_decal_material.hpp>` for the material-only portion of
Bevy 0.18's forward decals:

- `ForwardDecalMaterial<Base>` is `ExtendedMaterial<Base, ForwardDecalMaterialExt>`.
  `Base` must satisfy `MaterialImpl`; it still supplies the shader hooks.
- The extension defaults `depth_fade_factor` to 8 meters. Its shader conversion
  uses `1 / max(factor, 0.001)`, including Rust's non-NaN maximum semantics.
- `ForwardDecalMaterialExtUniform` encodes one float at binding 200. The extension
  owns a non-dynamic uniform buffer and does not opt into bindless arrays.
- Alpha mode is Blend, shadows are disabled, and prepass participation is inherited.
  Specialization requires depth state, changes its comparison to Always, appends
  FORWARD_DECAL to vertex/optional-fragment definitions, and prefixes a label.
  It does not disable depth writes or choose a new shader.

The native derive retains image, fallback-image and storage-buffer system
parameters even though this uniform conversion only reads its scalar.
Changing fade does not create a distinct specialization key.

Epix's existing descriptor represents an absent label as an empty string;it
cannot distinguish native None from Some(""). Empty labels remain empty here.
This is the descriptor's existing representation limit, not a new label API.

This header does not install ForwardDecalPlugin, create its quad, add the
ForwardDecal component, or implement projected-decal rendering. Those are
separately required integration work, including DepthPrepass on the camera and
shader projection support. The modified ExtendedMaterial example only checks
these material contracts without changing its six-panel scene. Its ordinary
materials are not presented as projected decals. Module/umbrella publication
will accompany the coherent full integration; the current entry point is the
standalone header, as for the generic ExtendedMaterial foundation.
