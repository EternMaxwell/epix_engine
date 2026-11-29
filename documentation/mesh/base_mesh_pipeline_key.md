# Base mesh pipeline key

`BaseMeshPipelineKey` exposes Bevy's flag operations and its 64-bit storage.
`MORPH_TARGETS` is the only named flag. The primitive-topology field and any
downstream key bits are retained by `from_bits_retain`, but are unknown to the
flag set: `all()` means only `MORPH_TARGETS`, not every possible pipeline bit.

`from_bits` rejects unknown bits, while `from_bits_truncate`, `truncate`,
`complement` and `operator~` remove them. Intersection, union, difference,
symmetric difference and their assignment/mutation forms preserve bits according
to their integer operations. In particular, `a - b` is **not** generally
equivalent to `a & ~b`, because complement truncates unknown bits. The union
method is spelled `union_` because `union` is a C++ keyword; Rust's `!` bitwise
operator maps to C++ `~` rather than logical negation.

`FLAGS`, `from_name`, `all_named`, `known_bits`, `unknown_bits`,
`contains_unknown_bits`, `clear` and the other predicates/mutators expose the
corresponding native flag metadata and operations. Names match exactly;
`from_name` does not parse hexadecimal values or compound expressions.

`iter_names()` yields named entries and exposes unmatched `remaining()` bits.
`iter()` yields those named values first, then all unmatched bits as one value,
so collecting with `from_iter` preserves unknown topology/downstream bits.
`iter_defined_names()` yields the declared names; `iter_equal_names()` yields
names with exactly the source value, not merely flags contained in it.

The returned cursors are allocation-free, consuming input ranges with a `next()`
method. Range iteration consumes the same cursor state; the cursor must remain
alive while its range iterator is used. Range-for over a key itself owns a key
snapshot in its iterator. `extend` and `from_iter` accept declaration-constrained
single-pass ranges of keys and propagate user-range exceptions. Earlier writes
to an extended key remain if iteration throws, matching native panic unwinding.

No key fields, bit positions or topology encoding change. The C API's primitive
topology enum numbers differ from Rust wgpu's, so cross-language topology tests
compare named roundtrip behavior rather than assuming identical raw enum bits.
The primitive-builders example checks these contracts without changing its scene.
