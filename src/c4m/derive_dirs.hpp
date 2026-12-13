// Internal: the one directory derivation the filters and Merge share.

#pragma once

#include "c4/c4m.hpp"

#include <cstdint>
#include <utility>
#include <vector>

namespace c4m {
namespace detail {

// deriveDirs gives each directory in dirs (an index into entries, which are
// in tree order, with the C4 ID its line stated) the size and C4 ID derived
// from what entries hold under it: its C4 ID is that of its one-level
// listing, and its size is its children's sizes plus their canonical lines
// (null if a child's size is null). A directory whose derived C4 ID equals
// its stated one is unchanged and keeps its stated time, a null one
// included; any other takes now. No time is derived from contents. It is
// the Go reference's deriveDirs.
void deriveDirs(std::vector<Entry> &entries,
                const std::vector<std::pair<size_t, c4::ID>> &dirs,
                int64_t now);

} // namespace detail
} // namespace c4m
