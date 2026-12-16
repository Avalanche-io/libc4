// SPDX-License-Identifier: Apache-2.0
// Internal: the one c4m entry-line parser, shared by Manifest::Parse and
// DecodePatchChain so both read every line by the same rules.

#pragma once

#include "c4/c4m.hpp"

#include <istream>
#include <string>

namespace c4m::detail {

// Read one line (without its LF) and count it in line_num. A line holding a
// CR (0x0D) throws std::runtime_error naming line_num: c4m requires LF-only
// line endings, as core's decoder requires them. The one line reader, used
// by Manifest::Parse and DecodePatchChain.
bool readLine(std::istream &in, std::string &line, int &line_num);

// True if s has the shape of a bare C4 ID line: 90 bytes starting "c4".
// Such a line is then read with c4::ID::Parse, which refuses it, naming the
// fault, if it is not a C4 ID.
bool isBareC4ID(const std::string &s);

// True if s is an inline ID list: two or more C4 IDs run together, each
// one that c4::ID::Parse accepts. Through 1.0.27 Parse matched each with a
// pattern that let a value of 2^512 or more through, and DecodePatchChain
// checked only that each began "c4". The one definition, used by both.
bool isInlineIDList(const std::string &s);

// Parse one entry from a full (indentation-included) line. indent_width is
// detected from the first indented line and updated in place. A line that
// does not parse throws std::runtime_error naming line_num.
Entry parseEntryFromLine(const std::string &line, int &indent_width, int line_num);

// True if name is a path, not a bare entry name. Only "/" separates paths
// in c4m, and a name may end in "/" only as a directory's marker: a name
// holding any other "/", and ".", "..", "./", "../", "/" and "", are path
// components (SPECIFICATION.md "Invalid names"; the shared name-rule
// vector). A backslash is a literal name character, never a separator.
// Go: c4m.isPathName. The one definition, used by the parser, the encoder
// and Manifest.
bool isPathName(const std::string &name);

} // namespace c4m::detail
