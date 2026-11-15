# Render layers

`epix::camera::RenderLayers` controls which layers a camera, renderable or light
belongs to. Two masks intersect when they share at least one layer. The default
mask contains layer 0; an entity without the component also uses layer 0.

Both Bevy and Epix support indices above 63 through `with(...)` and
`from_layers(...)`; these operations grow the mask dynamically. Epix also
allows high indices in `layer(...)`, unlike Bevy 0.18's const constructor,
which is limited to its inline 64-bit block.

```cpp
const auto empty = epix::camera::RenderLayers::none();
const auto copy = empty;
const auto layer0 = epix::camera::RenderLayers::layer(0);

empty.intersects(empty);   // false, including an alias of the same object
empty.intersects(copy);    // false
empty.intersects(layer0);  // false
layer0.intersects(layer0); // true
```

Removing the last layer produces an empty mask with the same behavior.
`RenderLayers::all()` and `all_except(...)` are Epix complement-mask extensions;
they do not make an empty mask intersect anything.

## Intentional Bevy 0.18 difference

Audit ID: `R-CAMERA-RENDERLAYERS-SELF-1`. Decision approved November 14, 2026.

Bevy 0.18.0's `bevy_camera/src/visibility/render_layers.rs::intersects` returns
true immediately when the masks have the same backing-storage address. This
optimizes shared default masks, but also makes an empty mask intersect itself
while not intersecting an identical copy. Its own documentation instead says
that an empty mask does not match any mask, even another empty one.

Epix intentionally follows those documented set semantics. Object identity does
not change the answer, so replacing a reference with an identical copy cannot
change filtering. In particular, a camera and renderable on the same entity do
not bypass the layer check when their shared component is empty. Separate
camera/renderable components and nonempty self-intersections are unaffected.

This is not an exact match for code or tests that depend on Bevy's empty-self
shortcut. Do not add a pointer-identity success path without preserving the
empty-mask rule. The camera parity tests cover aliases, copies, final-layer
removal, complement masks, nonempty controls and the actual visibility system.

Run `examples_header_render_render_layers_empty` for a green control square on
black: the magenta mesh on the empty-mask camera entity stays invisible.
`--nonempty-control` enables layer 0 on that entity and reveals the magenta
rectangle, proving that the hidden mesh has a working rendering path. Both
modes also check the shared mask and final visibility lists after culling.
