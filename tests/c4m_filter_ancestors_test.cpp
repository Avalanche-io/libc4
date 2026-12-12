// FilterByPath and FilterByPrefix give the c4m of the filesystem holding
// exactly what they select: every selected entry and every directory above
// one, each the source's line. A directory's size and C4 ID are derived
// from what the result holds; one whose derived C4 ID equals the source's
// keeps its stated time, and any other takes the time of the call; one left
// with nothing is size 0 with the empty listing's C4 ID. That is the rule
// of the Go reference's filters and c4 intersect.
//
// Through 1.0.26 the filters kept only the selected entries, at their
// depths, with none of the directories above them, so the encoded c4m read
// back at other paths. Each test compares the paths meant with the paths
// the encoded text reads back at.
//
// The source is testdata/core-1027-chain/base.c4m, a scan:
//   top.txt, sub/{gone.txt, mid.txt, deep/{leaf.txt}}

#include "c4/c4m.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <ctime>
#include <filesystem>
#include <string>
#include <vector>

using namespace c4m;

namespace {

Manifest source() {
    return Manifest::ParseFile(std::filesystem::path(C4M_TESTDATA_DIR) / "core-1027-chain" / "base.c4m");
}

std::vector<std::string> paths(const Manifest &m) {
    auto p = m.PathList();
    std::sort(p.begin(), p.end());
    return p;
}

// The encoded result reads back at exactly the paths meant.
void readsBackAsMeant(const Manifest &r, std::vector<std::string> meant) {
    std::sort(meant.begin(), meant.end());
    REQUIRE(paths(r) == meant);
    auto back = Manifest::Parse(r.Encode());
    CHECK(paths(back) == meant);
}

const Entry &at(const Manifest &m, const std::string &p) {
    const Entry *e = m.GetEntry(p);
    REQUIRE(e != nullptr);
    return *e;
}

} // namespace

TEST_CASE("FilterByPath keeps every directory above a match", "[c4m][filter]") {
    auto src = source();
    int64_t before = static_cast<int64_t>(std::time(nullptr));
    auto r = src.FilterByPath("leaf.txt");
    int64_t after = static_cast<int64_t>(std::time(nullptr));
    readsBackAsMeant(r, {"sub/", "sub/deep/", "sub/deep/leaf.txt"});

    // The file and deep/ (which holds what it held) are the source's lines.
    CHECK(at(r, "sub/deep/leaf.txt").Canonical() == at(src, "sub/deep/leaf.txt").Canonical());
    CHECK(at(r, "sub/deep/").Canonical() == at(src, "sub/deep/").Canonical());

    // sub/ lost gone.txt and mid.txt: its mode is the source's, its size and
    // C4 ID are derived from what it holds, its time is the call's.
    const Entry &sub = at(r, "sub/");
    CHECK(sub.mode == at(src, "sub/").mode);
    CHECK(sub.id != at(src, "sub/").id);
    CHECK(sub.size != at(src, "sub/").size);
    CHECK(sub.timestamp >= before);
    CHECK(sub.timestamp <= after);
    Manifest listing;
    Entry deep = at(r, "sub/deep/");
    deep.depth = 0;
    listing.AddEntry(deep);
    CHECK(sub.id == listing.ComputeC4ID());
    CHECK(sub.size == at(r, "sub/deep/").size + static_cast<int64_t>(deep.Canonical().size()) + 1);
}

TEST_CASE("FilterByPrefix matches the full path and returns the subtree", "[c4m][filter]") {
    auto src = source();
    auto r = src.FilterByPrefix("sub/");
    readsBackAsMeant(r, {"sub/", "sub/deep/", "sub/deep/leaf.txt", "sub/gone.txt", "sub/mid.txt"});
    for (const auto &p : r.PathList())
        CHECK(at(r, p).Canonical() == at(src, p).Canonical());
    readsBackAsMeant(src.FilterByPrefix("sub/deep/"), {"sub/", "sub/deep/", "sub/deep/leaf.txt"});
}

TEST_CASE("A directory selected alone is kept empty", "[c4m][filter]") {
    auto src = source();
    auto r = src.FilterByPath("deep/");
    readsBackAsMeant(r, {"sub/", "sub/deep/"});
    const Entry &deep = at(r, "sub/deep/");
    CHECK(deep.size == 0);
    CHECK(deep.id == c4::ID::Identify(std::string_view("")));
    // Both changed by one call: one time.
    CHECK(deep.timestamp == at(r, "sub/").timestamp);
    // sub/ is derived from deep/'s final line (deepest first), not the
    // source's.
    Manifest listing;
    Entry d = deep;
    d.depth = 0;
    listing.AddEntry(d);
    CHECK(at(r, "sub/").id == listing.ComputeC4ID());
    CHECK(at(r, "sub/").size == deep.size + static_cast<int64_t>(d.Canonical().size()) + 1);
}

TEST_CASE("A root file, and a deep one", "[c4m][filter]") {
    readsBackAsMeant(source().FilterByPath("top.txt"), {"top.txt"});
    readsBackAsMeant(source().FilterByPath("*f.txt"), {"sub/", "sub/deep/", "sub/deep/leaf.txt"});
}

TEST_CASE("Selecting nothing gives the empty c4m", "[c4m][filter]") {
    CHECK(source().FilterByPath("*.pdf").EntryCount() == 0);
    CHECK(source().FilterByPrefix("nowhere/").EntryCount() == 0);
}

TEST_CASE("The source is unchanged", "[c4m][filter]") {
    auto src = source();
    auto before = src.Encode();
    (void)src.FilterByPath("leaf.txt");
    CHECK(src.Encode() == before);
}
