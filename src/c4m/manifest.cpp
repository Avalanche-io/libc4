// SPDX-License-Identifier: Apache-2.0
// C4M manifest: tree index, navigation, sorting, validation, ID computation.

#include "c4/c4m.hpp"
#include "derive_dirs.hpp"
#include "entry_line.hpp"
#include "fragment.hpp"
#include "range_data.hpp"

#include <algorithm>
#include <cstddef>
#include <ctime>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace c4m {

using detail::isPathName;
using detail::requireWhole;

// requireWhole is the one guard for a fragment: a c4m whose first line names
// a base is a patch over that base and describes no tree by itself (the
// maintainer's ruling of 2026-12-16; the c4m specification, "First-Line
// Bare C4 ID (External Base Reference)"). Every public function that reads
// the entries as a tree calls it first. Through 1.0.27 each of them
// took the section for the whole tree.
void detail::requireWhole(const Manifest &m, const char *what) {
    if (m.Base().IsNil())
        return;
    throw std::runtime_error(std::string("c4m: unresolved external base ") + m.Base().String() +
                             ": this c4m is a fragment (a patch over that base, not a whole tree), and " +
                             what + " reads a whole tree; make it whole first with ApplyPatch(base, fragment)");
}

// The C4 ID of an empty directory's listing, which is empty text.
static const c4::ID &emptyListingID() {
    static const c4::ID id = c4::ID::Identify(std::string_view(""));
    return id;
}

bool detail::carriedByRef(const std::vector<Entry> &entries, const Entry &e) {
    if (!e.IsDir() || e.id.IsNil() || e.id == emptyListingID())
        return false;
    const auto next = static_cast<size_t>(&e - entries.data()) + 1;
    return next >= entries.size() || entries[next].depth <= e.depth;
}

// --------------------------------------------------------------------
// globMatch: simple glob supporting * and ?
// --------------------------------------------------------------------
static bool globMatch(const std::string &pattern, const std::string &str) {
    size_t pi = 0, si = 0;
    size_t starP = std::string::npos, starS = 0;
    while (si < str.size()) {
        if (pi < pattern.size() && (pattern[pi] == '?' || pattern[pi] == str[si])) {
            pi++;
            si++;
        } else if (pi < pattern.size() && pattern[pi] == '*') {
            starP = pi++;
            starS = si;
        } else if (starP != std::string::npos) {
            pi = starP + 1;
            si = ++starS;
        } else {
            return false;
        }
    }
    while (pi < pattern.size() && pattern[pi] == '*')
        pi++;
    return pi == pattern.size();
}

// ====================================================================
// AllEntries
// ====================================================================

std::vector<const Entry *> Manifest::AllEntries() const {
    std::vector<const Entry *> result;
    result.reserve(entries_.size());
    for (const auto &e : entries_)
        result.push_back(&e);
    return result;
}

// ====================================================================
// Tree Index
// ====================================================================

void Manifest::invalidateIndex() {
    index_.reset();
}

void Manifest::InvalidateIndex() {
    invalidateIndex();
}

const TreeIndex &Manifest::ensureIndex() const {
    if (index_)
        return *index_;

    auto idx = std::make_unique<TreeIndex>();

    // Pass 1: bare-name index and root entries.
    for (const auto &e : entries_) {
        idx->by_name[e.name] = &e;
        if (e.depth == 0)
            idx->root.push_back(&e);
    }

    // Pass 2: parent-child relationships.
    for (size_t i = 0; i < entries_.size(); i++) {
        const Entry *e = &entries_[i];
        if (e->depth == 0)
            continue;
        for (size_t j = i; j-- > 0;) {
            const Entry *candidate = &entries_[j];
            if (candidate->depth == e->depth - 1 && candidate->IsDir()) {
                idx->parent[e] = candidate;
                idx->children[candidate].push_back(e);
                break;
            }
            if (candidate->depth < e->depth - 1)
                break;
        }
    }

    // Pass 3: compute full paths from parent chain.
    for (const auto &e : entries_) {
        const Entry *cur = &e;
        std::vector<std::string> parts;
        while (cur) {
            parts.push_back(cur->name);
            auto it = idx->parent.find(cur);
            cur = (it != idx->parent.end()) ? it->second : nullptr;
        }
        std::string fullPath;
        for (auto rit = parts.rbegin(); rit != parts.rend(); ++rit)
            fullPath += *rit;
        idx->by_path[fullPath] = &e;
        idx->path_of[&e] = fullPath;
    }

    index_ = std::move(idx);
    return *index_;
}

// ====================================================================
// Navigation
// ====================================================================

const Entry *Manifest::GetEntry(const std::string &path) const {
    requireWhole(*this, "GetEntry");
    const auto &idx = ensureIndex();
    auto it = idx.by_path.find(path);
    return (it != idx.by_path.end()) ? it->second : nullptr;
}

const Entry *Manifest::GetEntryByName(const std::string &name) const {
    requireWhole(*this, "GetEntryByName");
    const auto &idx = ensureIndex();
    auto it = idx.by_name.find(name);
    return (it != idx.by_name.end()) ? it->second : nullptr;
}

std::string Manifest::EntryPath(const Entry *e) const {
    requireWhole(*this, "EntryPath");
    if (!e)
        return "";
    const auto &idx = ensureIndex();
    auto it = idx.path_of.find(e);
    return (it != idx.path_of.end()) ? it->second : "";
}

std::vector<const Entry *> Manifest::Children(const Entry *e) const {
    requireWhole(*this, "Children");
    if (!e || !e->IsDir())
        return {};
    const auto &idx = ensureIndex();
    auto it = idx.children.find(e);
    return (it != idx.children.end()) ? it->second : std::vector<const Entry *>{};
}

const Entry *Manifest::Parent(const Entry *e) const {
    requireWhole(*this, "Parent");
    if (!e || e->depth == 0)
        return nullptr;
    const auto &idx = ensureIndex();
    auto it = idx.parent.find(e);
    return (it != idx.parent.end()) ? it->second : nullptr;
}

std::vector<const Entry *> Manifest::Siblings(const Entry *e) const {
    requireWhole(*this, "Siblings");
    if (!e)
        return {};
    const auto &idx = ensureIndex();
    auto pit = idx.parent.find(e);
    const Entry *par = (pit != idx.parent.end()) ? pit->second : nullptr;

    std::vector<const Entry *> result;
    if (!par) {
        for (const Entry *r : idx.root) {
            if (r != e)
                result.push_back(r);
        }
    } else {
        auto cit = idx.children.find(par);
        if (cit != idx.children.end()) {
            for (const Entry *c : cit->second) {
                if (c != e)
                    result.push_back(c);
            }
        }
    }
    return result;
}

std::vector<const Entry *> Manifest::Ancestors(const Entry *e) const {
    requireWhole(*this, "Ancestors");
    if (!e || e->depth == 0)
        return {};
    const auto &idx = ensureIndex();
    std::vector<const Entry *> result;
    auto it = idx.parent.find(e);
    while (it != idx.parent.end()) {
        result.push_back(it->second);
        it = idx.parent.find(it->second);
    }
    return result;
}

std::vector<const Entry *> Manifest::Descendants(const Entry *e) const {
    requireWhole(*this, "Descendants");
    if (!e || !e->IsDir())
        return {};
    const auto &idx = ensureIndex();
    std::vector<const Entry *> result;
    std::function<void(const Entry *)> collect = [&](const Entry *parent) {
        auto it = idx.children.find(parent);
        if (it == idx.children.end())
            return;
        for (const Entry *child : it->second) {
            result.push_back(child);
            if (child->IsDir())
                collect(child);
        }
    };
    collect(e);
    return result;
}

std::vector<const Entry *> Manifest::Root() const {
    requireWhole(*this, "Root");
    const auto &idx = ensureIndex();
    return idx.root;
}

std::vector<const Entry *> Manifest::GetEntriesAtDepth(int depth) const {
    requireWhole(*this, "GetEntriesAtDepth");
    std::vector<const Entry *> result;
    for (const auto &e : entries_) {
        if (e.depth == depth)
            result.push_back(&e);
    }
    return result;
}

std::vector<std::string> Manifest::PathList() const {
    requireWhole(*this, "PathList");
    const auto &idx = ensureIndex();
    std::vector<std::string> paths;
    paths.reserve(entries_.size());
    for (const auto &e : entries_) {
        auto it = idx.path_of.find(&e);
        if (it != idx.path_of.end())
            paths.push_back(it->second);
    }
    std::sort(paths.begin(), paths.end());
    return paths;
}

// ====================================================================
// Mutators
// ====================================================================

void Manifest::AddEntry(Entry e) {
    entries_.push_back(std::move(e));
    invalidateIndex();
}

// indexIn is where e is in entries, by identity, or entries.size().
static size_t indexIn(const std::vector<Entry> &entries, const Entry *e) {
    size_t i = 0;
    while (i < entries.size() && &entries[i] != e)
        i++;
    return i;
}

// blockEnd is one past the last entry under the one at index at.
static size_t blockEnd(const std::vector<Entry> &entries, size_t at) {
    size_t end = at + 1;
    while (end < entries.size() && entries[end].depth > entries[at].depth)
        end++;
    return end;
}

// stateIfEmptied gives the directory at index at, which something was taken
// out of, an empty directory's size and C4 ID when nothing is left in it.
// One whose C4 ID is null keeps its line: it stated nothing to begin with.
static void stateIfEmptied(std::vector<Entry> &entries, size_t at) {
    Entry &dir = entries[at];
    if (dir.id.IsNil() || blockEnd(entries, at) > at + 1)
        return;
    dir.size = 0;
    dir.id = emptyListingID();
}

void Manifest::RemoveEntry(const Entry *e) {
    requireWhole(*this, "RemoveEntry");
    const size_t at = indexIn(entries_, e);
    if (at == entries_.size())
        return;
    const Entry *parent = Parent(e);
    const size_t parent_at = parent ? indexIn(entries_, parent) : 0;
    const auto first = entries_.begin();
    entries_.erase(first + static_cast<std::ptrdiff_t>(at),
                   first + static_cast<std::ptrdiff_t>(blockEnd(entries_, at)));
    if (parent)
        stateIfEmptied(entries_, parent_at); // ahead of e, so where it was
    invalidateIndex();
}

// sameName reports whether two names clash in one directory: a file f and a
// directory f/ do.
static bool sameName(std::string_view a, std::string_view b) {
    if (!a.empty() && a.back() == '/')
        a.remove_suffix(1);
    if (!b.empty() && b.back() == '/')
        b.remove_suffix(1);
    return a == b;
}

void Manifest::MoveEntry(const Entry *e, const Entry *new_parent,
                          const std::string &new_name) {
    requireWhole(*this, "MoveEntry");
    const size_t at = indexIn(entries_, e);
    const size_t to = new_parent ? indexIn(entries_, new_parent) : 0;
    if (at == entries_.size() || to == entries_.size())
        return;
    const size_t end = blockEnd(entries_, at);
    if (new_parent) {
        if (detail::carriedByRef(entries_, *new_parent))
            throw std::runtime_error("c4m: unresolved external base: the folder " + EntryPath(new_parent) +
                                     " is carried by reference (C4 ID " + new_parent->id.String() +
                                     "): what it holds is needed to add to it; describe it in full first (c4 cat -r)");
        if (to >= at && to < end)
            throw std::runtime_error("c4m: " + EntryPath(e) + " can't be moved into itself");
    }
    for (const Entry *x : new_parent ? Children(new_parent) : Root()) {
        if (x != e && sameName(x->name, new_name))
            throw std::runtime_error("c4m: " + EntryPath(e) + " can't be moved to " + EntryPath(x) +
                                     ": that name is taken; remove what is there first");
    }

    // Built beside entries_, which e, new_parent and new_name may point into.
    const Entry *old_parent = Parent(e);
    const int delta = (new_parent ? new_parent->depth + 1 : 0) - e->depth;
    std::vector<Entry> moved;
    moved.reserve(entries_.size());
    auto place = [&] {
        for (size_t i = at; i < end; i++) {
            moved.push_back(entries_[i]);
            moved.back().depth += delta;
            if (i == at)
                moved.back().name = new_name;
        }
    };
    // Directly under its new parent's line; the sort puts it in order.
    if (!new_parent)
        place();
    size_t old_parent_at = 0;
    for (size_t i = 0; i < entries_.size(); i++) {
        if (i >= at && i < end)
            continue;
        if (&entries_[i] == old_parent)
            old_parent_at = moved.size();
        moved.push_back(entries_[i]);
        if (new_parent && i == to)
            place();
    }
    if (old_parent)
        stateIfEmptied(moved, old_parent_at);
    entries_ = std::move(moved);
    invalidateIndex();
    SortEntries();
}

// ====================================================================
// Copy
// ====================================================================

Manifest Manifest::Copy() const {
    Manifest cp;
    cp.version_ = version_;
    cp.base_ = base_;
    cp.entries_ = entries_;
    cp.range_data_ = range_data_;
    return cp;
}

// ====================================================================
// Canonicalize
// ====================================================================

// Canonicalize resolves each null directory size from the directory's
// children, deepest first. A directory's timestamp is never touched: it is
// the directory's own modification time, never derived from its contents,
// so a null one stays null (the maintainer, 2026-11-24; c4 core #226).
// Through 1.0.26 a null directory timestamp was filled with the newest time
// among its children.
void Manifest::Canonicalize() {
    requireWhole(*this, "Canonicalize");
    for (auto it = entries_.rbegin(); it != entries_.rend(); ++it) {
        Entry &entry = *it;
        if (!entry.IsDir() || entry.size >= 0)
            continue;

        auto dir_idx = static_cast<size_t>(&entry - &entries_[0]);
        std::vector<const Entry *> kids;
        for (size_t j = dir_idx + 1; j < entries_.size(); j++) {
            if (entries_[j].depth == entry.depth + 1)
                kids.push_back(&entries_[j]);
            else if (entries_[j].depth <= entry.depth)
                break;
        }

        // A directory with no listed children is empty (size 0) only when
        // its ID says so: an empty listing hashes to the empty-content ID.
        // A childless directory with no ID is one nobody read (a
        // hand-written line, or another tool's output): its size stays
        // null, because 0 beside no ID would assert an emptiness nobody
        // saw. A childless directory with any other ID is collapsed: its
        // listing lives under that ID, not here, so its size cannot be
        // derived and stays null. Through 1.0.26 every childless directory
        // gave 0, an invented value ComputeC4ID then hashed (childless-dir
        // vector).
        if (kids.empty()) {
            if (entry.size < 0 && entry.id == emptyListingID())
                entry.size = 0;
            continue;
        }

        if (entry.size < 0) {
            int64_t total = 0;
            bool has_null = false;
            for (const Entry *k : kids) {
                if (k->size < 0) { has_null = true; break; }
                total += k->size;
            }
            if (!has_null) {
                // Add byte length of the directory's canonical c4m content
                for (const Entry *k : kids) {
                    total += static_cast<int64_t>(k->Canonical().size()) + 1; // +1 for '\n'
                }
            }
            entry.size = has_null ? -1 : total;
        }
    }
}

// ====================================================================
// ComputeC4ID
// ====================================================================

// A manifest holding a name the format forbids, at any depth, has no C4 ID:
// no conforming c4m text exists to hash. It gets the nil ID, the format's
// "unavailable", as in Go.
c4::ID Manifest::ComputeC4ID() const {
    requireWhole(*this, "ComputeC4ID");
    for (const auto &e : entries_) {
        if (isPathName(e.name))
            return c4::ID();
    }
    Manifest copy = Copy();
    copy.Canonicalize();
    copy.SortEntries();

    std::string canonical;
    for (const auto &entry : copy.entries_) {
        if (entry.depth == 0) {
            canonical += entry.Canonical();
            canonical += '\n';
        }
    }
    // An empty listing is known to be empty, not unknown: its C4 ID is the
    // C4 ID of its empty canonical text, as in every other implementation
    // (empty-tree vector). The nil ID here made a patch from the empty tree
    // name a base no other implementation could match.
    return c4::ID::Identify(canonical);
}

c4::ID Manifest::RootID() const {
    requireWhole(*this, "RootID");
    return ComputeC4ID();
}

// ====================================================================
// SortEntries
// ====================================================================

void Manifest::SortEntries() {
    if (entries_.empty())
        return;

    std::vector<Entry> result;
    result.reserve(entries_.size());
    std::vector<bool> used(entries_.size(), false);

    std::function<void(int, int)> processLevel;
    processLevel = [&](int parent_idx, int parent_depth) {
        int child_depth = parent_depth + 1;
        size_t start_idx = (parent_idx < 0) ? 0 : static_cast<size_t>(parent_idx + 1);
        if (parent_idx < 0)
            child_depth = 0;

        struct Child { size_t index; const Entry *entry; };
        std::vector<Child> children;

        for (size_t i = start_idx; i < entries_.size(); i++) {
            if (used[i]) continue;
            const auto &entry = entries_[i];
            if (entry.depth < child_depth) break;
            if (entry.depth > child_depth) continue;
            children.push_back({i, &entry});
        }

        // Deduplicate siblings by name (last occurrence wins).
        {
            std::unordered_map<std::string, size_t> seen;
            std::vector<Child> deduped;
            for (auto &c : children) {
                auto it = seen.find(c.entry->name);
                if (it != seen.end()) {
                    used[deduped[it->second].index] = true;
                    deduped[it->second] = c;
                } else {
                    seen[c.entry->name] = deduped.size();
                    deduped.push_back(c);
                }
            }
            children = std::move(deduped);
        }

        std::sort(children.begin(), children.end(), [](const Child &a, const Child &b) {
            bool a_dir = a.entry->IsDir();
            bool b_dir = b.entry->IsDir();
            if (a_dir != b_dir) return !a_dir;
            return NaturalLess(a.entry->name, b.entry->name);
        });

        for (const auto &child : children) {
            used[child.index] = true;
            result.push_back(entries_[child.index]);
            if (entries_[child.index].IsDir())
                processLevel(static_cast<int>(child.index), entries_[child.index].depth);
        }
    };

    processLevel(-1, -1);

    for (size_t i = 0; i < entries_.size(); i++) {
        if (!used[i])
            result.push_back(entries_[i]);
    }

    entries_ = std::move(result);
    invalidateIndex();
}

// ====================================================================
// Validate
// ====================================================================

void Manifest::Validate() const {
    if (version_.empty())
        throw std::runtime_error("c4m: missing version");

    std::unordered_set<std::string> seen;
    std::vector<std::string> dirStack;

    for (const auto &e : entries_) {
        if (e.name.empty())
            throw std::runtime_error("c4m: empty name");
        if (isPathName(e.name))
            throw std::runtime_error("c4m: path traversal: " + e.name);

        if (static_cast<int>(dirStack.size()) > e.depth)
            dirStack.resize(static_cast<size_t>(e.depth));

        std::string fullPath;
        for (const auto &part : dirStack)
            fullPath += part;
        fullPath += e.name;

        if (seen.count(fullPath))
            throw std::runtime_error("c4m: duplicate path: " + fullPath);
        seen.insert(fullPath);

        if (e.IsDir()) {
            while (static_cast<int>(dirStack.size()) <= e.depth)
                dirStack.emplace_back();
            dirStack[static_cast<size_t>(e.depth)] = e.name;
        }
    }
    // A fragment is well formed and still not a whole tree: Validate says
    // so, naming the base, rather than passing it. Through 1.0.27 it passed.
    requireWhole(*this, "Validate");
}

// ====================================================================
// Filtering
// ====================================================================

namespace detail {

void deriveDirs(std::vector<Entry> &entries,
                const std::vector<std::pair<size_t, c4::ID>> &dirs,
                const std::function<int64_t(size_t)> &changedTime)
{
    // Deepest first, so each listing is read with its children's final
    // lines; a directory's time doesn't enter its own C4 ID, only its
    // parent's, so it is set once its C4 ID is known.
    std::vector<size_t> order(dirs.size());
    for (size_t k = 0; k < order.size(); k++)
        order[k] = k;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return entries[dirs[a].first].depth > entries[dirs[b].first].depth;
    });
    for (size_t k : order) {
        size_t i = dirs[k].first;
        Entry &dir = entries[i];
        Manifest listing;
        int64_t size = 0;
        bool null_size = false;
        std::vector<size_t> kids;
        for (size_t j = i + 1; j < entries.size(); j++) {
            if (entries[j].depth <= dir.depth)
                break;
            if (entries[j].depth == dir.depth + 1)
                kids.push_back(j);
        }
        for (size_t j : kids) {
            Entry child = entries[j];
            child.depth = 0;
            listing.AddEntry(child);
            if (entries[j].size < 0)
                null_size = true;
            else
                size += entries[j].size;
        }
        if (!null_size) {
            for (size_t j : kids)
                size += static_cast<int64_t>(entries[j].Canonical().size()) + 1; // +1 for '\n'
        }
        dir.id = listing.ComputeC4ID();
        dir.size = null_size ? -1 : size;
        if (dir.id != dirs[k].second)
            dir.timestamp = changedTime(i);
    }
}

} // namespace detail

// keepWithAncestors returns the entries of the filesystem holding exactly
// the entries keep selects (given each entry's full path, a directory's
// ending in "/") and every directory above one, each the source's line:
//
//   - a file, link or range keeps its line as stated, nulls included;
//   - a directory keeps its mode; its size and C4 ID are derived from what
//     the result holds, never copied. Its C4 ID is that of its listing, so
//     a directory left with nothing is size 0 with the empty listing's C4
//     ID. One carried by reference is kept as the source's line, whole;
//   - a directory whose derived C4 ID equals the source's for it is
//     unchanged and keeps its stated time, a null one included; any other
//     takes the time of the call, read once, in whole seconds. No time is
//     derived from contents.
//
// It is the rule of the Go reference's filters and c4 intersect. Through
// 1.0.26 the filters kept only the selected entries, at their depths, with
// none of the directories above them, so the encoded c4m read back at
// other paths: under a file, under no directory, or under another one.
//
// settled reports, for a directory carried by reference, that keep selects
// all of what it holds or none of it, so its line answers for it. One that
// isn't settled is refused, naming it.
static std::vector<Entry> keepWithAncestors(
    const std::vector<Entry> &entries,
    const std::function<bool(const std::string &, const Entry &)> &keep,
    const std::function<bool(const std::string &)> &settled)
{
    std::vector<std::string> paths(entries.size());
    std::unordered_set<std::string> present;
    std::vector<std::string> stack;
    for (size_t i = 0; i < entries.size(); i++) {
        const Entry &e = entries[i];
        while (static_cast<int>(stack.size()) > e.depth)
            stack.pop_back();
        std::string p;
        for (const auto &s : stack)
            p += s;
        p += e.name;
        paths[i] = p;
        if (e.IsDir()) {
            stack.push_back(e.name);
            if (detail::carriedByRef(entries, e) && !settled(p))
                throw std::runtime_error("c4m: unresolved external base: the folder " + p +
                                         " is carried by reference (C4 ID " + e.id.String() +
                                         "): what it holds is needed to filter it; describe it in full (c4 cat -r)");
        }
        if (!keep(p, e))
            continue;
        for (std::string q = p; !q.empty() && present.count(q) == 0;) {
            present.insert(q);
            std::string t = q;
            if (!t.empty() && t.back() == '/')
                t.pop_back();
            auto cut = t.rfind('/');
            q = cut == std::string::npos ? std::string() : t.substr(0, cut + 1);
        }
    }
    std::vector<Entry> kept;
    if (present.empty())
        return kept;
    const int64_t now = static_cast<int64_t>(std::time(nullptr));
    std::vector<std::pair<size_t, c4::ID>> dirs; // result index, stated C4 ID
    for (size_t i = 0; i < entries.size(); i++) {
        if (present.count(paths[i]) == 0)
            continue;
        if (entries[i].IsDir() && !detail::carriedByRef(entries, entries[i]))
            dirs.emplace_back(kept.size(), entries[i].id);
        kept.push_back(entries[i]);
    }
    detail::deriveDirs(kept, dirs, [now](size_t) { return now; });
    return kept;
}

Manifest Manifest::FilterByPath(const std::string &pattern) const {
    requireWhole(*this, "FilterByPath");
    Manifest result;
    result.version_ = version_;
    result.entries_ = keepWithAncestors(entries_, [&](const std::string &, const Entry &e) {
        return globMatch(pattern, e.name);
    }, [](const std::string &) { return false; }); // a bare name can be in any directory
    // The lists of the ranges kept and no other, as Go's FilterByPath (c4
    // #159). Through 2026-11-16 a filtered c4m carried no lists at all.
    detail::keepRangeData(result, {&range_data_});
    return result;
}

Manifest Manifest::FilterByPrefix(const std::string &prefix) const {
    requireWhole(*this, "FilterByPrefix");
    Manifest result;
    result.version_ = version_;
    result.entries_ = keepWithAncestors(entries_, [&](const std::string &p, const Entry &) {
        return p.compare(0, prefix.size(), prefix) == 0;
    }, [&](const std::string &p) {
        // All of p's paths start with prefix, or none of them can.
        return p.compare(0, prefix.size(), prefix) == 0 || prefix.compare(0, p.size(), p) != 0;
    });
    // The lists of the ranges kept and no other, as Go's FilterByPrefix.
    detail::keepRangeData(result, {&range_data_});
    return result;
}

} // namespace c4m
