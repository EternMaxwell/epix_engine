# Vertex-buffer layout helpers

`VertexBufferLayout::from_vertex_formats(step_mode, formats)` accepts an input
range of `wgpu::VertexFormat` values. Declaration-level constraints reject
unrelated element types. Arrays, borrowed containers, lazy views and single-pass
ranges retain iteration order; the range is traversed once.

Shader locations start at zero. Attribute offsets and the final stride are
successive sums of the format sizes, with no implicit padding or GPU validation.
An empty range yields an empty, zero-stride layout with the requested step mode.
The implementation reuses the existing mesh format-size table through a private
append function, so including the standalone layout header does not require the
full Mesh header. `VertexBufferLayout` remains an aggregate with unchanged data
members and binary layout.

`std::move(layout).offset_locations_by(n)` consumes the layout and adds `n` to
each shader location. It preserves formats, byte offsets, stride and step mode,
and transfers the attribute allocation rather than copying it. Offset zero and
empty layouts are supported. As with optimized native unsigned arithmetic,
locations use 32-bit addition; this helper does not impose device limits or make
an otherwise invalid layout valid.

`INDEX_BUFFER_ASSET_INDEX` and `VERTEX_ATTRIBUTE_BUFFER_ID` expose Bevy's legacy
64-bit constants, respectively zero and ten. They are identifiers, not new GPU
resources or an alternative to the mesh allocator.

The current generated C API exposes 41 vertex formats. The four Float64 variants
available in Rust wgpu 27 have no counterpart in the pinned `webgpu.h`/`wgpu.h`;
the wrapper does not invent values for them. Reference checks cover the shared
formats and separately confirm the native-only Float64 behavior. This is a
current C API capability boundary, not a Naga shader workaround.

The `primitive_builders` example checks its real rectangle layout against the
dense helper and checks shifted locations/constants. It leaves all geometry,
colours, materials, transforms and rendering pipeline selection unchanged.
