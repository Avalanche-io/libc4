// A changeset as core's c4 diff writes it: what PatchDiff and EncodePatch
// write, what a chain that ends in one resolves to, and what it makes of its
// old state.
//
// testdata/changeset-vector is copied byte-identical from c4 core's
// c4m/testdata/changeset-vector. Its README's tables name every row here.

#include <c4/c4m.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

using namespace c4m;

namespace {

const std::filesystem::path vector_dir = C4M_CHANGESET_VECTOR_DIR;

std::string slurp(const std::string &name) {
    std::ifstream in(vector_dir / name, std::ios::binary);
    REQUIRE(in);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

Manifest parse(const std::string &name) { return Manifest::Parse(slurp(name)); }

struct Step {
    const char *from, *to, *changeset, *chain;
};

const std::vector<Step> steps = {
    {"base.c4m", "v2.c4m", "changeset.c4m", "chain.c4m"},
    {"v2.c4m", "v3.c4m", "changeset-v3.c4m", "chain-v3.c4m"},
    {"meta.c4m", "meta-v2.c4m", "changeset-meta.c4m", "chain-meta.c4m"},
};

// The README's round-trip table: a file, and what it re-encodes to.
const std::vector<std::pair<std::string, std::string>> round_trips = {
    {"base.c4m", "base.c4m"},
    {"v2.c4m", "v2.c4m"},
    {"changeset.c4m", "changeset.c4m"},
    {"chain.c4m", "v2.c4m"},
    {"v3.c4m", "v3.c4m"},
    {"changeset-v3.c4m", "changeset-v3.c4m"},
    {"chain-v3.c4m", "v3.c4m"},
    {"meta.c4m", "meta.c4m"},
    {"meta-v2.c4m", "meta-v2.c4m"},
    {"changeset-meta.c4m", "changeset-meta.c4m"},
    {"chain-meta.c4m", "meta-v2.c4m"},
};

} // namespace

TEST_CASE("changeset vector: PatchDiff written with EncodePatch is the changeset", "[c4m][patch][vector]") {
    for (const auto &s : steps) {
        DYNAMIC_SECTION(s.from << " to " << s.to) {
            CHECK(EncodePatch(PatchDiff(parse(s.from), parse(s.to))) == slurp(s.changeset));
        }
    }
}

TEST_CASE("changeset vector: the chain resolves to the new state", "[c4m][patch][vector]") {
    for (const auto &s : steps) {
        DYNAMIC_SECTION(s.chain) {
            const std::string chain = slurp(s.chain);
            REQUIRE(chain == slurp(s.from) + slurp(s.changeset));
            CHECK(Manifest::Parse(chain).Encode() == slurp(s.to));
            CHECK(ResolvePatchChain(DecodePatchChain(chain)).Encode() == slurp(s.to));
        }
    }
}

TEST_CASE("changeset vector: the changeset's patch makes the new state of the old", "[c4m][patch][vector]") {
    for (const auto &s : steps) {
        DYNAMIC_SECTION(s.changeset) {
            CHECK(ApplyPatch(parse(s.from), parse(s.changeset)).Encode() == slurp(s.to));
        }
    }
}

TEST_CASE("changeset vector: every file re-encodes as the README's table says", "[c4m][vector]") {
    std::vector<std::string> files, rows;
    for (const auto &f : std::filesystem::directory_iterator(vector_dir))
        if (f.path().extension() == ".c4m")
            files.push_back(f.path().filename().string());
    for (const auto &r : round_trips) {
        rows.push_back(r.first);
        DYNAMIC_SECTION(r.first) {
            CHECK(parse(r.first).Encode() == slurp(r.second));
        }
    }
    std::sort(files.begin(), files.end());
    std::sort(rows.begin(), rows.end());
    CHECK(files == rows); // no file without a row
}
