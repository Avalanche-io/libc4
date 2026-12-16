// SPDX-License-Identifier: Apache-2.0
// A patch section's opening bare C4 ID is a checkpoint: it names the state
// the sections before it make. A section whose checkpoint names another
// state is refused, with the error the parser gives its other format faults,
// naming the C4 ID on the line and the state the sections before it make,
// before anything is returned: by Manifest::Parse and ParseFile, and by
// ResolvePatchChain over DecodePatchChain's sections. Through 1.0.27 the ID
// was recorded and never compared, so a patch made for one state was applied
// after another (the v1.0.26 tag also listed the patch's removed file twice).
//
// The fixtures under testdata/legacy-checkpoint/ are byte-identical copies of
// oss/c4/c4m/testdata/legacy-checkpoint/ (see that directory's README.md).

#include "c4/c4m.hpp"
#include "c4/c4.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>

#ifndef C4M_LEGACY_CHECKPOINT_DIR
#error "C4M_LEGACY_CHECKPOINT_DIR must be defined by the build"
#endif

namespace {

std::filesystem::path fixture(const std::string &name) {
    return std::filesystem::path(C4M_LEGACY_CHECKPOINT_DIR) / name;
}

std::string readAll(const std::filesystem::path &p) {
    std::ifstream f(p, std::ios::binary);
    REQUIRE(f.is_open());
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

c4m::Entry file(const std::string &name, const std::string &body) {
    c4m::Entry e;
    e.mode = 0644;
    e.timestamp = 1767323040; // 2026-01-02T03:04:00Z
    e.size = static_cast<int64_t>(body.size());
    e.name = name;
    e.id = c4::ID::Identify(std::string_view(body));
    return e;
}

c4m::Manifest state(std::initializer_list<std::pair<std::string, std::string>> files) {
    c4m::Manifest m;
    for (const auto &f : files)
        m.AddEntry(file(f.first, f.second));
    m.SortEntries();
    return m;
}

// What the parser throws for a chain, or "" when it doesn't.
std::string parseError(const std::string &text) {
    try {
        (void)c4m::Manifest::Parse(std::string_view(text));
    } catch (const std::exception &e) {
        return e.what();
    }
    return "";
}

std::string resolveError(const std::string &text) {
    try {
        (void)c4m::ResolvePatchChain(c4m::DecodePatchChain(std::string_view(text)));
    } catch (const std::exception &e) {
        return e.what();
    }
    return "";
}

} // namespace

TEST_CASE("a patch made for one state put after another is refused, naming both C4 IDs", "[patch-base]") {
    auto a = state({{"f", "f\n"}});
    auto b = state({{"k", "k\n"}});
    auto y = state({{"f", "f\n"}, {"j", "j\n"}});
    const std::string bad = y.Encode() + c4m::EncodePatch(c4m::PatchDiff(a, b)); // `cat y.c4m d.c4m`
    const std::string named = a.ComputeC4ID().String();
    const std::string made = y.ComputeC4ID().String();

    for (const std::string &err : {parseError(bad), resolveError(bad)}) {
        INFO(err);
        CHECK(err.find("patch ID does not match prior content") != std::string::npos);
        CHECK(err.find(named) != std::string::npos);
        CHECK(err.find(made) != std::string::npos);
    }
}

TEST_CASE("a chain made correctly still resolves", "[patch-base]") {
    auto a = state({{"f", "f\n"}});
    auto b = state({{"k", "k\n"}});
    auto c = state({{"k", "k\n"}, {"m", "m\n"}});
    const std::string good = a.Encode() + c4m::EncodePatch(c4m::PatchDiff(a, b)) + c4m::EncodePatch(c4m::PatchDiff(b, c));
    CHECK(c4m::Manifest::Parse(std::string_view(good)).ComputeC4ID() == c.ComputeC4ID());
    CHECK(c4m::ResolvePatchChain(c4m::DecodePatchChain(std::string_view(good))).ComputeC4ID() == c.ComputeC4ID());
}

TEST_CASE("two bare C4 IDs in a row naming two states are refused", "[patch-base]") {
    auto a = state({{"f", "f\n"}});
    auto b = state({{"k", "k\n"}});
    auto y = state({{"f", "f\n"}, {"j", "j\n"}});
    auto c = state({{"k", "k\n"}, {"m", "m\n"}});
    const std::string two = a.Encode() + c4m::EncodePatch(c4m::PatchDiff(a, b)) + y.ComputeC4ID().String() + "\n" +
                            c4m::EncodePatch(c4m::PatchDiff(b, c));
    const std::string err = resolveError(two);
    INFO(err);
    CHECK(err.find("patch ID does not match prior content") != std::string::npos);
    CHECK(err.find(y.ComputeC4ID().String()) != std::string::npos);
}

TEST_CASE("legacy-checkpoint vector: the chain 1.0.26 wrote over a null-time folder is refused", "[patch-base]") {
    const std::string text = readAll(fixture("refused-1.0.26-diffs.c4m"));
    CHECK_THROWS_AS(c4m::Manifest::ParseFile(fixture("refused-1.0.26-diffs.c4m")), std::runtime_error);
    CHECK(parseError(text).find("patch ID does not match prior content") != std::string::npos);
    CHECK(resolveError(text).find("patch ID does not match prior content") != std::string::npos);
}

TEST_CASE("legacy-checkpoint vector: the same chain written by 1.0.27 resolves", "[patch-base]") {
    const std::string text = readAll(fixture("resolves-1.0.27.c4m"));
    CHECK_NOTHROW(c4m::Manifest::ParseFile(fixture("resolves-1.0.27.c4m")));
    CHECK(parseError(text).empty());
    CHECK(resolveError(text).empty());
}
