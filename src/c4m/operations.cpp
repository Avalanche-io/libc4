// SPDX-License-Identifier: Apache-2.0
// C4M operations: PatchDiff, ApplyPatch, Diff, EntryPaths, EncodePatch,
// DecodePatchChain, ResolvePatchChain, Merge.
// Reference: Go implementation at github.com/Avalanche-io/c4/c4m

#include "c4/c4m.hpp"
#include "derive_dirs.hpp"
#include "entry_line.hpp"
#include "fragment.hpp"
#include "range_data.hpp"

#include <algorithm>
#include <ctime>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace c4m {

// -----------------------------------------------------------------------
// Helpers
// -----------------------------------------------------------------------

// entriesIdentical checks exact equality across all metadata fields.
// Used by patch semantics: an exact duplicate signals removal.
static bool entriesIdentical(const Entry &a, const Entry &b) {
    return a.name == b.name &&
           a.mode == b.mode &&
           a.timestamp == b.timestamp &&
           a.size == b.size &&
           a.id == b.id &&
           a.target == b.target &&
           a.hard_link == b.hard_link &&
           a.flow_direction == b.flow_direction &&
           a.flow_target == b.flow_target;
}

// entriesEqual compares two entries for Diff equality.
// Weaker than entriesIdentical — only cares about content equivalence.
static bool entriesEqual(const Entry &a, const Entry &b) {
    if (a.name != b.name)
        return false;
    if (!a.id.IsNil() && !b.id.IsNil())
        return a.id == b.id && a.mode == b.mode;
    return a.mode == b.mode &&
           a.size == b.size &&
           a.timestamp == b.timestamp &&
           a.target == b.target;
}

// mergeEqual checks content equality for three-way merge.
static bool mergeEqual(const Entry &a, const Entry &b) {
    if (a.IsDir() != b.IsDir())
        return false;
    if (a.IsDir())
        return a.flow_direction == b.flow_direction && a.flow_target == b.flow_target;
    if (a.IsSymlink() || b.IsSymlink())
        return a.IsSymlink() == b.IsSymlink() && a.target == b.target;
    // A file whose C4 ID is null names no content, so two such files are
    // the same change only when their lines are identical: a null is "not
    // known", never "the same". The Go reference compares C4 IDs alone.
    if (a.id.IsNil() || b.id.IsNil())
        return a.Canonical() == b.Canonical();
    return a.id == b.id;
}

// Entry at a given depth (copy with depth set).
static Entry entryAtDepth(const Entry &src, int depth) {
    Entry e = src;
    e.depth = depth;
    return e;
}

// getDirectoryChildren returns immediate children of a directory entry
// by scanning the flat entry list.
static std::vector<const Entry *> getDirectoryChildren(
    const std::vector<Entry> &entries, const Entry *dir)
{
    std::vector<const Entry *> children;
    int dir_depth = dir->depth;
    bool collecting = false;

    for (const auto &e : entries) {
        if (&e == dir) {
            collecting = true;
            continue;
        }
        if (collecting) {
            if (e.depth == dir_depth + 1)
                children.push_back(&e);
            else if (e.depth <= dir_depth)
                break;
        }
    }
    return children;
}

// emitSubtree recursively emits all children of a directory into result.
static void emitSubtree(const std::vector<Entry> &entries, const Entry *dir,
                         int depth, std::vector<Entry> &result)
{
    for (const auto *child : getDirectoryChildren(entries, dir)) {
        result.push_back(entryAtDepth(*child, depth));
        if (child->IsDir())
            emitSubtree(entries, child, depth + 1, result);
    }
}

// diffUnionNames returns sorted union of entry names: files before dirs, then lex.
static std::vector<std::string> diffUnionNames(
    const std::unordered_map<std::string, const Entry *> &a,
    const std::unordered_map<std::string, const Entry *> &b)
{
    std::set<std::string> seen;
    for (const auto &p : a) seen.insert(p.first);
    for (const auto &p : b) seen.insert(p.first);

    std::vector<std::string> files, dirs;
    for (const auto &name : seen) {
        bool is_dir = false;
        auto it = a.find(name);
        if (it != a.end() && it->second->IsDir()) is_dir = true;
        it = b.find(name);
        if (it != b.end() && it->second->IsDir()) is_dir = true;

        if (is_dir)
            dirs.push_back(name);
        else
            files.push_back(name);
    }
    std::sort(files.begin(), files.end());
    std::sort(dirs.begin(), dirs.end());
    files.insert(files.end(), dirs.begin(), dirs.end());
    return files;
}

// refuseByRefDiff throws the refusal of a comparison that meets a directory
// carried by reference on one side or both, whose C4 IDs differ: what it
// holds is not in the manifests, and taking it for empty would name every
// file the other side holds there as added or removed. As the Go
// reference's byRefDiff.
[[noreturn]] static void refuseByRefDiff(const std::string &path, const Entry &old_entry, bool old_ref,
                                         const Entry &new_entry, bool new_ref)
{
    const char *side = old_ref && new_ref ? "both" : old_ref ? "old" : "new";
    throw std::runtime_error("c4m: unresolved external base: the folder " + path +
                             " is carried by reference (C4 IDs " + old_entry.id.String() + ", old, and " +
                             new_entry.id.String() + ", new; by reference on the " + side +
                             " side): what it holds is needed to compare it; describe it in full (c4 cat -r)");
}

// sameByRef reports whether two lines for the directory at path are one
// directory of which either side carries what it holds by reference: one C4
// ID is the same directory, and nothing under it differs. With two it throws
// (refuseByRefDiff). It is false where both sides list it.
static bool sameByRef(const std::string &path,
                      const std::vector<Entry> &old_entries, const Entry &old_entry,
                      const std::vector<Entry> &new_entries, const Entry &new_entry)
{
    if (!old_entry.IsDir() || !new_entry.IsDir())
        return false;
    const bool old_ref = detail::carriedByRef(old_entries, old_entry);
    const bool new_ref = detail::carriedByRef(new_entries, new_entry);
    if (!old_ref && !new_ref)
        return false;
    if (old_entry.id != new_entry.id)
        refuseByRefDiff(path, old_entry, old_ref, new_entry, new_ref);
    return true;
}

// diffTree recursively compares children at a given depth, emitting patch
// entries. dir is their directory's full path, "" at the root.
static void diffTree(const std::vector<Entry> &old_entries,
                     const std::vector<Entry> &new_entries,
                     const std::vector<const Entry *> &old_children,
                     const std::vector<const Entry *> &new_children,
                     int depth,
                     const std::string &dir,
                     std::vector<Entry> &result)
{
    std::unordered_map<std::string, const Entry *> old_by_name;
    for (const auto *e : old_children)
        old_by_name[e->name] = e;
    std::unordered_map<std::string, const Entry *> new_by_name;
    for (const auto *e : new_children)
        new_by_name[e->name] = e;

    auto names = diffUnionNames(old_by_name, new_by_name);

    for (const auto &name : names) {
        auto old_it = old_by_name.find(name);
        auto new_it = new_by_name.find(name);
        const Entry *old_entry = (old_it != old_by_name.end()) ? old_it->second : nullptr;
        const Entry *new_entry = (new_it != new_by_name.end()) ? new_it->second : nullptr;

        if (new_entry && !old_entry) {
            // Addition: emit new entry and full subtree
            result.push_back(entryAtDepth(*new_entry, depth));
            if (new_entry->IsDir())
                emitSubtree(new_entries, new_entry, depth + 1, result);
            continue;
        }

        if (old_entry && !new_entry) {
            // Removal: re-emit old entry (exact duplicate signals removal)
            result.push_back(entryAtDepth(*old_entry, depth));
            continue;
        }

        // A directory carried by reference on either side: with one C4 ID on
        // both it is the same directory, and only its line can differ; with
        // two the diff is refused. Through 1.0.28 it was taken for empty.
        const std::string path = dir + name;
        if (sameByRef(path, old_entries, *old_entry, new_entries, *new_entry)) {
            if (!entriesIdentical(*old_entry, *new_entry))
                result.push_back(entryAtDepth(*new_entry, depth));
            continue;
        }

        // Both exist
        if (entriesIdentical(*old_entry, *new_entry)) {
            if (!old_entry->IsDir()) {
                // Identical file: skip
                continue;
            }
            // Identical directory entry: children may differ, so recurse
            auto old_kids = getDirectoryChildren(old_entries, old_entry);
            auto new_kids = getDirectoryChildren(new_entries, new_entry);
            std::vector<Entry> child_entries;
            diffTree(old_entries, new_entries, old_kids, new_kids, depth + 1, path, child_entries);
            if (child_entries.empty())
                continue; // No child differences
            // Children differ: emit dir entry and child diffs
            result.push_back(entryAtDepth(*new_entry, depth));
            result.insert(result.end(), child_entries.begin(), child_entries.end());
            continue;
        }

        if (old_entry->IsDir() && new_entry->IsDir()) {
            // Both directories, different content: emit new dir and recurse
            result.push_back(entryAtDepth(*new_entry, depth));
            auto old_kids = getDirectoryChildren(old_entries, old_entry);
            auto new_kids = getDirectoryChildren(new_entries, new_entry);
            diffTree(old_entries, new_entries, old_kids, new_kids, depth + 1, path, result);
        } else {
            // File modified or type changed: emit new entry (clobber)
            result.push_back(entryAtDepth(*new_entry, depth));
        }
    }
}

// -----------------------------------------------------------------------
// PatchDiff
// -----------------------------------------------------------------------

PatchResult PatchDiff(const Manifest &old_m, const Manifest &new_m) {
    detail::requireWhole(old_m, "PatchDiff");
    detail::requireWhole(new_m, "PatchDiff");
    // Get root children from each manifest
    std::vector<const Entry *> old_root, new_root;
    for (const auto &e : old_m.Entries()) {
        if (e.depth == 0)
            old_root.push_back(&e);
    }
    for (const auto &e : new_m.Entries()) {
        if (e.depth == 0)
            new_root.push_back(&e);
    }

    std::vector<Entry> entries;
    diffTree(old_m.Entries(), new_m.Entries(), old_root, new_root, 0, "", entries);

    PatchResult pr;
    for (auto &e : entries)
        pr.patch.AddEntry(std::move(e));
    // The patch carries the lists of the ranges it adds or changes, from the
    // new side. A removal line names a path the new state does not hold, so
    // it takes none (Go's PatchDiff, c4 #159; range-data vector, add.c4m and
    // remove.c4m). Through 2026-11-16 a patch carried no lists at all.
    const auto new_paths = EntryPaths(new_m.Entries());
    std::set<const Entry *> removed;
    for (const auto &kv : EntryPaths(pr.patch.Entries()))
        if (new_paths.find(kv.first) == new_paths.end())
            removed.insert(kv.second);
    const auto lists = detail::rangeDataFor(pr.patch.Entries(), {&new_m.RangeData()},
                                            [&](const Entry &e) { return removed.count(&e) > 0; });
    for (const auto &kv : lists)
        pr.patch.SetRangeData(kv.first, kv.second);
    pr.oldID = old_m.ComputeC4ID();
    pr.newID = new_m.ComputeC4ID();
    return pr;
}

// -----------------------------------------------------------------------
// Patch tree for ApplyPatch
// -----------------------------------------------------------------------

// restated marks a directory a patch adds, or changes, with children under
// it and a C4 ID on its line: its size and C4 ID are checked once the whole
// patch is applied.
struct PatchNode {
    Entry entry;
    std::map<std::string, PatchNode> children;
    bool restated = false;
};

static PatchNode buildPatchTree(const Manifest &m) {
    PatchNode root;
    std::vector<PatchNode *> stack;
    stack.push_back(&root);

    for (const auto &e : m.Entries()) {
        // Trim stack to depth+1
        if (e.depth + 1 < static_cast<int>(stack.size()))
            stack.resize(static_cast<size_t>(e.depth + 1));

        PatchNode *parent = stack[static_cast<size_t>(e.depth)];

        PatchNode node;
        node.entry = e;
        auto &ref = parent->children[e.name] = std::move(node);

        if (e.IsDir()) {
            while (static_cast<int>(stack.size()) <= e.depth + 1)
                stack.push_back(nullptr);
            stack[static_cast<size_t>(e.depth + 1)] = &ref;
        }
    }
    return root;
}

// markRestated marks every directory in a grafted subtree that lists
// children under a C4 ID.
static void markRestated(PatchNode &node) {
    if (!node.entry.IsDir() || node.children.empty())
        return;
    node.restated = !node.entry.id.IsNil();
    for (auto &kv : node.children)
        markRestated(kv.second);
}

// dir is the base node's full path, "" at the root.
static void applyPatchTree(PatchNode &base, const PatchNode &patch, const std::string &dir) {
    for (const auto &kv : patch.children) {
        const auto &name = kv.first;
        const auto &p_node = kv.second;

        auto b_it = base.children.find(name);

        if (b_it == base.children.end()) {
            // Addition: graft entire subtree
            markRestated(base.children[name] = p_node);
            continue;
        }

        auto &b_node = b_it->second;

        // Check if exact match (removal). A restatement that declares
        // children under it is deepening that directory, not removing it:
        // breadth-first discovery learns a directory's children before it
        // learns anything about the directory itself, so its parent line is
        // necessarily unchanged. Falling through clobbers with an identical
        // entry (a no-op) and recurses to merge the new children.
        // (Erratum 2026-07-31; matches the Go reference.)
        if (p_node.children.empty() && entriesIdentical(b_node.entry, p_node.entry)) {
            base.children.erase(b_it);
            continue;
        }

        const std::string path = dir + name;
        const Entry &old = b_node.entry;
        if (old.IsDir() && p_node.entry.IsDir()) {
            // The patch's children are changes to all the directory holds, so
            // where the base carries it by reference they can't be applied.
            // Through 1.0.28 they were taken for all of it.
            if (!p_node.children.empty() && b_node.children.empty() &&
                !old.id.IsNil() && old.id != c4::ID::Identify(std::string_view("")))
                throw std::runtime_error("c4m: unresolved external base: the folder " + path + " (C4 ID " +
                                         old.id.String() + ") is carried by reference and the patch changes "
                                         "something under it: what it holds is needed to apply the patch; "
                                         "describe it in full (c4 cat -r)");
            // The other way round: a line that names a directory by another
            // C4 ID and lists nothing, over one the base lists. Kept, the
            // children would sit under a line naming others.
            if (p_node.children.empty() && !b_node.children.empty() &&
                !old.id.IsNil() && !p_node.entry.id.IsNil() && p_node.entry.id != old.id)
                throw std::runtime_error("c4m: invalid entry: the folder " + path + " is restated by the C4 ID " +
                                         p_node.entry.id.String() + " with nothing listed under it, where the "
                                         "state lists the children of " + old.id.String() +
                                         ": the patch is refused; list the children that change");
        }

        // A line restated byte for byte is context for what is listed under
        // it, and stands as stated (the shared deepen vector). A changed one
        // states new values, which are checked.
        if (p_node.entry.IsDir() && !p_node.children.empty() && !p_node.entry.id.IsNil() &&
            !entriesIdentical(old, p_node.entry))
            b_node.restated = true;

        // Clobber: replace entry
        b_node.entry = p_node.entry;

        // For directories, recurse to apply child-level changes
        if (b_node.entry.IsDir() && p_node.entry.IsDir())
            applyPatchTree(b_node, p_node, path);
    }
}

// restated takes the full path of each directory marked so; dir is node's own.
static void flattenPatchTree(const PatchNode &node, int depth, const std::string &dir,
                             std::vector<Entry> &result, std::vector<std::string> &restated) {
    for (const auto &kv : node.children) {
        Entry e = kv.second.entry;
        e.depth = depth;
        result.push_back(e);
        if (kv.second.restated)
            restated.push_back(dir + kv.first);
        if (kv.second.entry.IsDir())
            flattenPatchTree(kv.second, depth + 1, dir + kv.first, result, restated);
    }
}

// checkRestated refuses a directory of m, one of the full paths in restated,
// whose stated C4 ID is not that of its one-level listing in m, or whose
// stated size (when not null) is not the one its contents in m give: its
// children's sizes plus its listing's byte length, null when a child's is.
// Nothing is derived again to make them fit: the line and what is listed
// disagree about what the directory is, and the patch doesn't say which is
// right. As the Go reference's checkRestated.
static void checkRestated(const Manifest &m, const std::vector<std::string> &restated) {
    if (restated.empty())
        return;
    const auto &entries = m.Entries();
    const auto paths = EntryPaths(entries);
    auto sizeText = [](int64_t n) { return n < 0 ? std::string("-") : std::to_string(n); };
    for (const auto &path : restated) {
        const Entry &dir = *paths.at(path);
        Manifest listing, subtree;
        Entry top = dir;
        top.size = NullSize;
        subtree.AddEntry(top);
        for (auto i = static_cast<size_t>(&dir - entries.data()) + 1;
             i < entries.size() && entries[i].depth > dir.depth; i++) {
            subtree.AddEntry(entries[i]);
            if (entries[i].depth == dir.depth + 1)
                listing.AddEntry(entryAtDepth(entries[i], 0));
        }
        const c4::ID id = listing.ComputeC4ID();
        subtree.Canonicalize(); // gives top the size its contents give
        const int64_t size = subtree.Entries()[0].size;
        if (id != dir.id || (dir.size >= 0 && size != dir.size))
            throw std::runtime_error("c4m: invalid entry: the folder " + path + " states size " +
                                     sizeText(dir.size) + " and C4 ID " + dir.id.String() +
                                     "; what it holds after the patch gives size " + sizeText(size) + " and C4 ID " +
                                     id.String() + ": its line is not the folder it lists, so the patch is refused");
    }
}

Manifest ApplyPatch(const Manifest &base, const Manifest &patch) {
    // The base is read as a whole tree. A patch that names its base (a
    // fragment) is made whole only by that base: any other state, the empty
    // one included, is refused, naming both C4 IDs, before anything is
    // built. Through 1.0.27 the patch's base was never compared, so a
    // fragment applied to another state gave a wrong tree, silently.
    detail::requireWhole(base, "ApplyPatch, as the base,");
    if (!patch.Base().IsNil()) {
        const c4::ID given = base.ComputeC4ID();
        if (given != patch.Base())
            throw std::runtime_error("c4m: patch ID does not match prior content: the patch names base " +
                                     patch.Base().String() + "; the state given is " + given.String() +
                                     "; nothing was applied");
    }
    PatchNode base_tree = buildPatchTree(base);
    PatchNode patch_tree = buildPatchTree(patch);
    applyPatchTree(base_tree, patch_tree, "");

    std::vector<Entry> entries;
    std::vector<std::string> restated;
    flattenPatchTree(base_tree, 0, "", entries, restated);

    Manifest result;
    for (auto &e : entries)
        result.AddEntry(std::move(e));
    result.SortEntries();
    // Through 1.0.28 a directory line the patch adds or changes was not
    // checked, and a wrong one was applied.
    checkRestated(result, restated);
    // The lists of the ranges the result holds, from either side, as Go's
    // ApplyPatch (c4 #159). Through 2026-11-16 every list of both sides was
    // kept, so a range the patch removed kept its list in the result.
    detail::keepRangeData(result, {&base.RangeData(), &patch.RangeData()});
    return result;
}

// -----------------------------------------------------------------------
// Diff
// -----------------------------------------------------------------------

DiffResult Diff(const Manifest &a_in, const Manifest &b_in) {
    detail::requireWhole(a_in, "Diff");
    detail::requireWhole(b_in, "Diff");
    // Sorted here, not in each part: a part has no directories above its
    // entries, so a sort of it would take namesakes for siblings.
    Manifest a = a_in.Copy(), b = b_in.Copy();
    a.SortEntries();
    b.SortEntries();

    // A directory carried by reference on either side: with one C4 ID on
    // both it is the same directory, and nothing under it is compared; with
    // two the diff is refused. Through 1.0.28 it was taken for empty.
    const auto a_paths = EntryPaths(a.Entries());
    const auto b_paths = EntryPaths(b.Entries());
    std::set<const Entry *> skip;
    for (const auto &kv : a_paths) {
        auto it = b_paths.find(kv.first);
        if (it == b_paths.end() || !sameByRef(kv.first, a.Entries(), *kv.second, b.Entries(), *it->second))
            continue;
        for (const auto *paths : {&a_paths, &b_paths}) {
            for (auto p = paths->upper_bound(kv.first);
                 p != paths->end() && p->first.compare(0, kv.first.size(), kv.first) == 0; ++p)
                skip.insert(p->second);
        }
    }

    // Each entry of m not skipped, in order, with the other side's entry at
    // its path (null where there is none).
    auto each = [&skip](const std::map<std::string, const Entry *> &paths, const Manifest &m,
                        const std::map<std::string, const Entry *> &other, auto &&visit) {
        std::unordered_map<const Entry *, const Entry *> match;
        for (const auto &kv : paths) {
            auto it = other.find(kv.first);
            match[kv.second] = it != other.end() ? it->second : nullptr;
        }
        for (const auto &e : m.Entries()) {
            auto it = match.find(&e);
            if (it != match.end() && skip.count(&e) == 0)
                visit(e, it->second);
        }
    };

    DiffResult result;
    each(a_paths, a, b_paths, [&](const Entry &e, const Entry *in_b) {
        if (!in_b)
            result.removed.AddEntry(e);
        else if (entriesEqual(e, *in_b))
            result.same.AddEntry(e);
    });
    each(b_paths, b, a_paths, [&](const Entry &e, const Entry *in_a) {
        if (!in_a)
            result.added.AddEntry(e);
        else if (!entriesEqual(*in_a, e))
            result.modified.AddEntry(e);
    });
    return result;
}

// -----------------------------------------------------------------------
// EntryPaths
// -----------------------------------------------------------------------

std::map<std::string, const Entry *> EntryPaths(const std::vector<Entry> &entries) {
    std::map<std::string, const Entry *> result;
    std::vector<std::string> stack;

    for (const auto &e : entries) {
        while (static_cast<int>(stack.size()) > e.depth)
            stack.pop_back();

        std::string full_path;
        for (const auto &s : stack)
            full_path += s;
        full_path += e.name;

        result[full_path] = &e;

        if (e.IsDir())
            stack.push_back(e.name);
    }

    return result;
}

// -----------------------------------------------------------------------
// EncodePatch
// -----------------------------------------------------------------------

std::string EncodePatch(const PatchResult &pr) {
    // Refused before anything is written, as Manifest::Encode does.
    for (const auto &e : pr.patch.Entries()) {
        if (detail::isPathName(e.name))
            throw std::runtime_error("c4m: path traversal: name '" + e.name +
                                     "' is a path, not an entry name (only a directory's trailing / is allowed)");
    }
    // A patch that names its base (a fragment) opens with that base, so
    // what is written is still a fragment. An oldID naming another state
    // can't both open it, and is refused. Through 1.0.27 the patch's base
    // was dropped.
    c4::ID opening = pr.oldID;
    if (!pr.patch.Base().IsNil()) {
        if (!opening.IsNil() && opening != pr.patch.Base())
            throw std::runtime_error("c4m: patch ID does not match prior content: the patch names base " +
                                     pr.patch.Base().String() + "; oldID names " + opening.String());
        opening = pr.patch.Base();
    }

    std::string out;
    out.reserve(4096);

    // Old ID (page boundary)
    if (!opening.IsNil()) {
        out += opening.String();
        out += '\n';
    }

    // Patch entries
    for (const auto &entry : pr.patch.Entries()) {
        out += entry.Format(2);
        out += '\n';
    }

    // The section's inline ID lists, the lists of the ranges it adds or
    // changes, follow its entries sorted by the string form of each list's
    // C4 ID, as Manifest::Encode and Go's encoder write them. Through
    // 2026-11-16 a written patch carried none.
    std::vector<std::pair<std::string, const std::string *>> lists;
    lists.reserve(pr.patch.RangeData().size());
    for (const auto &kv : pr.patch.RangeData())
        lists.emplace_back(kv.first.String(), &kv.second);
    std::sort(lists.begin(), lists.end());
    for (const auto &kv : lists) {
        out += *kv.second;
        out += '\n';
    }

    // Nothing follows: a bare ID here would be the new state's own ID, and a
    // c4m file never ends with its own ID (ruled 2026-11-08; core release/
    // 1.0.27's c4 diff, 3ecd6ea). Through 1.0.26 this wrote pr.newID here.
    // The patch resolves to pr.newID.
    return out;
}

// -----------------------------------------------------------------------
// DecodePatchChain
// -----------------------------------------------------------------------

using detail::isBareC4ID;
using detail::isInlineIDList;

std::vector<PatchSection> DecodePatchChain(std::istream &input) {
    std::vector<PatchSection> sections;
    PatchSection current;
    bool first_line = true;
    int indent_width = -1;
    std::string line;

    // A CR anywhere is refused, as Parse and core's decoder refuse it.
    // Through 1.0.27 a trailing CR was stripped here, so a CRLF chain read
    // in DecodePatchChain and was refused by Parse.
    int line_num = 0;
    while (detail::readLine(input, line, line_num)) {
        // Trim
        std::string trimmed = line;
        size_t first = trimmed.find_first_not_of(' ');
        if (first == std::string::npos)
            continue; // blank line
        trimmed = trimmed.substr(first);

        if (trimmed.empty())
            continue;

        // An inline ID list belongs to the section it is written in, keyed by
        // its own C4 ID, as Go's DecodePatchChain keeps it. Through
        // 2026-11-16 this reader skipped every list, so a chain read here
        // lost the frames' C4 IDs of every folded range.
        if (isInlineIDList(trimmed)) {
            current.rangeData[c4::ID::Identify(std::string_view(trimmed))] = trimmed;
            continue;
        }

        // Skip directives
        if (trimmed[0] == '@')
            continue;

        if (isBareC4ID(trimmed)) {
            c4::ID id = c4::ID::Parse(trimmed);

            if (first_line && current.entries.empty()) {
                // First bare ID: external base reference
                current.baseID = id;
            } else if (current.entries.empty() && !sections.empty()) {
                // Consecutive bare IDs (the closing ID of one diff and the
                // opening ID of the next) name one state; two that differ
                // can't both name it, and the chain is refused, as core's
                // DecodePatchChain refuses it.
                if (!current.baseID.IsNil() && current.baseID != id)
                    throw std::runtime_error("c4m: line " + std::to_string(line_num) +
                                             ": patch ID does not match prior content: two bare C4 IDs in a row name " +
                                             current.baseID.String() + " and " + id.String() +
                                             ", two different states");
                current.baseID = id;
            } else {
                // Flush current section
                if (!current.entries.empty())
                    sections.push_back(std::move(current));
                current = PatchSection();
                current.baseID = id;
            }
            first_line = false;
            continue;
        }

        Entry entry = detail::parseEntryFromLine(line, indent_width, line_num);
        current.entries.push_back(std::move(entry));
        first_line = false;
    }

    // Flush final section (only if it has entries)
    if (!current.entries.empty())
        sections.push_back(std::move(current));

    return sections;
}

std::vector<PatchSection> DecodePatchChain(std::string_view data) {
    std::istringstream ss{std::string(data)};
    return DecodePatchChain(ss);
}

// -----------------------------------------------------------------------
// ResolvePatchChain
// -----------------------------------------------------------------------

Manifest ResolvePatchChain(const std::vector<PatchSection> &sections, int stopAt) {
    if (sections.empty()) {
        Manifest m;
        return m;
    }

    // A chain whose first section names a base is a fragment: its sections
    // resolve only onto that base, which this function is not given. It is
    // refused, naming the base; to resolve it, put the base's entries first
    // as a section of their own (its opening C4 ID is then checked like any
    // other). Through 1.0.27 the first section was taken for the whole tree.
    if (!sections[0].baseID.IsNil())
        throw std::runtime_error("c4m: unresolved external base " + sections[0].baseID.String() +
                                 ": this chain is a fragment (its first section is a patch over that base), "
                                 "and ResolvePatchChain reads a whole tree; put the base's entries first, "
                                 "as a section of their own");

    int limit = static_cast<int>(sections.size());
    if (stopAt > 0 && stopAt < limit)
        limit = stopAt;

    // First section is the base
    Manifest m;
    for (const auto &e : sections[0].entries)
        m.AddEntry(e);

    // Apply subsequent patches. Each section's opening bare C4 ID names the
    // state the sections before it make; one naming another state is
    // refused, naming both, as core's ResolvePatchChain refuses it. Through
    // 1.0.27 it was not compared.
    for (int i = 1; i < limit; i++) {
        const c4::ID &named = sections[static_cast<size_t>(i)].baseID;
        if (!named.IsNil()) {
            c4::ID made = m.ComputeC4ID();
            if (made != named)
                throw std::runtime_error("c4m: patch section " + std::to_string(i + 1) +
                                         ": patch ID does not match prior content: it names " + named.String() +
                                         "; the sections before it make " + made.String());
        }
        Manifest patch;
        for (const auto &e : sections[static_cast<size_t>(i)].entries)
            patch.AddEntry(e);
        m = ApplyPatch(m, patch);
    }

    // The lists of the ranges the resolved state holds, from whichever
    // section carried them, and no other, as Go's ResolvePatchChain (c4
    // #159; range-data vector, add-chain.c4m and remove-chain.c4m). The
    // sections above are applied without their lists, so m holds none yet.
    std::vector<const detail::RangeLists *> lists;
    for (int i = 0; i < limit; i++)
        lists.push_back(&sections[static_cast<size_t>(i)].rangeData);
    detail::keepRangeData(m, lists);
    return m;
}

// -----------------------------------------------------------------------
// Merge (three-way)
// -----------------------------------------------------------------------

// conflictName appends ".conflict" to a path, preserving directory trailing slash.
static std::string conflictName(const std::string &path) {
    if (!path.empty() && path.back() == '/') {
        return path.substr(0, path.size() - 1) + ".conflict/";
    }
    return path + ".conflict";
}

// pathToDepth returns depth from a full path.
static int pathToDepth(const std::string &fullPath) {
    std::string clean = fullPath;
    if (!clean.empty() && clean.back() == '/')
        clean.pop_back();
    int count = 0;
    for (char c : clean) {
        if (c == '/') count++;
    }
    return count;
}

// pathEntryName extracts the last component of a full path.
static std::string pathEntryName(const std::string &fullPath) {
    bool is_dir = !fullPath.empty() && fullPath.back() == '/';
    std::string clean = fullPath;
    if (is_dir)
        clean.pop_back();
    auto idx = clean.rfind('/');
    std::string name = clean;
    if (idx != std::string::npos)
        name = clean.substr(idx + 1);
    if (is_dir)
        name += '/';
    return name;
}

// ensureDirs creates directory entries for any implied parent paths.
static void ensureDirs(std::map<std::string, Entry> &m) {
    std::vector<std::string> dirs;
    for (const auto &kv : m) {
        const std::string &p = kv.first;
        std::string clean = p;
        if (!clean.empty() && clean.back() == '/')
            clean.pop_back();

        // Split by /
        size_t pos = 0;
        while (true) {
            pos = clean.find('/', pos);
            if (pos == std::string::npos)
                break;
            std::string dir_path = clean.substr(0, pos + 1);
            if (m.find(dir_path) == m.end())
                dirs.push_back(dir_path);
            pos++;
        }
    }

    for (const auto &d : dirs) {
        if (m.find(d) != m.end())
            continue;
        Entry e;
        e.mode = ModeDir | 0755;
        e.size = NullSize;
        e.name = pathEntryName(d);
        e.depth = pathToDepth(d);
        m[d] = e;
    }
}

// addConflict adds both versions and records the conflict.
static void addConflict(std::map<std::string, Entry> &merged,
                        std::vector<Conflict> &conflicts,
                        const std::string &path,
                        const Entry *local, const Entry *remote)
{
    Conflict c;
    c.path = path;
    c.localDeleted = (local == nullptr);
    c.remoteDeleted = (remote == nullptr);
    if (local) c.localEntry = *local;
    if (remote) c.remoteEntry = *remote;
    conflicts.push_back(c);

    if (!local) {
        merged[path] = *remote;
        return;
    }
    if (!remote) {
        merged[path] = *local;
        return;
    }

    // LWW: newer timestamp wins
    const Entry *winner = local;
    const Entry *loser = remote;
    if (remote->timestamp > local->timestamp) {
        winner = remote;
        loser = local;
    }

    merged[path] = *winner;

    // Preserve the losing version with .conflict suffix
    std::string conflict_path = conflictName(path);
    merged[conflict_path] = *loser;
}

namespace detail {

static int64_t systemNow() { return static_cast<int64_t>(std::time(nullptr)); }

// The clock Merge reads, once per call, for the time of the directories it
// changes. Tests set it.
int64_t (*mergeNow)() = systemNow;

} // namespace detail

// reportKindClashes reports each name the merge holds both as a file (p)
// and as a directory (p/), one from each side, as a conflict on p, both
// entries kept as they are. Their paths differ by the trailing slash, so
// the per-path cases never compare them. Where p already has a conflict it
// is completed rather than a second one recorded. As the Go reference's
// reportKindClashes.
static void reportKindClashes(const std::map<std::string, Entry> &merged,
                              std::vector<Conflict> &conflicts,
                              const std::map<std::string, const Entry *> &local_map,
                              const std::map<std::string, const Entry *> &remote_map)
{
    auto has = [](const std::map<std::string, const Entry *> &m, const std::string &p) {
        return m.find(p) != m.end();
    };
    for (const auto &kv : merged) {
        const std::string &p = kv.first;
        if (p.empty() || p.back() == '/' || merged.find(p + "/") == merged.end())
            continue;
        const std::string d = p + "/";
        bool lf = has(local_map, p), ld = has(local_map, d);
        bool rf = has(remote_map, p), rd = has(remote_map, d);
        const Entry *l = nullptr;
        const Entry *r = nullptr;
        if (lf && !ld && rd && !rf) {
            l = local_map.at(p);
            r = remote_map.at(d);
        } else if (ld && !lf && rf && !rd) {
            l = local_map.at(d);
            r = remote_map.at(p);
        } else {
            continue;
        }
        bool recorded = false;
        for (auto &c : conflicts) {
            if (c.path != p && c.path != d)
                continue;
            c.path = p;
            if (c.localDeleted) {
                c.localEntry = *l;
                c.localDeleted = false;
            }
            if (c.remoteDeleted) {
                c.remoteEntry = *r;
                c.remoteDeleted = false;
            }
            recorded = true;
            break;
        }
        if (recorded)
            continue;
        Conflict c;
        c.path = p;
        c.localEntry = *l;
        c.remoteEntry = *r;
        conflicts.push_back(c);
    }
}

// listsChildren reports whether entries (in tree order) list anything under e,
// one of them.
static bool listsChildren(const std::vector<Entry> &entries, const Entry &e) {
    const auto next = static_cast<size_t>(&e - entries.data()) + 1;
    return next < entries.size() && entries[next].depth > e.depth;
}

// MergeInput is one of Merge's three inputs: its entries, read from the
// caller's manifest until shareListings has to add to them, and those
// entries by full path.
struct MergeInput {
    const std::vector<Entry> *entries;
    std::vector<Entry> own;
    std::map<std::string, const Entry *> paths;

    explicit MergeInput(const Manifest &m) : entries(&m.Entries()), paths(EntryPaths(m.Entries())) {}
    MergeInput(const MergeInput &) = delete;
    MergeInput &operator=(const MergeInput &) = delete;

    const Entry *at(const std::string &p) const {
        auto it = paths.find(p);
        return it != paths.end() ? it->second : nullptr;
    }
    bool byRef(const Entry *e) const { return e && detail::carriedByRef(*entries, *e); }
};

// childrenOf returns copies of the entries directly under e, one of entries.
static std::vector<Entry> childrenOf(const std::vector<Entry> &entries, const Entry &e) {
    std::vector<Entry> kids;
    for (auto i = static_cast<size_t>(&e - entries.data()) + 1;
         i < entries.size() && entries[i].depth > e.depth; i++)
        if (entries[i].depth == e.depth + 1)
            kids.push_back(entries[i]);
    return kids;
}

// statesAll reports whether kids, one directory's children, name every
// directory among them by a C4 ID. Where one is null, what that directory
// holds was never stated, so two inputs with this listing can still differ
// in it.
static bool statesAll(const std::vector<Entry> &kids) {
    return std::none_of(kids.begin(), kids.end(), [](const Entry &k) { return k.IsDir() && k.id.IsNil(); });
}

// listingID is the C4 ID of the listing that kids, one directory's children,
// make.
static c4::ID listingID(const std::vector<Entry> &kids) {
    Manifest listing;
    for (const auto &k : kids)
        listing.AddEntry(entryAtDepth(k, 0));
    return listing.ComputeC4ID();
}

// shareListings lists every directory one input carries by reference from
// another that lists the directory at the same path: one C4 ID is one
// listing. Each input's children there are tried in turn, and used only when
// they are the listing that C4 ID names and state every directory among
// them. The caller's manifests are not changed. As the Go reference's
// shareListings.
static void shareListings(const std::vector<MergeInput *> &inputs) {
    for (bool shared = true; shared;) {
        shared = false;
        std::set<std::string> wanted; // the paths of the directories by reference
        for (const auto *in : inputs)
            for (const auto &kv : in->paths)
                if (in->byRef(kv.second))
                    wanted.insert(kv.first);

        // Keyed by the C4 ID the children make, never by the one their
        // directory's line states: it may be listed in part, or edited.
        std::map<std::pair<std::string, c4::ID>, std::vector<Entry>> listed;
        for (const auto &p : wanted) {
            for (const auto *in : inputs) {
                const Entry *e = in->at(p);
                if (!e || !e->IsDir() || e->id.IsNil())
                    continue;
                auto kids = childrenOf(*in->entries, *e);
                if (!kids.empty() && statesAll(kids))
                    listed.emplace(std::make_pair(p, listingID(kids)), std::move(kids));
            }
        }

        for (auto *in : inputs) {
            std::map<const Entry *, const std::vector<Entry> *> add;
            for (const auto &p : wanted) {
                const Entry *e = in->at(p);
                if (!in->byRef(e))
                    continue;
                auto it = listed.find({p, e->id});
                if (it != listed.end())
                    add[e] = &it->second;
            }
            if (add.empty())
                continue;
            std::vector<Entry> grown;
            for (const auto &e : *in->entries) {
                grown.push_back(e);
                auto it = add.find(&e);
                if (it != add.end())
                    grown.insert(grown.end(), it->second->begin(), it->second->end());
            }
            in->own = std::move(grown);
            in->entries = &in->own;
            in->paths = EntryPaths(in->own);
            shared = true;
        }
    }
}

// needsListing reports whether merging the directory at p needs the listing
// of one that is carried by reference. shareListings has run, so no input
// lists a directory that another carries by the same C4 ID. It does not
// where:
//   - only one side has the directory and the base doesn't: its line is kept;
//   - the base doesn't have it, and both sides have the same directory by C4
//     ID, which one of them lists: what it lists is the result;
//   - every input that has it carries the same directory, by C4 ID: its line
//     is kept, or it is gone where one side removed it;
//   - the base and one side carry the same directory and the other side's is
//     listed: that side's directory is the result, whole.
// As the Go reference's needsListing.
static bool needsListing(const std::string &p, const MergeInput &base, const MergeInput &local,
                         const MergeInput &remote)
{
    const Entry *b = base.at(p);
    const Entry *l = local.at(p);
    const Entry *r = remote.at(p);
    const bool b_ref = base.byRef(b), l_ref = local.byRef(l), r_ref = remote.byRef(r);
    if (!b_ref && !l_ref && !r_ref)
        return false;
    if (!b && (!l || !r))
        return false;
    if ((!b || b_ref) && (!l || l_ref) && (!r || r_ref)) {
        const Entry *first = b ? b : l ? l : r;
        return (l && l->id != first->id) || (r && r->id != first->id);
    }
    if (!b) { // one side lists it, the other carries it by reference
        const MergeInput &lists = l_ref ? remote : local;
        const Entry &e = l_ref ? *r : *l;
        return l->id != r->id || listingID(childrenOf(*lists.entries, e)) != e.id;
    }
    if (b_ref && l_ref && r)
        return b->id != l->id;
    if (b_ref && r_ref && l)
        return b->id != r->id;
    return true;
}

// carriedWhole reports whether the directory at p, which the merge result
// lists nothing under, is what each input that has it says: nothing listed
// under it there either, and one C4 ID throughout. (Where one of them is
// null, what the directory holds was never stated, and its line is kept.)
// As the Go reference's carriedWhole.
static bool carriedWhole(const std::string &p, const std::vector<MergeInput *> &inputs) {
    const Entry *first = nullptr;
    bool same = true, null = false;
    for (const auto *in : inputs) {
        const Entry *e = in->at(p);
        if (!e)
            continue;
        if (listsChildren(*in->entries, *e))
            return false;
        first = first ? first : e;
        same = same && e->id == first->id;
        null = null || e->id.IsNil();
    }
    return same || null;
}

MergeResult Merge(const Manifest &base, const Manifest &local, const Manifest &remote) {
    detail::requireWhole(base, "Merge");
    detail::requireWhole(local, "Merge");
    detail::requireWhole(remote, "Merge");
    MergeInput base_in(base), local_in(local), remote_in(remote);
    shareListings({&base_in, &local_in, &remote_in});

    // Collect all unique paths
    std::set<std::string> all_set;
    for (const auto *in : {&base_in, &local_in, &remote_in})
        for (const auto &kv : in->paths) all_set.insert(kv.first);

    // Merge reads no store, so where the answer depends on what a directory
    // carried by reference holds it is refused, naming the first such
    // directory. Through 1.0.28 it was taken for an empty one, and what it
    // holds was left out.
    for (const auto &p : all_set) {
        if (needsListing(p, base_in, local_in, remote_in))
            throw std::runtime_error("c4m: unresolved external base: the folder " + p +
                                     " is carried by reference: what it holds is needed to merge it; "
                                     "describe it in full (c4 cat -r)");
    }

    std::map<std::string, Entry> merged;
    std::vector<Conflict> conflicts;

    for (const auto &p : all_set) {
        const Entry *b = base_in.at(p);
        const Entry *l = local_in.at(p);
        const Entry *r = remote_in.at(p);

        // Only one side has it
        if (!b && l && !r) {
            merged[p] = *l;
            continue;
        }
        if (!b && !l && r) {
            merged[p] = *r;
            continue;
        }

        // Both added
        if (!b && l && r) {
            if (mergeEqual(*l, *r)) {
                merged[p] = *l;
            } else {
                addConflict(merged, conflicts, p, l, r);
            }
            continue;
        }

        // All three exist
        if (b && l && r) {
            bool l_changed = !mergeEqual(*b, *l);
            bool r_changed = !mergeEqual(*b, *r);
            if (!l_changed && !r_changed) {
                merged[p] = *b;
            } else if (l_changed && !r_changed) {
                merged[p] = *l;
            } else if (!l_changed && r_changed) {
                merged[p] = *r;
            } else {
                if (mergeEqual(*l, *r)) {
                    merged[p] = *l; // converged
                } else {
                    addConflict(merged, conflicts, p, l, r);
                }
            }
            continue;
        }

        // Remote deleted
        if (b && l && !r) {
            if (mergeEqual(*b, *l)) {
                // Unchanged locally, remote deleted -> delete
            } else {
                addConflict(merged, conflicts, p, l, nullptr);
            }
            continue;
        }

        // Local deleted
        if (b && !l && r) {
            if (mergeEqual(*b, *r)) {
                // Unchanged remotely, local deleted -> delete
            } else {
                addConflict(merged, conflicts, p, nullptr, r);
            }
            continue;
        }

        // Both deleted
        if (b && !l && !r) {
            // Agreement: both deleted
            continue;
        }
    }

    // A file and a directory of one name, one from each side, are a
    // conflict too. Through 1.0.26 nothing was reported and the result
    // named both, which no directory can hold.
    reportKindClashes(merged, conflicts, local_in.paths, remote_in.paths);

    // Ensure parent directories exist
    ensureDirs(merged);

    // Rebuild manifest from merged map. The map's order is the full paths'
    // byte order, in which a directory precedes everything under it and
    // those entries follow it together, as deriveDirs reads them.
    std::vector<Entry> entries;
    std::vector<const std::string *> paths; // each entry's full path
    for (const auto &kv : merged) {
        Entry e = kv.second;
        e.name = pathEntryName(kv.first);
        e.depth = pathToDepth(kv.first);
        entries.push_back(std::move(e));
        paths.push_back(&kv.first);
    }

    // Every directory that lists children, or that the merge emptied, has the
    // size and C4 ID derived from what the result holds. One whose derived C4
    // ID equals the same directory's in an input is unchanged and keeps that
    // input's time, a null one included: the line it was merged from first,
    // then local, remote and base. Any other takes the time of the merge.
    // One given with nothing listed by every input that has it (carried by
    // reference) keeps its line. Through 1.0.26 a merged directory kept one
    // input's line; through 1.0.28 one unchanged from an input other than
    // the first took the merge's time, and one the merge emptied kept its
    // line, C4 ID included, and so read as the directory it had been.
    const std::vector<MergeInput *> inputs = {&local_in, &remote_in, &base_in};
    std::vector<std::pair<size_t, c4::ID>> dirs;
    for (size_t i = 0; i < entries.size(); i++) {
        if (entries[i].IsDir() && (listsChildren(entries, entries[i]) || !carriedWhole(*paths[i], inputs)))
            dirs.emplace_back(i, entries[i].id);
    }
    const int64_t now = detail::mergeNow();
    detail::deriveDirs(entries, dirs, [&](size_t i) {
        for (const auto *in : inputs) {
            const Entry *e = in->at(*paths[i]);
            if (e && e->id == entries[i].id)
                return e->timestamp;
        }
        return now;
    });

    MergeResult result;
    for (auto &e : entries)
        result.merged.AddEntry(std::move(e));

    // The merged state carries the ID list of every range it holds, from
    // whichever input has it, and none for a range it does not, as a merge
    // carries a subdirectory's listing (Go's Merge, c4 #159; range-data
    // vector, merged.c4m). Through 2026-11-16 the result carried no lists,
    // so every folded range lost its frames' C4 IDs.
    detail::keepRangeData(result.merged, {&base.RangeData(), &local.RangeData(), &remote.RangeData()});

    result.conflicts = std::move(conflicts);
    return result;
}

} // namespace c4m
