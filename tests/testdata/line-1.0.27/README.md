# The 1.0.x line's rows for master's sequence vectors

`c4m_sequence_vector_bytes_test.cpp` reads the "## Round trip" tables of the
sequence vectors copied from c4 master b82ec07. One row states a rule that
is not on this line, and is checked here against what the Go library on
core's `release/1.0.27` (9236ab1) does.

| Vector file                                         | Master's row | On this line | Why                                                                                                   |
| --------------------------------------------------- | ------------ | ------------ | ----------------------------------------------------------------------------------------------------- |
| `sequence-null-size-vector/frames-zero-spelled.c4m` | `frames.c4m` | itself       | on 1.0.x a `0` beside a non-empty C4 ID is a known 0; reading it as null (c4 #68) is not on this line |

Corrected 2026-12-16, for suite 1.0.28. Two more rows were replaced here
until then: `range-data-vector/add.c4m` and `remove.c4m`, each a fragment
(its first line names a base), with partners in
`line-1.0.27/range-data-vector/` that core's 1.0.27 library wrote:
`Marshal(Unmarshal(file))`, which dropped the base line. The maintainer
ruled on 2026-12-16 that a c4m with a base is a message fragment, never a
whole tree, so libc4's encoder now writes the base line first, and master's
"itself" holds for both. The two partner files were removed with the
override.

On core 9236ab1 every other row of the three tables holds as master states
it, including the two chains (`add-chain.c4m` to `folded.c4m`,
`remove-chain.c4m` to `no-plate.c4m`), measured 2026-11-16.

The test decodes every file with `Manifest::Parse`, which resolves a chain
as core release/1.0.27's decoder does. Until that change, Parse concatenated a
chain's sections, and the test resolved chains through `DecodePatchChain` and
`ResolvePatchChain` instead.
