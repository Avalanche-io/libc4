// Internal: what the filters and Merge share, the one directory derivation
// and the test for a directory given as one line.

#pragma once

#include "c4/c4m.hpp"

#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace c4m {
namespace detail {

// carriedByRef reports whether e, an element of entries (which are in tree
// order), is a directory carried by reference: a C4 ID other than the empty
// listing's, and nothing listed under it. What it holds is in the listing
// that C4 ID names, not in entries. A directory with a null C4 ID is not one.
bool carriedByRef(const std::vector<Entry> &entries, const Entry &e);

// deriveDirs gives each directory in dirs (an index into entries, which are
// in tree order, with the C4 ID its line stated) the size and C4 ID derived
// from what entries hold under it: its C4 ID is that of its one-level
// listing, and its size is its children's sizes plus their canonical lines
// (null if a child's size is null). A directory whose derived C4 ID equals
// its stated one is unchanged and keeps its stated time, a null one
// included; any other takes changedTime(i), i its index into entries, asked
// once the directory has its derived C4 ID. No time is derived from
// contents. It is the Go reference's deriveDirs.
void deriveDirs(std::vector<Entry> &entries,
                const std::vector<std::pair<size_t, c4::ID>> &dirs,
                const std::function<int64_t(size_t)> &changedTime);

} // namespace detail
} // namespace c4m
