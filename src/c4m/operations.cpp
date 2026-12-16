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

// diffTree recursively compares children at a given depth, emitting patch entries.
static void diffTree(const std::vector<Entry> &old_entries,
                     const std::vector<Entry> &new_entries,
                     const std::vector<const Entry *> &old_children,
                     const std::vector<const Entry *> &new_children,
                     int depth,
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
            diffTree(old_entries, new_entries, old_kids, new_kids, depth + 1, child_entries);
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
            diffTree(old_entries, new_entries, old_kids, new_kids, depth + 1, result);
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
    diffTree(old_m.Entries(), new_m.Entries(), old_root, new_root, 0, entries);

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

struct PatchNode {
    Entry entry;
    std::map<std::string, PatchNode> children;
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

static void applyPatchTree(PatchNode &base, const PatchNode &patch) {
    for (const auto &kv : patch.children) {
        const auto &name = kv.first;
        const auto &p_node = kv.second;

        auto b_it = base.children.find(name);

        if (b_it == base.children.end()) {
            // Addition: graft entire subtree
            base.children[name] = p_node;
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

        // Clobber: replace entry
        b_node.entry = p_node.entry;

        // For directories, recurse to apply child-level changes
        if (b_node.entry.IsDir() && p_node.entry.IsDir())
            applyPatchTree(b_node, p_node);
    }
}

static void flattenPatchTree(const PatchNode &node, int depth, std::vector<Entry> &result) {
    for (const auto &kv : node.children) {
        Entry e = kv.second.entry;
        e.depth = depth;
        result.push_back(e);
        if (kv.second.entry.IsDir())
            flattenPatchTree(kv.second, depth + 1, result);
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
            throw std::runtime_error("c4m: patch ID does not match prior content: the fragment names its base " +
                                     patch.Base().String() + "; the manifest given as its base is " +
                                     given.String() + "; nothing was applied");
    }
    PatchNode base_tree = buildPatchTree(base);
    PatchNode patch_tree = buildPatchTree(patch);
    applyPatchTree(base_tree, patch_tree);

    std::vector<Entry> entries;
    flattenPatchTree(base_tree, 0, entries);

    Manifest result;
    for (auto &e : entries)
        result.AddEntry(std::move(e));
    result.SortEntries();
    // The lists of the ranges the result holds, from either side, as Go's
    // ApplyPatch (c4 #159). Through 2026-11-16 every list of both sides was
    // kept, so a range the patch removed kept its list in the result.
    detail::keepRangeData(result, {&base.RangeData(), &patch.RangeData()});
    return result;
}

// -----------------------------------------------------------------------
// Diff
// -----------------------------------------------------------------------

DiffResult Diff(const Manifest &a, const Manifest &b) {
    detail::requireWhole(a, "Diff");
    detail::requireWhole(b, "Diff");
    // Build name maps
    std::unordered_map<std::string, const Entry *> a_map, b_map;
    for (const auto &e : a.Entries())
        a_map[e.name] = &e;
    for (const auto &e : b.Entries())
        b_map[e.name] = &e;

    DiffResult result;

    // Check entries in A
    for (const auto &kv : a_map) {
        auto b_it = b_map.find(kv.first);
        if (b_it != b_map.end()) {
            if (entriesEqual(*kv.second, *b_it->second))
                result.same.AddEntry(*kv.second);
            else
                result.modified.AddEntry(*b_it->second);
        } else {
            result.removed.AddEntry(*kv.second);
        }
    }

    // Check entries only in B (added)
    for (const auto &kv : b_map) {
        if (a_map.find(kv.first) == a_map.end())
            result.added.AddEntry(*kv.second);
    }

    result.added.SortEntries();
    result.removed.SortEntries();
    result.modified.SortEntries();
    result.same.SortEntries();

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
            throw std::runtime_error("c4m: patch ID does not match prior content: the fragment names its base " +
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

// isBareC4ID: exactly 90 chars starting with "c4"
static bool isBareC4ID(const std::string &s) {
    return s.size() == 90 && s[0] == 'c' && s[1] == '4';
}

// isInlineIDList: length > 90, multiple of 90, starts with "c4"
static bool isInlineIDList(const std::string &s) {
    size_t n = s.size();
    if (n <= 90 || n % 90 != 0 || s[0] != 'c' || s[1] != '4')
        return false;
    // Verify each 90-char chunk starts with "c4"
    for (size_t i = 0; i < n; i += 90) {
        if (s[i] != 'c' || s[i + 1] != '4')
            return false;
    }
    return true;
}

// readLine: read one line, strip \r
static bool readChainLine(std::istream &in, std::string &line) {
    if (!std::getline(in, line))
        return false;
    if (!line.empty() && line.back() == '\r')
        line.pop_back();
    return true;
}

std::vector<PatchSection> DecodePatchChain(std::istream &input) {
    std::vector<PatchSection> sections;
    PatchSection current;
    bool first_line = true;
    int indent_width = -1;
    std::string line;

    int line_num = 0;
    while (readChainLine(input, line)) {
        line_num++;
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

MergeResult Merge(const Manifest &base, const Manifest &local, const Manifest &remote) {
    detail::requireWhole(base, "Merge");
    detail::requireWhole(local, "Merge");
    detail::requireWhole(remote, "Merge");
    auto base_map = EntryPaths(base.Entries());
    auto local_map = EntryPaths(local.Entries());
    auto remote_map = EntryPaths(remote.Entries());

    // Collect all unique paths
    std::set<std::string> all_set;
    for (const auto &kv : base_map) all_set.insert(kv.first);
    for (const auto &kv : local_map) all_set.insert(kv.first);
    for (const auto &kv : remote_map) all_set.insert(kv.first);

    std::map<std::string, Entry> merged;
    std::vector<Conflict> conflicts;

    for (const auto &p : all_set) {
        auto b_it = base_map.find(p);
        auto l_it = local_map.find(p);
        auto r_it = remote_map.find(p);
        const Entry *b = (b_it != base_map.end()) ? b_it->second : nullptr;
        const Entry *l = (l_it != local_map.end()) ? l_it->second : nullptr;
        const Entry *r = (r_it != remote_map.end()) ? r_it->second : nullptr;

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
    reportKindClashes(merged, conflicts, local_map, remote_map);

    // Ensure parent directories exist
    ensureDirs(merged);

    // Rebuild manifest from merged map. The map's order is the full paths'
    // byte order, in which a directory precedes everything under it and
    // those entries follow it together, as deriveDirs reads them.
    std::vector<Entry> entries;
    for (const auto &kv : merged) {
        Entry e = kv.second;
        e.name = pathEntryName(kv.first);
        e.depth = pathToDepth(kv.first);
        entries.push_back(std::move(e));
    }

    // Every directory the merge changes has the size and C4 ID derived from
    // what the result holds and the time of the merge; one it doesn't
    // change, and one carried by reference (no children listed), keep their
    // lines. Through 1.0.26 a merged directory kept one input's line.
    std::vector<std::pair<size_t, c4::ID>> dirs;
    for (size_t i = 0; i < entries.size(); i++) {
        if (entries[i].IsDir() && i + 1 < entries.size() && entries[i + 1].depth > entries[i].depth)
            dirs.emplace_back(i, entries[i].id);
    }
    detail::deriveDirs(entries, dirs, detail::mergeNow());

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
