// SPDX-License-Identifier: Apache-2.0
// A folder's time is its own: a null folder time stays null. The files
// under testdata/folder-time-vector/ are what c4 core's `c4 id` writes
// (release/1.0.27) for a tree whose folders are dated inside the epoch
// second over dated files, with core's description ID; see its README.md.
// Through 1.0.26 libc4 filled a null folder time with the newest time among
// its children, so ComputeC4ID gave another ID than core's.

#include "c4/c4m.hpp"
#include "c4/c4.hpp"

#include <catch2/catch_test_macros.hpp>

#include <fstream>
#include <sstream>
#include <string>

#ifndef C4M_FOLDER_TIME_VECTOR_DIR
#error "C4M_FOLDER_TIME_VECTOR_DIR must be defined by the build"
#endif

static std::string readVector(const std::string &name) {
    std::ifstream f(std::string(C4M_FOLDER_TIME_VECTOR_DIR) + "/" + name, std::ios::binary);
    REQUIRE(f.good());
    std::stringstream s;
    s << f.rdbuf();
    return s.str();
}

static std::string trimmed(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}

TEST_CASE("folder-time vector: ComputeC4ID is core's", "[c4m][folder-time]") {
    auto m = c4m::Manifest::Parse(readVector("tree.c4m"));
    CHECK(m.ComputeC4ID().String() == trimmed(readVector("root-id.txt")));
}

TEST_CASE("folder-time vector: Canonicalize keeps every null folder time null", "[c4m][folder-time]") {
    auto m = c4m::Manifest::Parse(readVector("tree.c4m"));
    m.Canonicalize();
    int folders = 0;
    for (const auto &e : m.Entries()) {
        if (!e.IsDir()) continue;
        ++folders;
        INFO(e.name);
        CHECK(e.timestamp == c4m::NullTimestamp);
    }
    CHECK(folders == 2);
}

TEST_CASE("folder-time vector: Parse then Encode is core's bytes", "[c4m][folder-time]") {
    auto text = readVector("tree.c4m");
    CHECK(c4m::Manifest::Parse(text).Encode() == text);
}
