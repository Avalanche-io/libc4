// MoveEntry puts an entry, with all it holds, where it is sent, and
// RemoveEntry takes everything under a directory. A directory either leaves
// with nothing in it is stated as an empty directory, and neither adds to a
// directory given as one line. The Go reference's move_entry_test.go.
//
// Through 1.0.28 MoveEntry changed the entry's depth and left it where it
// was among the entries, so it stayed in its directory or went into
// whichever one came before it.

#include <c4/c4m.hpp>

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

using namespace c4m;

namespace {

// top, a/{f, g}, b/{h, deep/{i}}, c/{j}, each directory's size and C4 ID
// derived from what it holds.
Manifest moveTree() {
    Manifest m;
    auto add = [&](const char *name, int depth) {
        Entry e;
        e.name = name;
        e.depth = depth;
        e.timestamp = 1700000000;
        if (e.name.back() == '/') {
            e.mode = ModeDir | 0755;
            e.size = NullSize;
        } else {
            e.mode = 0644;
            e.size = 1;
            e.id = c4::ID::Identify(e.name);
        }
        m.AddEntry(e);
    };
    add("top", 0);
    add("a/", 0);
    add("f", 1);
    add("g", 1);
    add("b/", 0);
    add("h", 1);
    add("deep/", 1);
    add("i", 2);
    add("c/", 0);
    add("j", 1);
    return Merge(Manifest(), m, Manifest()).merged; // states each directory
}

Manifest oneLevel(const Manifest &m) {
    Manifest out;
    for (const Entry *e : m.Root())
        out.AddEntry(*e);
    return out;
}

bool starts(const std::string &s, const std::string &with) { return s.compare(0, with.size(), with) == 0; }

const c4::ID empty_listing = c4::ID::Identify(std::string_view(""));

void isEmpty(const Manifest &m, const std::string &dir) {
    const Entry *e = m.GetEntry(dir);
    REQUIRE(e != nullptr);
    CHECK(e->size == 0);
    CHECK(e->id == empty_listing);
}

} // namespace

TEST_CASE("MoveEntry puts each entry where it is sent", "[c4m][tree][move]") {
    // Every entry moved to every directory it can go to, and to the root: it
    // is there, with all it holds, and nothing else has moved.
    const auto all = moveTree().PathList();
    std::vector<std::string> dirs = {""}; // the root
    for (const auto &p : all)
        if (p.back() == '/')
            dirs.push_back(p);
    for (const auto &from : all) {
        for (const auto &to : dirs) {
            if (starts(to, from))
                continue; // into itself
            auto m = moveTree();
            const bool dir = from.back() == '/';
            const std::string name = dir ? "new/" : "new";
            std::vector<std::string> want;
            for (const auto &p : all)
                want.push_back(p == from || (dir && starts(p, from)) ? to + name + p.substr(from.size()) : p);
            std::sort(want.begin(), want.end());
            m.MoveEntry(m.GetEntry(from), to.empty() ? nullptr : m.GetEntry(to), name);
            INFO(from << " to \"" << to << "\"");
            CHECK(m.PathList() == want);
            CHECK(Manifest::Parse(m.Encode()).PathList() == want);
        }
    }
}

TEST_CASE("taking the last entry leaves an empty directory", "[c4m][tree][move]") {
    auto m = moveTree();
    m.MoveEntry(m.GetEntry("c/j"), m.GetEntry("a/"), "j");
    isEmpty(m, "c/");
    m = moveTree();
    m.MoveEntry(m.GetEntry("b/deep/i"), nullptr, "0"); // sorts ahead of the directory it leaves
    isEmpty(m, "b/deep/");
    m = moveTree();
    m.RemoveEntry(m.GetEntry("c/j"));
    isEmpty(m, "c/");

    // Renamed in place, or with others left, the directory isn't empty.
    m = moveTree();
    const c4::ID was = m.GetEntry("c/")->id;
    m.MoveEntry(m.GetEntry("c/j"), m.GetEntry("c/"), "k");
    CHECK(m.GetEntry("c/")->id == was);
    CHECK(m.GetEntry("c/k") != nullptr);
    m.RemoveEntry(m.GetEntry("a/f"));
    CHECK(m.GetEntry("a/")->id == moveTree().GetEntry("a/")->id);

    // One whose C4 ID is null stated nothing to begin with.
    Manifest unstated;
    Entry d = *moveTree().GetEntry("c/");
    d.id = c4::ID();
    d.size = NullSize;
    unstated.AddEntry(d);
    unstated.AddEntry(*moveTree().GetEntry("c/j"));
    unstated.RemoveEntry(unstated.GetEntry("c/j"));
    CHECK(unstated.GetEntry("c/")->id.IsNil());
    CHECK(unstated.GetEntry("c/")->size == NullSize);
}

TEST_CASE("RemoveEntry removes what a directory holds", "[c4m][tree][move]") {
    auto m = moveTree();
    m.RemoveEntry(m.GetEntry("b/"));
    const std::vector<std::string> want = {"a/", "a/f", "a/g", "c/", "c/j", "top"};
    CHECK(m.PathList() == want);
    // An entry of another manifest is not one of m's.
    auto other = moveTree();
    m.RemoveEntry(other.GetEntry("top"));
    m.MoveEntry(other.GetEntry("top"), nullptr, "x");
    m.MoveEntry(m.GetEntry("top"), other.GetEntry("a/"), "x");
    CHECK(m.PathList() == want);
}

TEST_CASE("MoveEntry refuses a directory given as one line, and a directory's own inside", "[c4m][tree][move]") {
    auto refused = [](Manifest &m, const char *from, const char *to, const std::string &says) {
        const std::string before = m.Encode();
        std::string said;
        try {
            m.MoveEntry(m.GetEntry(from), m.GetEntry(to), "x/");
        } catch (const std::runtime_error &e) {
            said = e.what();
        }
        INFO("said: " << said);
        CHECK(said.find(says) != std::string::npos);
        CHECK(m.Encode() == before);
    };
    auto one = oneLevel(moveTree());
    refused(one, "top", "a/", "unresolved external base: the folder a/ ");
    auto m = moveTree();
    refused(m, "b/", "b/", "b/ can't be moved into itself");
    refused(m, "b/", "b/deep/", "b/ can't be moved into itself");

    // The directory itself can move, line and all.
    const Entry line = *one.GetEntry("a/");
    one.MoveEntry(one.GetEntry("a/"), nullptr, "z/");
    REQUIRE(one.GetEntry("z/") != nullptr);
    CHECK(one.GetEntry("z/")->id == line.id);
    CHECK(one.GetEntry("z/")->size == line.size);

    // An empty directory is listed in full.
    m.RemoveEntry(m.GetEntry("c/j"));
    m.MoveEntry(m.GetEntry("top"), m.GetEntry("c/"), "top");
    CHECK(m.GetEntry("c/top") != nullptr);
}

TEST_CASE("MoveEntry refuses a taken name", "[c4m][tree][move]") {
    // One of two entries by one name would be lost when the manifest is
    // sorted, with nothing said.
    struct Case {
        const char *from, *to, *name;
    };
    for (const Case &c : {Case{"c/j", "a/", "f"},      // a file onto a file
                          Case{"b/", "", "a/"},        // a directory onto a directory
                          Case{"b/deep/", "a/", "f/"}, // a directory onto a file
                          Case{"top", "", "a"},        // a file onto a directory
                          Case{"a/f", "a/", "g"}}) {   // in one directory
        auto m = moveTree();
        const std::string before = m.Encode();
        std::string said;
        try {
            m.MoveEntry(m.GetEntry(c.from), m.GetEntry(c.to), c.name);
        } catch (const std::runtime_error &e) {
            said = e.what();
        }
        INFO(c.from << " to \"" << c.to << "\" as " << c.name << ", said: " << said);
        CHECK(said.find("that name is taken; remove what is there first") != std::string::npos);
        CHECK(m.Encode() == before);
    }
    // Its own name, where it is, is not taken.
    auto m = moveTree();
    m.MoveEntry(m.GetEntry("a/f"), m.GetEntry("a/"), "f");
    CHECK(m.Encode() == moveTree().Encode());
}

TEST_CASE("neither mutator touches a patch over a base", "[c4m][tree][move][fragment]") {
    // A patch over a base lists only what it changes, so a directory with
    // nothing listed is neither empty nor out of sight there. The Go
    // reference edits one and keeps such a directory's line; libc4 refuses
    // both calls on a fragment, naming the base, and leaves it as it was.
    const c4::ID base = c4::ID::Identify(std::string_view("a base"));
    auto one = oneLevel(moveTree());
    one.SetBase(base);
    auto listed = moveTree();
    listed.SetBase(base);
    auto refused = [&](Manifest &m, auto &&f) {
        const std::string before = m.Encode();
        std::string said;
        try {
            f();
        } catch (const std::runtime_error &e) {
            said = e.what();
        }
        CHECK(said.find("unresolved external base " + base.String()) != std::string::npos);
        CHECK(m.Encode() == before);
    };
    auto at = [](const Manifest &m, const char *path) { return EntryPaths(m.Entries()).at(path); };
    refused(one, [&] { one.MoveEntry(at(one, "top"), at(one, "a/"), "top"); });
    refused(listed, [&] { listed.MoveEntry(at(listed, "c/j"), nullptr, "j"); });
    refused(listed, [&] { listed.RemoveEntry(at(listed, "c/j")); });
}

TEST_CASE("Diff matches entries by full path", "[c4m][diff]") {
    // f is in a/ and in b/; b/f alone differs. Matched by bare name, as
    // through 1.0.28, one f stood for both.
    auto tree = [](const char *b_content) {
        Manifest m;
        for (const char *dir : {"a/", "b/"}) {
            Entry d;
            d.name = dir;
            d.mode = ModeDir | 0755;
            d.size = NullSize;
            m.AddEntry(d);
            Entry f;
            f.name = "f";
            f.mode = 0644;
            f.size = 1;
            f.depth = 1;
            f.id = c4::ID::Identify(std::string_view(dir[0] == 'b' ? b_content : "one"));
            m.AddEntry(f);
        }
        return Merge(Manifest(), m, Manifest()).merged;
    };
    auto names = [](const Manifest &m) {
        std::vector<std::string> out;
        for (const auto &e : m.Entries())
            out.push_back(e.name);
        return out;
    };
    using Names = std::vector<std::string>;
    auto x = tree("one"), y = tree("two");
    auto d = Diff(x, y);
    CHECK(names(d.modified) == Names{"b/", "f"});
    CHECK(names(d.same) == Names{"a/", "f"});
    CHECK(d.added.EntryCount() == 0);
    CHECK(d.removed.EntryCount() == 0);
    CHECK(names(Diff(x, x).same) == Names{"a/", "f", "b/", "f"});

    // An entry another directory still has a namesake of is removed, and added.
    auto less = tree("one");
    less.RemoveEntry(less.GetEntry("b/f"));
    CHECK(names(Diff(x, less).removed) == Names{"f"});
    CHECK(names(Diff(less, x).added) == Names{"f"});

    // Both files changed: neither displaces the other, though b/ is in
    // neither's part.
    Manifest z;
    for (Entry e : x.Entries()) {
        if (e.name == "f")
            e.id = c4::ID::Identify(std::string_view("three"));
        if (e.name == "a/")
            e.mode = ModeDir | 0700;
        z.AddEntry(e);
    }
    CHECK(names(Diff(x, z).modified) == Names{"a/", "f", "f"});
}
