// SPDX-License-Identifier: Apache-2.0
// A c4m whose first line is a bare C4 ID is a fragment: a patch over that
// base, which describes no tree by itself. By the maintainer's ruling of
// 2026-12-16 (the c4m specification, "First-Line Bare C4 ID (External Base
// Reference)"), a fragment is made whole, its base chain constructed in
// full, before anything applies it or reads it as a tree, and one whose
// base chain can't be constructed is refused, naming what is missing.
//
// So Parse reads one and keeps its base; the encoders write the base line
// first, so a fragment written out is still a fragment; Validate says it is
// a fragment; ApplyPatch given the base it names makes it whole; and every
// other function that reads a manifest's entries as a tree refuses one,
// naming the base. Through 1.0.27 (and 1.0.28 before this change) the
// encoders dropped the base line, so a fragment written out read back,
// here and in core, as a whole tree of only its section; ApplyPatch applied
// a fragment to any manifest; and every other function took the section
// for the whole tree.
//
// The inputs are the shared chain-base vector (testdata/chain-base-vector,
// made with core's c4; its README says how).

#include "c4/c4m.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <sstream>
#include <string>

#ifndef C4M_CHAIN_BASE_VECTOR_DIR
#error "C4M_CHAIN_BASE_VECTOR_DIR must be defined by the build"
#endif

namespace {

namespace fs = std::filesystem;
using Catch::Matchers::ContainsSubstring;

std::string readAll(const fs::path &p) {
    std::ifstream f(p, std::ios::binary);
    REQUIRE(f.is_open());
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

std::string vec(const std::string &name) {
    return readAll(fs::path(C4M_CHAIN_BASE_VECTOR_DIR) / name);
}

std::string trimmed(std::string s) {
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' '))
        s.pop_back();
    return s;
}

std::string firstLine(const std::string &s) {
    return s.substr(0, s.find('\n'));
}

std::string baseID() { return trimmed(vec("base-id.txt")); }

c4m::Manifest fragment() { return c4m::Manifest::Parse(std::string_view(vec("d1.c4m"))); }
c4m::Manifest base() { return c4m::Manifest::Parse(std::string_view(vec("base.c4m"))); }

// refuses runs fn and requires the one refusal: a std::runtime_error saying
// the base it names is unresolved, saying the c4m is a fragment, and naming the function called
// (what's first word), so each function refuses on its own account.
void refuses(const std::string &what, const std::function<void()> &fn) {
    INFO(what);
    try {
        fn();
        FAIL_CHECK(what << " took the fragment's section for a whole tree; it must refuse, naming the base");
    } catch (const std::runtime_error &e) {
        // No base was supplied: the refusal says the base is unresolved.
        CHECK_THAT(e.what(), ContainsSubstring("unresolved external base " + baseID()));
        CHECK_THAT(e.what(), ContainsSubstring("fragment"));
        CHECK_THAT(e.what(), ContainsSubstring(what.substr(0, what.find_first_of(", "))));
    }
}

void writeAll(const fs::path &p, const std::string &s) {
    std::ofstream f(p, std::ios::binary);
    REQUIRE(f.is_open());
    f << s;
}

} // namespace

TEST_CASE("fragment: Parse keeps the base and the section", "[c4m][fragment]") {
    auto d = fragment();
    CHECK(d.Base().String() == baseID());
    CHECK(d.EntryCount() == 1);
    CHECK(d.Entries()[0].name == "a.txt");
}

TEST_CASE("fragment: the encoders write the base line first", "[c4m][fragment][encode]") {
    const std::string text = vec("d1.c4m");
    auto d = fragment();

    SECTION("Encode gives the fragment back byte for byte") {
        CHECK(d.Encode() == text);
    }
    SECTION("Parse, Encode, Parse keeps the base and the entries") {
        auto again = c4m::Manifest::Parse(std::string_view(d.Encode()));
        CHECK(again.Base() == d.Base());
        REQUIRE(again.EntryCount() == d.EntryCount());
        CHECK(again.Entries()[0].Canonical() == d.Entries()[0].Canonical());
    }
    SECTION("WriteFile writes the fragment") {
        const fs::path p = fs::temp_directory_path() / ("libc4-fragment-" + std::to_string(std::rand()) + ".c4m");
        d.WriteFile(p);
        CHECK(readAll(p) == text);
        fs::remove(p);
    }
    SECTION("a copy keeps the base, and writes it") {
        CHECK(d.Copy().Encode() == text);
    }
    SECTION("CanonicalizeC4m keeps the base line") {
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
        CHECK(c4m::CanonicalizeC4m(text) == text);
#pragma GCC diagnostic pop
    }
    SECTION("EncodePatch of a fragment writes its base line") {
        c4m::PatchResult pr;
        pr.patch = d.Copy();
        CHECK(c4m::EncodePatch(pr) == text);
        pr.oldID = d.Base();
        CHECK(c4m::EncodePatch(pr) == text);
    }
    SECTION("EncodePatch refuses an oldID that is not the fragment's base") {
        c4m::PatchResult pr;
        pr.patch = d.Copy();
        pr.oldID = c4::ID::Identify(std::string_view("another state"));
        REQUIRE_THROWS_WITH(c4m::EncodePatch(pr), ContainsSubstring(baseID()));
    }
}

TEST_CASE("fragment: Validate says it is a fragment", "[c4m][fragment][validate]") {
    refuses("Validate", [] { fragment().Validate(); });
    // A whole manifest still validates.
    CHECK_NOTHROW(base().Validate());
}

TEST_CASE("fragment: every function that reads it as a tree refuses, naming the base",
          "[c4m][fragment][refuse]") {
    const auto d = fragment();
    const auto b = base();
    const c4m::Entry *e = &d.Entries()[0];

    refuses("ComputeC4ID", [&] { (void)d.ComputeC4ID(); });
    refuses("RootID", [&] { (void)d.RootID(); });
    refuses("Canonicalize", [&] { auto c = d.Copy(); c.Canonicalize(); });
    refuses("FilterByPath", [&] { (void)d.FilterByPath("*"); });
    refuses("FilterByPrefix", [&] { (void)d.FilterByPrefix(""); });
    refuses("GetEntry", [&] { (void)d.GetEntry("a.txt"); });
    refuses("GetEntryByName", [&] { (void)d.GetEntryByName("a.txt"); });
    refuses("EntryPath", [&] { (void)d.EntryPath(e); });
    refuses("Children", [&] { (void)d.Children(e); });
    refuses("Parent", [&] { (void)d.Parent(e); });
    refuses("Siblings", [&] { (void)d.Siblings(e); });
    refuses("Ancestors", [&] { (void)d.Ancestors(e); });
    refuses("Descendants", [&] { (void)d.Descendants(e); });
    refuses("Root", [&] { (void)d.Root(); });
    refuses("GetEntriesAtDepth", [&] { (void)d.GetEntriesAtDepth(0); });
    refuses("PathList", [&] { (void)d.PathList(); });
    refuses("RemoveEntry", [&] { auto c = d.Copy(); c.RemoveEntry(&c.Entries()[0]); });
    refuses("MoveEntry", [&] { auto c = d.Copy(); c.MoveEntry(&c.Entries()[0], nullptr, "b.txt"); });
    refuses("PatchDiff, old side", [&] { (void)c4m::PatchDiff(d, b); });
    refuses("PatchDiff, new side", [&] { (void)c4m::PatchDiff(b, d); });
    refuses("Diff, first side", [&] { (void)c4m::Diff(d, b); });
    refuses("Diff, second side", [&] { (void)c4m::Diff(b, d); });
    refuses("Merge, base", [&] { (void)c4m::Merge(d, b, b); });
    refuses("Merge, local", [&] { (void)c4m::Merge(b, d, b); });
    refuses("Merge, remote", [&] { (void)c4m::Merge(b, b, d); });
    refuses("ApplyPatch, the fragment as the base", [&] { (void)c4m::ApplyPatch(d, b); });
    refuses("ResolvePatchChain of the fragment alone",
            [&] { (void)c4m::ResolvePatchChain(c4m::DecodePatchChain(std::string_view(vec("d1.c4m")))); });
    refuses("ResolvePatchChain of a two-section chain over the base, alone",
            [&] { (void)c4m::ResolvePatchChain(c4m::DecodePatchChain(std::string_view(vec("chain2.c4m")))); });
}

TEST_CASE("fragment: ApplyPatch refuses a base other than the one the fragment names",
          "[c4m][fragment][apply]") {
    const auto d = fragment();
    // The state the fragment makes is a whole manifest, and not its base.
    const auto other = c4m::ApplyPatch(base(), d);
    REQUIRE(other.ComputeC4ID().String() != baseID());
    try {
        (void)c4m::ApplyPatch(other, d);
        FAIL("ApplyPatch applied a fragment to a state other than the base it names");
    } catch (const std::runtime_error &e) {
        // A wrong base is a mismatch, saying both C4 IDs, as core's
        // ErrPatchIDMismatch does; "unresolved" is for a base not supplied.
        CHECK_THAT(e.what(), ContainsSubstring("the patch names base " + baseID()));
        CHECK_THAT(e.what(), ContainsSubstring("the state given is " + other.ComputeC4ID().String()));
        CHECK_THAT(e.what(), !ContainsSubstring("unresolved"));
    }
    // The empty manifest is a state too, and not this base.
    REQUIRE_THROWS_WITH(c4m::ApplyPatch(c4m::Manifest(), d),
                        ContainsSubstring("the patch names base " + baseID()) &&
                            ContainsSubstring("the state given is " + c4m::Manifest().ComputeC4ID().String()));
}

TEST_CASE("fragment: given the base it names, it is made whole", "[c4m][fragment][whole]") {
    const auto d = fragment();
    const auto b = base();
    REQUIRE(b.ComputeC4ID().String() == baseID());

    SECTION("ApplyPatch with its base gives the state d1-root-id names") {
        auto whole = c4m::ApplyPatch(b, d);
        CHECK(whole.Base().IsNil());
        CHECK(whole.ComputeC4ID().String() == trimmed(vec("d1-root-id.txt")));
    }
    SECTION("ResolvePatchChain with the base's entries put first resolves a one-section chain") {
        auto sections = c4m::DecodePatchChain(std::string_view(vec("d1.c4m")));
        c4m::PatchSection first;
        first.entries = b.Entries();
        sections.insert(sections.begin(), first);
        CHECK(c4m::ResolvePatchChain(sections).ComputeC4ID().String() == trimmed(vec("d1-root-id.txt")));
    }
    SECTION("and a two-section one") {
        auto sections = c4m::DecodePatchChain(std::string_view(vec("chain2.c4m")));
        c4m::PatchSection first;
        first.entries = b.Entries();
        sections.insert(sections.begin(), first);
        CHECK(c4m::ResolvePatchChain(sections).ComputeC4ID().String() == trimmed(vec("chain2-root-id.txt")));
    }
    SECTION("the accessors that read no tree take a fragment") {
        CHECK(d.Base().String() == baseID());
        CHECK(d.EntryCount() == 1);
        CHECK(d.AllEntries().size() == 1);
        auto c = d.Copy();
        CHECK_NOTHROW(c.SortEntries());
        CHECK(c.Base() == d.Base());
    }
}

#ifdef C4M_CORE_BIN
// Core's own c4 reads what libc4 writes from a fragment as a fragment: with
// no store holding the base it refuses it, naming the base. Through this
// change libc4 wrote the section alone, which core read as a whole tree,
// rc 0.
TEST_CASE("fragment: core's c4 reads libc4's written fragment as a fragment",
          "[c4m][fragment][core]") {
    const fs::path dir = fs::temp_directory_path() / ("libc4-fragment-core-" + std::to_string(std::rand()));
    fs::create_directories(dir / "home" / "store");
    fragment().WriteFile(dir / "written.c4m");
    const std::string env = "HOME='" + (dir / "home").string() + "' USERPROFILE='" + (dir / "home").string() +
                            "' C4_STORE='" + (dir / "home" / "store").string() + "' ";
    const std::string cmd = env + "'" C4M_CORE_BIN "' id '" + (dir / "written.c4m").string() + "' > '" +
                            (dir / "out.txt").string() + "' 2> '" + (dir / "err.txt").string() + "'";
    const int rc = std::system(cmd.c_str());
    INFO("core stdout: " << readAll(dir / "out.txt"));
    INFO("core stderr: " << readAll(dir / "err.txt"));
    CHECK(rc != 0);
    CHECK(readAll(dir / "out.txt").empty());
    CHECK_THAT(readAll(dir / "err.txt"), ContainsSubstring(baseID()));

    // And the base then the written fragment, byte for byte, is a chain core
    // resolves to the state d1-root-id names.
    writeAll(dir / "chain.c4m", vec("base.c4m") + readAll(dir / "written.c4m"));
    const std::string patch = env + "'" C4M_CORE_BIN "' patch '" + (dir / "chain.c4m").string() + "' > '" +
                              (dir / "flat.c4m").string() + "' 2> '" + (dir / "err2.txt").string() + "'";
    const int rc2 = std::system(patch.c_str());
    INFO("core stderr: " << readAll(dir / "err2.txt"));
    CHECK(rc2 == 0);
    CHECK(c4m::Manifest::Parse(std::string_view(readAll(dir / "flat.c4m"))).ComputeC4ID().String() ==
          trimmed(vec("d1-root-id.txt")));
    fs::remove_all(dir);
}
#endif
