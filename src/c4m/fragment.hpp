// SPDX-License-Identifier: Apache-2.0
// Internal: the one guard for a fragment, a c4m whose first line names a
// base (a patch over that base, which describes no tree by itself). Every
// public function that reads a manifest's entries as a tree calls it first.

#pragma once

#include "c4/c4m.hpp"

namespace c4m::detail {

// Throws std::runtime_error, naming the base, when m names one. what names
// the function, for the message.
void requireWhole(const Manifest &m, const char *what);

} // namespace c4m::detail
