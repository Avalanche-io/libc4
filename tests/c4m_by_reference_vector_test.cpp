// A directory given as one line: its C4 ID, with nothing listed under it.
//
// testdata/by-reference-vector is copied byte-identical from c4 core's
// c4m/testdata/by-reference-vector: a merge per case, and what core's Merge
// gives with the merge's time at 2026-01-05T12:00:00Z (merged.c4m), or the
// directory its refusal names (refused.txt). The filters, PatchDiff,
// ApplyPatch and Diff are held to the same rule on the same files.
//
// Through 1.0.28 every one of them took such a directory for an empty one,
// and what it holds was missing from the result with nothing said.

#include <c4/c4m.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

// The clock Merge reads, once per call, for the time of the directories it
// changes; internal, set here.
namespace c4m { namespace detail { extern int64_t (*mergeNow)(); } }

using namespace c4m;

namespace {

const std::filesystem::path testdata = C4M_TESTDATA_DIR;
const std::filesystem::path vector_dir = testdata / "by-reference-vector";

int64_t vectorClock() { return 1767614400; } // 2026-01-05T12:00:00Z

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

// The case's file, or an empty manifest where the case has none (no base).
Manifest input(const std::string &name, const char *file) {
    auto p = vector_dir / name / file;
    return std::filesystem::exists(p) ? Manifest::ParseFile(p) : Manifest();
}

MergeResult mergeCase(const std::string &name) {
    return Merge(input(name, "base.c4m"), input(name, "local.c4m"), input(name, "remote.c4m"));
}

// f throws std::runtime_error, an unresolved base, naming dir by its full path.
void refuses(const std::string &dir, const std::function<void()> &f) {
    std::string said;
    try {
        f();
    } catch (const std::runtime_error &e) {
        said = e.what();
    }
    INFO("said: " << said);
    CHECK(said.find("unresolved external base") != std::string::npos);
    CHECK(said.find("the folder " + dir + " ") != std::string::npos);
}

// m's line for path, encoded as a c4m of its own.
std::string lineOf(const Manifest &m, const std::string &path) {
    const Entry *e = m.GetEntry(path);
    REQUIRE(e != nullptr);
    Manifest one;
    Entry copy = *e;
    copy.depth = 0;
    one.AddEntry(copy);
    return one.Encode();
}

const std::vector<std::string> refused_cases = {
    "a-folder-down", "base-both-changed", "base-changed-side", "both", "local", "remote"};
const std::vector<std::string> merged_cases = {
    "base-listed-local-same", "base-listed-remote-same", "base-local-unchanged", "base-local-unchanged-emptied",
    "base-remote-unchanged", "base-remote-unchanged-emptied", "base-removed", "base-removed-listed",
    "emptied-by-both", "emptied-one-line-other", "one-side-only", "same-both", "same-local", "same-remote"};

} // namespace

TEST_CASE("the by-reference vector has every case", "[c4m][by-reference]") {
    std::vector<std::string> refused, merged;
    for (const auto &d : std::filesystem::directory_iterator(vector_dir)) {
        if (!d.is_directory())
            continue;
        bool is_refused = std::filesystem::exists(d.path() / "refused.txt");
        CHECK(is_refused != std::filesystem::exists(d.path() / "merged.c4m"));
        (is_refused ? refused : merged).push_back(d.path().filename().string());
    }
    std::sort(refused.begin(), refused.end());
    std::sort(merged.begin(), merged.end());
    CHECK(refused == refused_cases);
    CHECK(merged == merged_cases);
}

TEST_CASE("Merge refuses where the answer depends on a directory given as one line", "[c4m][by-reference]") {
    for (const auto &name : refused_cases) {
        DYNAMIC_SECTION(name) {
            std::string dir = slurp(vector_dir / name / "refused.txt");
            REQUIRE(!dir.empty());
            dir.pop_back(); // the newline
            refuses(dir, [&] { (void)mergeCase(name); });
        }
    }
}

TEST_CASE("Merge gives core's merged.c4m where it doesn't, byte for byte", "[c4m][by-reference]") {
    PinnedClock pin;
    for (const auto &name : merged_cases) {
        DYNAMIC_SECTION(name) {
            auto r = mergeCase(name);
            CHECK(r.conflicts.empty());
            CHECK(r.merged.Encode() == slurp(vector_dir / name / "merged.c4m"));
        }
    }
}

TEST_CASE("one line on all three sides stays that line", "[c4m][by-reference]") {
    auto one = input("same-both", "local.c4m");
    CHECK(Merge(one, one, one).merged.Encode() == one.Encode());
}

TEST_CASE("a directory with no C4 ID and nothing listed is merged as before", "[c4m][by-reference]") {
    // What a null C4 ID says about a directory is not decided here: only one
    // that names a listing is refused.
    Manifest unread;
    Entry d = *input("remote", "local.c4m").GetEntry("d/");
    d.id = c4::ID();
    d.size = NullSize;
    unread.AddEntry(d);
    auto listed = input("remote", "local.c4m");
    CHECK(Merge(Manifest(), unread, listed).merged.GetEntry("d/a") != nullptr);
    CHECK(Merge(Manifest(), listed, unread).merged.GetEntry("d/a") != nullptr);
    CHECK_NOTHROW((void)unread.FilterByPath("*b"));
    CHECK_NOTHROW((void)unread.FilterByPrefix("d/b"));
}

TEST_CASE("a directory unchanged from either side keeps that side's time", "[c4m][merge]") {
    // Every directory of the result is remote.c4m's. The top-level ones are
    // tried at their own time and at a null one; a directory's time is not in
    // its own C4 ID.
    PinnedClock pin;
    auto dir = testdata / "merge-vector" / "remote-holds-more";
    auto less = Manifest::ParseFile(dir / "local.c4m");
    auto stated = Manifest::ParseFile(dir / "remote.c4m");
    Manifest nulled;
    for (Entry e : stated.Entries()) {
        if (e.IsDir() && e.depth == 0)
            e.timestamp = NullTimestamp;
        nulled.AddEntry(e);
    }
    for (const Manifest *more : {&stated, &nulled}) {
        const std::string want = more->Encode();
        CHECK(Merge(Manifest(), less, *more).merged.Encode() == want);
        CHECK(Merge(Manifest(), *more, less).merged.Encode() == want);
        // With a base, a directory only one side changed is that side's.
        CHECK(Merge(less, less, *more).merged.Encode() == want);
        CHECK(Merge(less, *more, less).merged.Encode() == want);
    }
}

TEST_CASE("FilterByPrefix keeps a directory given as one line whole, leaves it out, or refuses",
          "[c4m][by-reference][filter]") {
    // top, and d/ as one line.
    auto src = input("one-side-only", "merged.c4m");
    const std::string d = lineOf(src, "d/");
    CHECK(src.FilterByPrefix("d/").Encode() == d);
    CHECK(src.FilterByPrefix("d").Encode() == d);
    CHECK(src.FilterByPrefix("").Encode() == src.Encode());
    CHECK(src.FilterByPrefix("top").Encode() == lineOf(src, "top"));
    CHECK(src.FilterByPrefix("nothing").EntryCount() == 0);
    refuses("d/", [&] { (void)src.FilterByPrefix("d/b"); });
    refuses("d/", [&] { (void)src.FilterByPrefix("d/deep/"); });
}

TEST_CASE("FilterByPrefix, a directory given as one line under a listed one", "[c4m][by-reference][filter]") {
    // d/ is listed and holds x/ as one line.
    auto src = input("a-folder-down", "remote.c4m");
    CHECK(src.FilterByPrefix("d/").Encode() == src.Encode());
    CHECK(src.FilterByPrefix("d/x/").Encode() == src.Encode());
    CHECK(src.FilterByPrefix("d/y").EntryCount() == 0);
    refuses("d/x/", [&] { (void)src.FilterByPrefix("d/x/a"); });
}

TEST_CASE("FilterByPath refuses a directory given as one line, wherever it is", "[c4m][by-reference][filter]") {
    // A bare name can be in any directory.
    auto src = input("one-side-only", "merged.c4m");
    refuses("d/", [&] { (void)src.FilterByPath("*b"); });
    refuses("d/", [&] { (void)src.FilterByPath("top"); });
    refuses("d/x/", [&] { (void)input("a-folder-down", "remote.c4m").FilterByPath("a"); });
}

TEST_CASE("an empty directory is listed in full as it is", "[c4m][by-reference][filter]") {
    auto src = Manifest::ParseFile(testdata / "merge-vector" / "remote-holds-more" / "local.c4m");
    REQUIRE(src.GetEntry("empty/") != nullptr);
    CHECK(src.FilterByPath("a.txt").GetEntry("more/a.txt") != nullptr);
    CHECK(src.FilterByPrefix("empty/r").EntryCount() == 0);
    CHECK(src.FilterByPrefix("empty/").Encode() == lineOf(src, "empty/"));
}

TEST_CASE("a listing is checked before it answers for another input's one line", "[c4m][by-reference][merge]") {
    auto ab = input("same-remote", "local.c4m");  // d/ {a, b}
    auto one = input("same-remote", "remote.c4m"); // d/ as one line, the same C4 ID
    Manifest part;                                 // d/ states {a, b} and lists only a
    part.AddEntry(ab.Entries()[0]);
    part.AddEntry(ab.Entries()[1]);
    refuses("d/", [&] { (void)Merge(Manifest(), part, one); });
    CHECK_NOTHROW((void)Merge(Manifest(), ab, one));
    CHECK(one.EntryCount() == 1); // the inputs are not changed
    // Where one input lists it in part, another's full listing answers.
    CHECK_NOTHROW((void)Merge(ab, part, one));
    CHECK_NOTHROW((void)Merge(part, ab, one));
}

// A listing that names a directory with a null C4 ID doesn't say what that
// directory holds, so the one above it can't be taken as seen: refused where
// it matters, never a file lost.
TEST_CASE("a listing with an unstated directory doesn't answer for another input", "[c4m][by-reference][merge]") {
    auto full = input("a-folder-down", "local.c4m"); // d/x/a
    Entry d = *full.GetEntry("d/");
    Entry x = *full.GetEntry("d/x/");
    x.id = c4::ID();
    Manifest listing; // d/'s own, x/ null in it
    Entry line = x;
    line.depth = 0;
    listing.AddEntry(line);
    d.id = listing.ComputeC4ID();
    d.size = x.size + static_cast<int64_t>(line.Canonical().size()) + 1;
    Manifest m, one;
    m.AddEntry(d);
    m.AddEntry(x);
    m.AddEntry(*full.GetEntry("d/x/a"));
    one.AddEntry(d);
    for (auto sides : {std::make_pair(&one, &m), std::make_pair(&m, &one)}) {
        refuses("d/", [&] { (void)Merge(m, *sides.first, *sides.second); });
        CHECK(Merge(Manifest(), *sides.first, *sides.second).merged.GetEntry("d/x/a") != nullptr);
    }
}

namespace {

// One input of a merge: a tree, listed in full or cut to a line.
struct State {
    std::vector<Entry> entries;
    bool listed;
};

Manifest manifestOf(const std::vector<Entry> &entries) {
    Manifest m;
    for (const auto &e : entries)
        m.AddEntry(e);
    return m;
}

bool oneLine(const std::vector<Entry> &entries, size_t i) {
    static const auto empty = c4::ID::Identify(std::string_view(""));
    const Entry &e = entries[i];
    return e.IsDir() && !e.id.IsNil() && e.id != empty &&
           (i + 1 >= entries.size() || entries[i + 1].depth <= e.depth);
}

} // namespace

// Every way three inputs can hold one directory (not at all, empty, or with
// any of two files, straight in it or a directory down), each listed or given
// as one line: the merge refuses, or its result describes what the merge of
// the listed inputs describes. Inputs that are all listed never refuse. The
// counts are the Go reference's for the same test.
TEST_CASE("Merge refuses, or agrees with the merge of the listed inputs", "[c4m][by-reference][merge]") {
    PinnedClock pin;
    std::map<c4::ID, std::vector<Entry>> contents; // a directory's C4 ID -> what is under it, from depth 0

    auto states = [&](bool deep) {
        std::vector<State> out{{{}, true}};
        for (const std::vector<std::string> &files :
             std::vector<std::vector<std::string>>{{}, {"a"}, {"b"}, {"a", "b"}}) {
            auto dir = [&](const char *name, int depth) {
                Entry e;
                e.name = name;
                e.mode = ModeDir | 0755;
                e.depth = depth;
                e.id = c4::ID::Identify(std::string_view("")); // derived below when it lists anything
                return e;
            };
            Manifest m;
            m.AddEntry(dir("d/", 0));
            if (deep)
                m.AddEntry(dir("x/", 1));
            const int depth = deep ? 2 : 1;
            for (const auto &f : files) {
                Entry e;
                e.name = f;
                e.mode = 0644;
                e.timestamp = 1700000000;
                e.size = static_cast<int64_t>(f.size());
                e.depth = depth;
                e.id = c4::ID::Identify(f);
                m.AddEntry(e);
            }
            // A merge with nothing states each directory's size and C4 ID.
            m = Merge(Manifest(), m, Manifest()).merged;
            const auto &all = m.Entries();
            out.push_back({all, true});
            for (size_t i = 0; i < all.size(); i++) {
                if (!all[i].IsDir())
                    continue;
                std::vector<Entry> under;
                for (size_t j = i + 1; j < all.size(); j++) {
                    under.push_back(all[j]);
                    under.back().depth -= all[i].depth + 1;
                }
                contents[all[i].id] = under;
            }
            for (int cut = 0; cut < depth; cut++) { // one line at d/, and at d/x/
                std::vector<Entry> one;
                for (const auto &e : all)
                    if (e.depth <= cut)
                        one.push_back(e);
                if (one.size() < all.size())
                    out.push_back({one, false});
            }
        }
        return out;
    };
    // The entries with every one-line directory's contents under it.
    auto whole = [&](const std::vector<Entry> &entries) {
        std::vector<Entry> out;
        for (size_t i = 0; i < entries.size(); i++) {
            out.push_back(entries[i]);
            if (!oneLine(entries, i))
                continue;
            for (Entry k : contents.at(entries[i].id)) {
                k.depth += entries[i].depth + 1;
                out.push_back(k);
            }
        }
        return out;
    };
    // Each path described, a one-line directory's included, and each file's C4 ID.
    auto describes = [&](const Manifest &m) {
        const auto all = whole(m.Entries());
        std::string out;
        for (const auto &kv : EntryPaths(all))
            out += kv.first + (kv.second->IsDir() ? "" : " " + kv.second->id.String()) + "\n";
        return out;
    };

    int ran = 0, refused = 0, wrong = 0, wrongly_refused = 0;
    std::string first_wrong;
    for (bool deep : {false, true}) {
        const auto all = states(deep);
        auto bases = all;
        bases.insert(bases.begin(), State{{}, true}); // no base, as the Go test counts it
        for (const auto &b : bases) {
            for (const auto &l : all) {
                for (const auto &r : all) {
                    auto want = Merge(manifestOf(whole(b.entries)), manifestOf(whole(l.entries)),
                                      manifestOf(whole(r.entries)));
                    ran++;
                    MergeResult got;
                    try {
                        got = Merge(manifestOf(b.entries), manifestOf(l.entries), manifestOf(r.entries));
                    } catch (const std::runtime_error &) {
                        refused++;
                        wrongly_refused += b.listed && l.listed && r.listed;
                        continue;
                    }
                    if (got.conflicts.size() == want.conflicts.size() && describes(got.merged) == describes(want.merged))
                        continue;
                    if (wrong++ == 0)
                        first_wrong = "base:\n" + manifestOf(b.entries).Encode() + "local:\n" +
                                      manifestOf(l.entries).Encode() + "remote:\n" + manifestOf(r.entries).Encode() +
                                      "merged:\n" + got.merged.Encode() + "want:\n" + describes(want.merged);
                }
            }
        }
    }
    INFO(first_wrong);
    CHECK(wrong == 0);
    CHECK(wrongly_refused == 0);
    CHECK(ran == 2448);
    CHECK(refused == 1554);
}

TEST_CASE("PatchDiff and Diff compare a directory given as one line by its C4 ID", "[c4m][by-reference][diff]") {
    auto a = input("local", "remote.c4m");               // d/ {a}
    auto ab = input("same-remote", "local.c4m");         // d/ {a, b}
    auto one_ab = input("same-remote", "remote.c4m");    // the same, as one line
    auto one_ac = input("both", "remote.c4m");           // d/ {a, c}, as one line
    for (auto pair : {std::make_pair(&one_ab, &a), std::make_pair(&a, &one_ab), std::make_pair(&one_ab, &one_ac)}) {
        refuses("d/", [&] { (void)PatchDiff(*pair.first, *pair.second); });
        refuses("d/", [&] { (void)Diff(*pair.first, *pair.second); });
    }
    // A directory down, named by its full path.
    auto listed = input("a-folder-down", "local.c4m");
    auto cut = input("a-folder-down", "remote.c4m");
    refuses("d/x/", [&] { (void)PatchDiff(listed, cut); });
    refuses("d/x/", [&] { (void)Diff(cut, listed); });

    // One C4 ID on both sides is the same directory, whichever form.
    for (auto pair : {std::make_pair(&one_ab, &ab), std::make_pair(&ab, &one_ab), std::make_pair(&one_ab, &one_ab)}) {
        CHECK(PatchDiff(*pair.first, *pair.second).IsEmpty());
        auto d = Diff(*pair.first, *pair.second);
        CHECK(d.IsEmpty());
        CHECK(d.same.EntryCount() == 1);
    }
    // Only its line can differ, and the patch is that line.
    Manifest later;
    Entry line = one_ab.Entries()[0];
    line.timestamp += 60;
    later.AddEntry(line);
    auto pr = PatchDiff(ab, later);
    CHECK(pr.patch.Encode() == later.Encode());
    auto made = ApplyPatch(ab, pr.patch);
    CHECK(made.EntryCount() == ab.EntryCount());
    CHECK(made.ComputeC4ID() == later.ComputeC4ID());
    // One only one side has is added or removed as its line.
    CHECK(PatchDiff(Manifest(), one_ab).patch.Encode() == one_ab.Encode());
    CHECK(PatchDiff(one_ab, Manifest()).patch.Encode() == one_ab.Encode());
}

TEST_CASE("ApplyPatch refuses a change under a directory given as one line", "[c4m][by-reference][patch]") {
    auto a = input("local", "remote.c4m");            // d/ {a}
    auto ab = input("same-remote", "local.c4m");      // d/ {a, b}
    auto ac = input("base-both-changed", "remote.c4m"); // d/ {a, c}
    auto one_ab = input("same-remote", "remote.c4m");
    auto one_ac = input("both", "remote.c4m");
    auto pr = PatchDiff(ab, ac);
    refuses("d/", [&] { (void)ApplyPatch(one_ab, pr.patch); });
    CHECK(ApplyPatch(ab, pr.patch).Encode() == ac.Encode());

    // The same patch read in a chain. The one-line form has the listed form's
    // description ID, so the section's opening C4 ID names either.
    const std::string text = EncodePatch(pr);
    refuses("d/", [&] { (void)Manifest::Parse(one_ab.Encode() + text); });
    refuses("d/", [&] { (void)ResolvePatchChain(DecodePatchChain(one_ab.Encode() + text)); });
    CHECK(Manifest::Parse(ab.Encode() + text).Encode() == ac.Encode());

    // One line for another, and a removal, need nothing under it.
    CHECK(ApplyPatch(one_ab, one_ac).Encode() == one_ac.Encode());
    CHECK(ApplyPatch(one_ab, one_ab).EntryCount() == 0);

    // A line naming other contents, over children the base lists.
    std::string said;
    try {
        (void)ApplyPatch(a, one_ab);
    } catch (const std::runtime_error &e) {
        said = e.what();
    }
    CHECK(said.find("the folder d/ is restated by the C4 ID") != std::string::npos);
}
