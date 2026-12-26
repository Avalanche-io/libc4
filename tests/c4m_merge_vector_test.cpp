// Merge held byte for byte to the shared merge vector.
//
// testdata/merge-vector is copied byte-identical from c4 core's
// c4m/testdata/merge-vector: two inputs per case, and what core's Merge
// gives with the merge's time at 2026-01-05T12:00:00Z (merged.c4m, and the
// conflicts in conflicts.txt).
//
// Through 1.0.26 Merge reported no file-and-directory clash, took two files
// whose C4 IDs are null for the same change, and left a directory it changed
// with one input's size and C4 ID. Through 1.0.28 a directory unchanged from
// the remote side took the time of the merge.

#include <c4/c4m.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

// The clock Merge reads, once per call, for the time of the directories it
// changes; internal, set here.
namespace c4m { namespace detail { extern int64_t (*mergeNow)(); } }

using namespace c4m;

namespace {

const std::filesystem::path vector_dir = std::filesystem::path(C4M_TESTDATA_DIR) / "merge-vector";
const int64_t vector_clock = 1767614400; // 2026-01-05T12:00:00Z

int64_t vectorClock() { return vector_clock; }

struct PinnedClock {
    int64_t (*was)();
    PinnedClock() : was(detail::mergeNow) { detail::mergeNow = vectorClock; }
    ~PinnedClock() { detail::mergeNow = was; }
};

std::string slurp(const std::filesystem::path &p) {
    std::ifstream in(p, std::ios::binary);
    REQUIRE(in);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

std::string conflictLines(const std::vector<Conflict> &conflicts) {
    std::vector<std::string> lines;
    for (const auto &c : conflicts) {
        std::string l = c.localDeleted ? "-" : c.localEntry.name;
        std::string r = c.remoteDeleted ? "-" : c.remoteEntry.name;
        lines.push_back(c.path + " local=" + l + " remote=" + r);
    }
    std::sort(lines.begin(), lines.end());
    std::string out;
    for (const auto &l : lines)
        out += l + "\n";
    return out;
}

Manifest side(int64_t size, int64_t ts) {
    Manifest m;
    Entry e;
    e.name = "a.txt";
    e.mode = 0644;
    e.size = size;
    e.timestamp = ts;
    m.AddEntry(e);
    return m;
}

} // namespace

TEST_CASE("the merge vector has every case", "[c4m][merge]") {
    std::vector<std::string> cases;
    for (const auto &d : std::filesystem::directory_iterator(vector_dir))
        if (std::filesystem::exists(d.path() / "local.c4m"))
            cases.push_back(d.path().filename().string());
    std::sort(cases.begin(), cases.end());
    CHECK(cases == std::vector<std::string>{"content", "flat-add", "folder-both-add", "kind-deep",
                                            "kind-dir-file", "kind-file-dir", "nested", "null-id", "null-id-hardlink", "null-id-swapped",
                                            "remote-holds-more"});
}

TEST_CASE("Merge gives core's merged.c4m and conflicts.txt, byte for byte", "[c4m][merge]") {
    PinnedClock pin;
    for (const char *name : {"content", "flat-add", "folder-both-add", "kind-deep",
                             "kind-dir-file", "kind-file-dir", "nested", "remote-holds-more"}) {
        DYNAMIC_SECTION(name) {
            auto d = vector_dir / name;
            auto r = Merge(Manifest(), Manifest::ParseFile(d / "local.c4m"),
                           Manifest::ParseFile(d / "remote.c4m"));
            CHECK(conflictLines(r.conflicts) == slurp(d / "conflicts.txt"));
            CHECK(r.merged.Encode() == slurp(d / "merged.c4m"));
        }
    }
}

// The null-ID cases' entries have a null mode as well as a null C4 ID.
// libc4 reads a null mode ("-") and a known zero ("----------") as the same
// mode 0, and Encode writes mode 0 as "----------", where core writes "-";
// so these two cases' bytes differ from core's for a reason that is not the
// merge's. They are checked on the conflicts and on the description ID,
// which libc4 computes from the canonical form ("-") and which equals
// core's. Every other case is checked byte for byte above.
TEST_CASE("Merge gives core's conflicts and description ID on the null-ID cases", "[c4m][merge]") {
    PinnedClock pin;
    for (const char *name : {"null-id", "null-id-hardlink", "null-id-swapped"}) {
        DYNAMIC_SECTION(name) {
            auto d = vector_dir / name;
            auto r = Merge(Manifest(), Manifest::ParseFile(d / "local.c4m"),
                           Manifest::ParseFile(d / "remote.c4m"));
            CHECK(conflictLines(r.conflicts) == slurp(d / "conflicts.txt"));
            CHECK(r.merged.ComputeC4ID() == Manifest::ParseFile(d / "merged.c4m").ComputeC4ID());
        }
    }
}

TEST_CASE("two null-ID files with different lines are a conflict", "[c4m][merge]") {
    // A file whose C4 ID is null names no content, so two such files are the
    // same change only when their lines are identical: a null is "not
    // known", never "the same". Both sides change a null-ID file's size.
    PinnedClock pin;
    auto r = Merge(side(10, 1700000000), side(20, 1700000100), side(30, 1700000200));
    REQUIRE(r.conflicts.size() == 1);
    CHECK(r.conflicts[0].path == "a.txt");
    REQUIRE(r.merged.EntryCount() == 2);
    const Entry *kept = r.merged.GetEntry("a.txt");
    const Entry *other = r.merged.GetEntry("a.txt.conflict");
    REQUIRE(kept != nullptr);
    REQUIRE(other != nullptr);
    CHECK(kept->size == 30);
    CHECK(other->size == 20);

    auto same = Merge(side(10, 1700000000), side(20, 1700000100), side(20, 1700000100));
    CHECK(same.conflicts.empty());
    REQUIRE(same.merged.EntryCount() == 1);
    CHECK(same.merged.Entries()[0].size == 20);
}

TEST_CASE("a directory carried by reference keeps its line", "[c4m][merge]") {
    // A directory line with a C4 ID and no children listed: there is nothing
    // under it to derive from.
    PinnedClock pin;
    auto listing = c4::ID::Identify(std::string_view("a listing"));
    Manifest local;
    Entry ref;
    ref.name = "ref/";
    ref.mode = ModeDir | 0755;
    ref.size = 300;
    ref.timestamp = 1700000000;
    ref.id = listing;
    local.AddEntry(ref);
    Manifest remote = side(0, 1700000100);
    auto r = Merge(Manifest(), local, remote);
    const Entry *got = r.merged.GetEntry("ref/");
    REQUIRE(got != nullptr);
    CHECK(got->id == listing);
    CHECK(got->size == 300);
    CHECK(got->timestamp == 1700000000);
}
