# folder-time-vector

A folder's time is its own modification time, never derived from its
contents, so a null folder time stays null (the maintainer, 2026-11-24;
c4 core #226, release/1.0.27).

`tree.c4m` is what c4 core's `c4 id` (release/1.0.27 5faffe6) writes for
this tree, scanned, not written by hand:

- `a` ("top\n"), `sub/b` ("in sub\n"), `sub/deep/c` ("deep\n"), every file
  dated 2021-03-04T05:06:00Z, mode 0644;
- `sub/` and `sub/deep/` dated inside the epoch second, so their times are
  null (`-`), over children with stated times.

`root-id.txt` is core's description ID of `tree.c4m` (`c4m.ComputeC4ID`).

Every implementation MUST:

- keep `sub/` and `sub/deep/` null when it canonicalizes or computes the C4
  ID: no folder time is filled from its children's;
- compute the description ID in `root-id.txt`;
- scanning the same tree (folders dated in the epoch second), record both
  folder times as null and arrive at the same ID.

Through 1.0.26 core and every port filled a null folder time with the
newest time among its descendants, which gives another C4 ID.
