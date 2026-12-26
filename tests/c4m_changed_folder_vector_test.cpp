// A directory line a patch adds or changes states the size and C4 ID of what
// the directory holds once the patch is applied, or the patch is refused.
//
// testdata/changed-folder-vector is copied byte-identical from c4 core's
// c4m/testdata/changed-folder-vector: one tree and a patch to it per case,
// and what a reader resolves it to (resolved.c4m) or the directory its
// refusal names (refused.txt).
//
// Through 1.0.28 libc4 applied every one of them.

#include <c4/c4m.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

// The clock Merge reads, once per call, for the time of the directories it
// changes; internal, set here.
namespace c4m { namespace detail { extern int64_t (*mergeNow)(); } }

using namespace c4m;

namespace {

const std::filesystem::path vector_dir = C4M_CHANGED_FOLDER_VECTOR_DIR;

std::string slurp(const std::filesystem::path &p) {
    std::ifstream in(p, std::ios::binary);
    REQUIRE(in);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

// f throws std::runtime_error naming dir by its full path, and what it says
// holds each of has.
void refuses(const std::string &dir, const std::function<void()> &f, const std::vector<std::string> &has = {}) {
    std::string said;
    try {
        f();
    } catch (const std::runtime_error &e) {
        said = e.what();
    }
    INFO("said: " << said);
    CHECK(said.find("the folder " + dir + " states size ") != std::string::npos);
    for (const auto &h : has)
        CHECK(said.find(h) != std::string::npos);
}

const std::vector<std::string> resolved_cases = {"null-size", "right"};
const std::vector<std::string> refused_cases = {"added-wrong-id", "added-wrong-size", "wrong-id", "wrong-id-below",
                                                "wrong-size"};

int64_t clock_now = 1700000000;
int64_t testClock() { return clock_now; }

// The manifest with path's line altered.
Manifest altered(const Manifest &m, const std::string &path, const std::function<void(Entry &)> &alter) {
    Manifest out;
    const Entry *at = m.GetEntry(path);
    REQUIRE(at != nullptr);
    for (const auto &e : m.Entries()) {
        Entry copy = e;
        if (&e == at)
            alter(copy);
        out.AddEntry(copy);
    }
    return out;
}

// A tree of up to three levels: each of five names is absent, a file or a
// directory in each directory. Every directory states what it holds.
Manifest randomTree(std::mt19937 &rng) {
    Manifest m;
    std::function<void(int)> fill = [&](int depth) {
        for (const char *name : {"a", "b", "c d", "f10", "f9"}) {
            const auto kind = rng() % 8;
            Entry e;
            e.name = name;
            e.depth = depth;
            e.timestamp = 1700000000 + static_cast<int64_t>(rng() % 2) * 60;
            if (kind < 3)
                continue;
            if (kind < 6 || depth == 3) {
                e.mode = rng() % 4 ? 0644 : 0755;
                e.id = c4::ID::Identify(std::to_string(rng() % 3));
                e.size = rng() % 40 ? 1 : NullSize; // its directories' sizes are null then
                m.AddEntry(e);
                continue;
            }
            e.name += "/";
            e.mode = ModeDir | 0755;
            e.id = c4::ID::Identify(std::string_view("")); // derived below when it lists anything
            m.AddEntry(e);
            fill(depth + 1);
        }
    };
    fill(0);
    clock_now = 1700000000 + static_cast<int64_t>(rng() % 3) * 60;
    return Merge(Manifest(), m, Manifest()).merged; // states each directory
}

} // namespace

TEST_CASE("the changed-folder vector has every case", "[c4m][patch][vector]") {
    std::vector<std::string> refused, resolved;
    for (const auto &d : std::filesystem::directory_iterator(vector_dir)) {
        if (!d.is_directory())
            continue;
        bool is_refused = std::filesystem::exists(d.path() / "refused.txt");
        CHECK(is_refused != std::filesystem::exists(d.path() / "resolved.c4m"));
        (is_refused ? refused : resolved).push_back(d.path().filename().string());
    }
    std::sort(refused.begin(), refused.end());
    std::sort(resolved.begin(), resolved.end());
    CHECK(refused == refused_cases);
    CHECK(resolved == resolved_cases);
}

TEST_CASE("changed-folder vector: a right patch resolves, byte for byte", "[c4m][patch][vector]") {
    for (const auto &name : resolved_cases) {
        DYNAMIC_SECTION(name) {
            const std::string chain = slurp(vector_dir / name / "chain.c4m");
            const std::string want = slurp(vector_dir / name / "resolved.c4m");
            CHECK(Manifest::Parse(chain).Encode() == want);
            CHECK(ResolvePatchChain(DecodePatchChain(chain)).Encode() == want);
        }
    }
}

TEST_CASE("changed-folder vector: a wrong directory line is refused, naming it", "[c4m][patch][vector]") {
    for (const auto &name : refused_cases) {
        DYNAMIC_SECTION(name) {
            const std::string chain = slurp(vector_dir / name / "chain.c4m");
            std::string dir = slurp(vector_dir / name / "refused.txt");
            REQUIRE(!dir.empty());
            dir.pop_back(); // the newline
            refuses(dir, [&] { (void)Manifest::Parse(chain); });
            refuses(dir, [&] { (void)ResolvePatchChain(DecodePatchChain(chain)); });
        }
    }
}

TEST_CASE("ApplyPatch checks the directory lines of a patch", "[c4m][patch]") {
    const auto sections = DecodePatchChain(slurp(vector_dir / "right" / "chain.c4m"));
    REQUIRE(sections.size() == 2);
    Manifest base, patch;
    for (const auto &e : sections[0].entries)
        base.AddEntry(e);
    for (const auto &e : sections[1].entries)
        patch.AddEntry(e);
    const std::string want = slurp(vector_dir / "right" / "resolved.c4m");
    REQUIRE(ApplyPatch(base, patch).Encode() == want);

    const Entry sub = *patch.GetEntry("sub/");
    const c4::ID other = c4::ID::Identify(std::string_view("another folder"));
    const std::string found = "gives size " + std::to_string(sub.size) + " and C4 ID " + sub.id.String();
    refuses("sub/", [&] { (void)ApplyPatch(base, altered(patch, "sub/", [](Entry &e) { e.size++; })); },
            {"states size " + std::to_string(sub.size + 1), found});
    refuses("sub/", [&] { (void)ApplyPatch(base, altered(patch, "sub/", [&](Entry &e) { e.id = other; })); },
            {"and C4 ID " + other.String(), found});

    // One with a null C4 ID says nothing to check.
    auto unstated = altered(patch, "sub/", [](Entry &e) { e.id = c4::ID(); });
    CHECK(ApplyPatch(base, unstated).GetEntry("sub/deep/c.txt") != nullptr);
    // One restated as the base has it is context, whatever it states.
    auto same = altered(patch, "sub/", [&](Entry &e) { e = *base.GetEntry("sub/"); });
    CHECK(ApplyPatch(base, same).GetEntry("sub/deep/c.txt") != nullptr);
}

TEST_CASE("what PatchDiff writes passes ApplyPatch's check", "[c4m][patch]") {
    auto was = detail::mergeNow;
    detail::mergeNow = testClock;
    std::mt19937 rng(20261226); // the same trees on every run
    int patches = 0, wrong = 0;
    std::string first;
    for (int i = 0; i < 2000; i++) {
        auto a = randomTree(rng), b = randomTree(rng);
        a.SortEntries();
        b.SortEntries();
        const auto pr = PatchDiff(a, b);
        if (pr.IsEmpty())
            continue; // no section to read
        patches++;
        std::string got;
        try {
            got = ApplyPatch(a, pr.patch).Encode();
            // A chain from the empty tree opens with its base, not a section.
            if (got == b.Encode() && a.EntryCount() > 0)
                got = Manifest::Parse(a.Encode() + EncodePatch(pr)).Encode();
        } catch (const std::runtime_error &e) {
            got = e.what();
        }
        if (got != b.Encode() && wrong++ == 0)
            first = "from:\n" + a.Encode() + "to:\n" + b.Encode() + "got:\n" + got;
    }
    detail::mergeNow = was;
    INFO(first);
    CHECK(wrong == 0);
    CHECK(patches > 1900);
}
