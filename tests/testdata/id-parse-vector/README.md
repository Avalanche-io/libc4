# The shared C4 ID parse vector

The conformance fixture for parsing C4 ID text, shared by every
implementation in the suite (1.0.28). By the maintainer's ruling of
2026-12-16, a parser is strict: "a strict parser that will reject anything
that isn't a 64-bit encoded number with the required c4 prefix and padding.
Anything else is not a C4 ID." A C4 ID is exactly 90 bytes, `c4` then 88
base-58 digits (left-padded with `1`), naming a number below 2^512.

## Files

| File        | What it is                                                                          |
| ----------- | ----------------------------------------------------------------------------------- |
| `cases.tsv` | 117 cases (43 accepted, 74 refused), copied byte for byte from the generator's output |
| `gen.py`    | the generator: `python3 gen.py cases.tsv` writes `cases.tsv` exactly, on every run  |

`cases.tsv` was made by `gen.py` in the release lead's audit
(`lead-1027/AUDIT/runs/id-parse-vector/`, commit d94b823); both files here
are that commit's, byte for byte (SHA-256 of `cases.tsv`:
`fb6785104a60d1e860ca5e9945c662fa945dac3bdf4036dd0f5b0cb84c08517a`), and
running `gen.py` gives the same `cases.tsv`. Never edit it by hand.

## Format

Lines starting `#` are comments. Every other line is one case:
`<input as hex>` TAB `<expected>`, where `<expected>` is one of

| Expected               | Meaning                                                            |
| ---------------------- | ------------------------------------------------------------------ |
| `ok <128 hex digits>`  | the input parses to that 64-byte digest                            |
| `refuse length`        | the input is not 90 bytes long                                     |
| `refuse prefix`        | its first two bytes are not exactly `c4`                           |
| `refuse character <N>` | byte N (0-based) is outside the base-58 alphabet; the first is named |
| `refuse range`         | 88 valid digits naming a number of 2^512 or more                   |

The checks are made in that order: length, prefix, first bad character,
range. A parser that refuses names that kind.

## In libc4

`tests/c4_id_parse_vector_test.cpp` runs every case through `c4::ID::Parse`
and `c4_id_parse`. An accepted case must give the digest; a refused one must
throw `std::invalid_argument` whose message names the kind (`C4 ID length:`,
`C4 ID prefix:`, `C4 ID character N:`, `C4 ID range:`), and `c4_id_parse`
must return `C4_ERR_INVALID_ID`.
