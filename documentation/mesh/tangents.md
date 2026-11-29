# Mesh tangent generation

`Mesh::generate_tangents()` replaces `ATTRIBUTE_TANGENT` on success and returns
`std::expected<void, GenerateTangentsError>`. The consuming
`std::move(mesh).with_generated_tangents()` returns the mesh or the same error.

The mesh must be a triangle list with Float32x3 positions/normals and Float32x2
UV0. Indexed U16/U32 and unindexed geometry are supported. Incomplete trailing
faces are ignored. Unused positions retain zero XYZ and negative-zero W, as in
Bevy 0.18. Errors preserve native topology, attribute and extraction checks;
malformed referenced array elements throw rather than entering C with invalid
pointers. Existing tangents are unchanged when validation fails.

The implementation uses the original MikkTSpace C reference at immutable commit
3e895b49d05ea07e4c2133156cfa94369e19e409 through a private adapter. Bevy's pinned
bevy_mikktspace 0.17.0-dev is its default-compatible Rust reimplementation.
The adapter writes face-corner results in native order and flips handedness
afterwards. It does not add a new tangent-space convention or use compute.

The C reference uses signed face indices. Unrepresentable face counts throw
length_error before entry. Allocation failures throw bad_alloc; empty meshes
are successful, unlike the C function's zero-face false return. The retained
MikktspaceError alternative has a deleted constructor because the pinned Rust
generator's underlying error is uninhabited. MissingIndices is retained as a
native declared alternative but is never returned for unindexed meshes.

The dependency's original zlib notice is preserved in its unmodified source
archive. Its immutable URL and SHA256 are recorded in cmake/libs/mikktspace.cmake.
Disconnected CMake builds must prepopulate this dependency, like other fetched
libraries; verification populated it from the same hash-checked archive without
changing FETCHCONTENT_FULLY_DISCONNECTED or existing options.
