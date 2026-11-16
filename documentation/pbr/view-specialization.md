# Mesh view specialization

Reference: Bevy 0.18 `bevy_pbr/src/render/mesh.rs:309-446` and the
`tonemapping_pipeline_key` mapping in `material.rs`.

`check_views_need_specialization` records every extracted view with an MSAA
component. Projection is optional: absence and custom projections both contribute
zero projection bits. Perspective and orthographic retain their distinct fields.
The standalone `MeshViewKeyInputs` helper keeps its perspective default for callers;
the production system explicitly selects the absent/custom case.

Only non-HDR views receive in-shader tonemapping and debanding flags. An optional
tonemapping component contributes both its presence flag and its selected method,
including `None`; no component contributes neither. Dithering is independent of
tonemapping presence. Neither requires a Camera3d component. Camera3d gates only
the transmission-quality input.

Typed environment-map and irradiance-volume component presence contributes the
corresponding key bits. Replacing probe data without changing presence does not
change the key. Each retained view/subview has its own cache and specialization
tick; an equal key preserves its existing tick, including when a projection changes
between absent and custom.

The extended-material example checks its real render-world view cache without
changing its six panels, shaders or camera. This diagnostic does not demonstrate
all tonemapping algorithms or populated clustered probe shading. SSAO, production
probe gathering/cluster routing and known native shader-ingestion failures remain
separate audit work. No new compute path or uniform-record layout is introduced.
