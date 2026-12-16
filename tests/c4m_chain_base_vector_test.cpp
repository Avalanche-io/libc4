// SPDX-License-Identifier: Apache-2.0
// Cross-implementation chain-base conformance test. The fixtures under
// testdata/chain-base-vector/ are byte-identical copies of
// oss/c4/c4m/testdata/chain-base-vector/ (see that directory's README.md).
//
// libc4 has no store-backed resolver, so it is held to the rows that need
// none: a plain parser gives d1.c4m's one section with its base named, and
// refuses chain2.c4m, naming the base. Each section is a patch over the
// state the ones before it made, starting from the base; folding them is
// not that. Through 1.0.26 Parse returned chain2 as a.txt and b.txt with
// the base set and no in.txt, without an error.

#include "c4/c4m.hpp"
#include "c4/c4.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

#ifndef C4M_CHAIN_BASE_VECTOR_DIR
#error "C4M_CHAIN_BASE_VECTOR_DIR must be defined by the build"
#endif

namespace {

std::filesystem::path fixture(const std::string &name) {
    return std::filesystem::path(C4M_CHAIN_BASE_VECTOR_DIR) / name;
}

std::string readAll(const std::filesystem::path &p) {
    std::ifstream f(p, std::ios::binary);
    REQUIRE(f.is_open());
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

std::string readTrimmed(const std::filesystem::path &p) {
    std::string s = readAll(p);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' '))
        s.pop_back();
    return s;
}

// The message of the error a parse throws, or "" if it doesn't throw.
template <typename F> std::string refusal(F parse) {
    try {
        parse();
    } catch (const std::runtime_error &e) {
        return e.what();
    }
    return "";
}

} // namespace

TEST_CASE("chain-base vector: one section over a base keeps its base", "[c4m][chain-base]") {
    const std::string base = readTrimmed(fixture("base-id.txt"));
    c4m::Manifest m = c4m::Manifest::Parse(readAll(fixture("d1.c4m")));
    REQUIRE(m.Base().String() == base);
    REQUIRE(m.EntryCount() == 1);
    REQUIRE(m.Entries()[0].name == "a.txt");
    // The section is a patch over the base, not a tree: a lookup by path
    // reads a tree, and refuses it, naming the base (the fragment ruling of
    // 2026-12-16; c4m_fragment_test.cpp). Through 1.0.27 it answered from
    // the section.
    REQUIRE_THROWS_WITH(m.GetEntry("a.txt"), Catch::Matchers::ContainsSubstring(base));
}

TEST_CASE("chain-base vector: two sections over a base are refused, naming it", "[c4m][chain-base]") {
    const std::string base = readTrimmed(fixture("base-id.txt"));
    const std::string text = readAll(fixture("chain2.c4m"));
    std::string why = refusal([&] { c4m::Manifest::Parse(text); });
    INFO(why);
    REQUIRE(why.find(base) != std::string::npos);
    why = refusal([&] { c4m::Manifest::ParseFile(fixture("chain2.c4m")); });
    INFO(why);
    REQUIRE(why.find(base) != std::string::npos);
}

TEST_CASE("chain-base vector: a chain with no base still resolves", "[c4m][chain-base]") {
    // base.c4m's tree followed by d1.c4m: the base ID is no longer the first
    // line, so it is a block link, and the chain resolves to the d1 state.
    c4m::Manifest m =
        c4m::Manifest::Parse(readAll(fixture("base.c4m")) + readAll(fixture("d1.c4m")));
    REQUIRE(m.Base().IsNil());
    REQUIRE(m.EntryCount() == 2);
    REQUIRE(m.GetEntry("in.txt") != nullptr);
    REQUIRE(m.GetEntry("a.txt") != nullptr);
    REQUIRE(m.ComputeC4ID() == c4::ID::Parse(readTrimmed(fixture("d1-root-id.txt"))));
}
