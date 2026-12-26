// SPDX-License-Identifier: Apache-2.0
// C4M Format - C++ API
// Parser and encoder for .c4m files.
// Reference: Go implementation at github.com/Avalanche-io/c4/c4m

#ifndef C4_C4M_HPP
#define C4_C4M_HPP

#include "c4.hpp"

#include <cstdint>
#include <filesystem>
#include <iosfwd>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace c4m {

// Mode type bits (matching Go's os.FileMode layout for cross-language compat)
constexpr uint32_t ModeDir        = 0x80000000;
constexpr uint32_t ModeSymlink    = 0x08000000;
constexpr uint32_t ModeDevice     = 0x04000000;
constexpr uint32_t ModeNamedPipe  = 0x02000000;
constexpr uint32_t ModeSocket     = 0x01000000;
constexpr uint32_t ModeSetuid     = 0x00800000;
constexpr uint32_t ModeSetgid     = 0x00400000;
constexpr uint32_t ModeSticky     = 0x00200000;
constexpr uint32_t ModeCharDevice = 0x00100000;
constexpr uint32_t ModeTypeMask   = ModeDir | ModeSymlink | ModeDevice |
                                     ModeNamedPipe | ModeSocket | ModeCharDevice;
constexpr uint32_t ModePermMask   = 0777;

// Null sentinel: timestamp 0 (Unix epoch) means "unspecified"
constexpr int64_t NullTimestamp = 0;
// Null sentinel: size -1 means "unspecified"
constexpr int64_t NullSize = -1;

// Flow link direction
enum class FlowDirection {
    None = 0,        // No flow link
    Outbound,        // -> (content here propagates there)
    Inbound,         // <- (content there propagates here)
    Bidirectional,   // <> (bidirectional sync)
};

// A single entry in a .c4m manifest.
struct Entry {
    uint32_t mode = 0;         // Unix file mode (type + permission bits)
    int64_t timestamp = 0;     // Modification time (Unix seconds UTC), 0 = null
    int64_t size = 0;          // File size in bytes, -1 = null
    std::string name;          // File or directory name (dirs end with '/')
    std::string target;        // Symlink target (empty if not a symlink)
    c4::ID id;                 // Content identifier
    int depth = 0;             // Nesting depth (0 = root level)

    // Hard link marker: 0=none, -1=ungrouped (->), >0=group number (->N)
    int hard_link = 0;

    // Flow link: declares a cross-location data relationship.
    FlowDirection flow_direction = FlowDirection::None;
    std::string flow_target;   // Location reference (e.g., "nas:", "studio:plates/")

    // For sequences
    bool is_sequence = false;
    std::string pattern;       // Original sequence pattern

    bool IsDir() const;
    bool IsSymlink() const;
    bool HasNullValues() const;

    // Return the flow operator string ("->", "<-", "<>", or "")
    std::string FlowOperator() const;

    // Format as canonical c4m line (no indentation, no trailing newline).
    // Null mode renders as "-" (single dash).
    std::string Canonical() const;

    // Format with indentation (no trailing newline).
    // Null mode renders as "----------" in display format.
    std::string Format(int indent_width = 2) const;
};

// Tree index: lazily-built O(1) navigation structure for manifest entries.
struct TreeIndex {
    std::unordered_map<std::string, const Entry *> by_path;
    std::unordered_map<std::string, const Entry *> by_name;
    std::unordered_map<const Entry *, std::string> path_of;
    std::unordered_map<const Entry *, std::vector<const Entry *>> children;
    std::unordered_map<const Entry *, const Entry *> parent;
    std::vector<const Entry *> root;
};

// A parsed .c4m manifest.
//
// A c4m that opens with a bare C4 ID is a message fragment: it describes no
// tree by itself. It is made whole (its base chain constructed) before it is
// applied or read as a tree, and refused, naming what is missing, when its
// base chain cannot be fully constructed (the maintainer's ruling of
// 2026-12-16; the c4m specification, "First-Line Bare C4 ID (External Base
// Reference)"). In libc4 a fragment is a Manifest whose Base() is that C4 ID
// and whose entries are the patch over it. Parse reads one; Encode, WriteFile,
// CanonicalizeC4m and EncodePatch write its base line first; Base(),
// Version(), Entries(), AllEntries(), EntryCount(), RangeData(), Copy(),
// SortEntries() and the raw mutators (AddEntry, SetBase, SetVersion,
// SetRangeData, InvalidateIndex) read no tree and take one; ApplyPatch(base,
// fragment), given the base it names, makes it whole. Every other function
// that reads the entries as a tree (navigation, PathList, RemoveEntry,
// MoveEntry, Canonicalize, the C4 ID, the filters, Validate, PatchDiff,
// Diff, Merge, ApplyPatch with any other base, ResolvePatchChain of a chain
// over a base) throws std::runtime_error naming the base. Through 1.0.27 the
// encoders dropped the base line, so a fragment written out read back, in
// libc4 and in core, as a whole tree of only its section, and every other
// function took the section for the whole tree.
class Manifest {
public:
    Manifest() = default;

    // Parse from string. A chain is resolved: each patch section's opening
    // bare C4 ID must name the state the sections before it make, or Parse
    // throws std::runtime_error naming both C4 IDs, as for its other format
    // errors. A c4m that opens with a bare C4 ID is a message fragment: Parse
    // keeps that ID as Base() and its section as the entries, and refuses a
    // second section, naming the base, since only the base could resolve it.
    static Manifest Parse(std::string_view data);

    // Parse from file
    static Manifest ParseFile(const std::filesystem::path &path);

    // Parse from stream
    static Manifest Parse(std::istream &stream);

    // Encode to canonical c4m format (entry-only, no header)
    std::string Encode() const;

    // Write to file
    void WriteFile(const std::filesystem::path &path) const;

    // Sort entries (files before dirs at each level, natural sort within)
    void SortEntries();

    // Validate manifest structure (throws on error). A well-formed fragment
    // is not a whole tree: Validate throws, saying it is a fragment and
    // naming its base.
    void Validate() const;

    // Access fields
    const std::string &Version() const { return version_; }
    // The base a message fragment names (its opening bare C4 ID); nil for a
    // whole tree.
    const c4::ID &Base() const { return base_; }
    const std::vector<Entry> &Entries() const { return entries_; }
    size_t EntryCount() const { return entries_.size(); }

    // Flat list of all entry pointers
    std::vector<const Entry *> AllEntries() const;

    // Lookup by full path (e.g., "src/main.go") via tree index (O(1)).
    const Entry *GetEntry(const std::string &path) const;

    // Lookup by bare entry name (e.g., "main.go"). Last one wins if ambiguous.
    const Entry *GetEntryByName(const std::string &name) const;

    // Full path of an entry within the manifest ("" if not found).
    std::string EntryPath(const Entry *e) const;

    // Direct children of a directory entry.
    std::vector<const Entry *> Children(const Entry *e) const;

    // Parent directory of an entry (nullptr for root-level entries).
    const Entry *Parent(const Entry *e) const;

    // Sibling entries (same parent, excluding the entry itself).
    std::vector<const Entry *> Siblings(const Entry *e) const;

    // Ancestors from immediate parent to root (inner-to-outer order).
    // For "a/b/c/deep.txt" returns [c/, b/, a/].
    std::vector<const Entry *> Ancestors(const Entry *e) const;

    // All entries nested under a directory, recursively.
    std::vector<const Entry *> Descendants(const Entry *e) const;

    // All depth-0 entries.
    std::vector<const Entry *> Root() const;

    // Entries at a specific depth.
    std::vector<const Entry *> GetEntriesAtDepth(int depth) const;

    // Sorted list of all full entry paths.
    std::vector<std::string> PathList() const;

    // Computed C4 ID of the canonical form.
    c4::ID RootID() const;

    // Computed C4 ID of the manifest (canonicalize + sort + hash root entries).
    // A fragment has none until it is made whole: it throws, naming the base.
    c4::ID ComputeC4ID() const;

    // Mutators
    void AddEntry(Entry e);
    void SetVersion(const std::string &v) { version_ = v; }
    void SetBase(const c4::ID &id) { base_ = id; }

    // Inline range data: a folded sequence's ID list (the bare concatenation
    // of its members' C4 IDs, 90 characters each), keyed by the list's C4
    // ID, which is the sequence entry's C4 ID (SPECIFICATION.md, "Inline
    // Range Data"). Parse keeps the lines that trail the entries; Encode
    // writes them back after the entries, sorted by ID, as Go's encoder
    // does. They are not part of the manifest's identity.
    const std::map<c4::ID, std::string> &RangeData() const { return range_data_; }
    void SetRangeData(const c4::ID &id, const std::string &list) { range_data_[id] = list; }

    // Remove an entry, found by pointer identity, and everything under it. A
    // directory left with nothing in it is stated as an empty directory; the
    // size and C4 ID of any other directory above it are as they were: derive
    // them again before using them. An entry that is not in the manifest is
    // ignored. Through 1.0.28 a directory it emptied kept its C4 ID, which
    // with nothing listed is how a c4m gives a whole directory as one line.
    void RemoveEntry(const Entry *e);

    // Move an entry, and everything under it, to a new parent with a new name
    // (a directory's ends in "/"; it is not added). If new_parent is nullptr
    // the entry moves to the root. A directory left with nothing in it is
    // stated as an empty directory; the size and C4 ID of every other
    // directory it leaves or enters, and of those above them, are as they
    // were: derive them again before using them. Throws std::runtime_error,
    // the manifest unchanged, when new_parent is carried by reference (its
    // line and C4 ID, nothing listed under it), naming it; when it is the
    // entry or is under it; and when it already holds something else by that
    // name, a file or a directory: remove that first to replace it. An entry
    // or a new_parent that is not in the manifest leaves it as it was.
    // Through 1.0.28 the entry's depth changed and its place did not, so it
    // stayed in its directory or went into whichever one came before it.
    void MoveEntry(const Entry *e, const Entry *new_parent,
                   const std::string &new_name);

    // Deep copy of the manifest.
    Manifest Copy() const;

    // Derive each null directory size from its children. A directory's
    // timestamp is its own and is never filled from its children's.
    void Canonicalize();

    // Force the tree index to be rebuilt on next access.
    void InvalidateIndex();

    // The c4m of the filesystem holding exactly the entries whose bare name
    // matches pattern (a simple glob of * and ?), and every directory above
    // one: each the source's line, a directory's size and C4 ID derived from
    // what the result holds, an unchanged directory keeping its time and a
    // changed one taking the time of the call. Through 1.0.26 the matches
    // alone, with no directory above them.
    //
    // A name can be in any directory, so it throws std::runtime_error,
    // naming one, when the c4m carries a directory by reference (its line
    // and C4 ID, nothing listed under it): describe it in full first.
    // Through 1.0.28 what such a directory holds was left out, silently.
    Manifest FilterByPath(const std::string &pattern) const;

    // The same, for the entries whose full path starts with prefix
    // ("shots/" keeps shots/ and everything under it). A directory carried
    // by reference is kept as its line when prefix selects all of it; when
    // prefix names something in it, FilterByPrefix throws as FilterByPath
    // does. Through 1.0.28 the first came out as an empty directory, and the
    // second gave nothing.
    Manifest FilterByPrefix(const std::string &prefix) const;

private:
    std::string version_ = "1.0";
    std::vector<Entry> entries_;
    c4::ID base_;
    std::map<c4::ID, std::string> range_data_;
    mutable std::unique_ptr<TreeIndex> index_;

    const TreeIndex &ensureIndex() const;
    void invalidateIndex();
};

// -----------------------------------------------------------------------
// Operation result types
// -----------------------------------------------------------------------

// PatchResult: output of PatchDiff — the delta between two manifests.
struct PatchResult {
    Manifest patch;  // Entries constituting the patch delta
    c4::ID oldID;    // C4 ID of the old state
    c4::ID newID;    // C4 ID of the new state

    bool IsEmpty() const { return patch.EntryCount() == 0; }
};

// DiffResult: categorized comparison of two manifests.
struct DiffResult {
    Manifest added;
    Manifest removed;
    Manifest modified;
    Manifest same;

    bool IsEmpty() const {
        return added.EntryCount() == 0 &&
               removed.EntryCount() == 0 &&
               modified.EntryCount() == 0;
    }
};

// PatchSection: one section of a patch chain (base or delta).
struct PatchSection {
    // The bare C4 ID opening this section: the state the sections before it
    // make; on the first section, the base a message fragment names, or nil
    // for a chain that starts with a whole tree.
    c4::ID baseID;
    std::vector<Entry> entries;   // Entries in this section
    // The inline ID lists written in this section, after its entries, keyed
    // by each list's own C4 ID (Go's PatchSection.RangeData).
    std::map<c4::ID, std::string> rangeData;
};

// Conflict: a merge conflict where both sides changed the same path.
struct Conflict {
    std::string path;            // Full path (e.g., "footage/shot01.mov")
    Entry localEntry;            // Zero-mode sentinel if side deleted
    Entry remoteEntry;           // Zero-mode sentinel if side deleted
    bool localDeleted = false;   // True if local side deleted
    bool remoteDeleted = false;  // True if remote side deleted
};

// -----------------------------------------------------------------------
// Operations — free functions matching Go reference
// -----------------------------------------------------------------------

// PatchDiff compares old and new manifests, producing a patch delta. A
// directory either side carries by reference (its line and C4 ID, nothing
// listed under it) is compared by its C4 ID: one C4 ID on both sides is the
// same directory; with two, PatchDiff throws std::runtime_error naming it,
// since what it holds is not here to compare. Through 1.0.28 it was taken
// for empty, and the patch did not make the new state.
PatchResult PatchDiff(const Manifest &old_m, const Manifest &new_m);

// ApplyPatch applies patch entries to a base manifest. Identical with no
// children under it = removal (entry and subtree); identical directory with
// children under it = deepening (entry kept, children applied recursively);
// otherwise replace; new path = addition. A patch that names its base (a
// message fragment) is applied only to that base: given any other, it throws,
// naming both C4 IDs, before anything is built. A fragment given as the
// base throws, naming its base. A patch that lists something under a
// directory the base carries by reference throws, naming the directory: its
// changes are to a listing that is not here. So does one that restates a
// directory whose children the base lists by another C4 ID with nothing
// under it. Through 1.0.28 both gave a directory whose line named other
// contents.
//
// A directory line the patch adds or changes, with children under it and a
// C4 ID, must state the C4 ID of what the directory lists once the whole
// patch is applied and, when its size is not null, the size its contents
// give. One that doesn't throws, naming the directory, what its line states
// and what was found; neither is ever derived again to fit. A line restated
// byte for byte is not checked, nor is one with a null C4 ID. Through 1.0.28
// such a patch was applied, and the wrong line kept.
//
// Parse and ResolvePatchChain apply each section by these rules.
Manifest ApplyPatch(const Manifest &base, const Manifest &patch);

// Diff compares two manifests and returns categorized results. A directory
// either side carries by reference is compared as PatchDiff compares it: one
// C4 ID on both sides is the same directory, with no difference inside it;
// with two, Diff throws std::runtime_error naming it.
//
// Entries are matched by full path; through 1.0.28 by bare name, so one of
// two namesakes in different directories stood for both. Each part is the
// set of entries in that category in tree order, each at its depth in its
// own manifest, with none of the directories above it: a set of differences,
// not a c4m to write. For a c4m of a change, use PatchDiff.
DiffResult Diff(const Manifest &a, const Manifest &b);

// EntryPaths builds a map from full path to entry pointer.
std::map<std::string, const Entry *> EntryPaths(const std::vector<Entry> &entries);

// EncodePatch encodes a PatchResult as c4m text: the old state's ID (or, for
// a patch that names its base, that base; an oldID naming another state
// throws), the
// entries, then the inline ID lists of the ranges the patch adds or changes
// (pr.patch.RangeData()). The new state's ID is never written: a c4m file
// never ends with its own ID (2026-11-08); the patch resolves to pr.newID.
std::string EncodePatch(const PatchResult &pr);

// DecodePatchChain parses c4m text into sections separated by bare C4 ID lines.
// Each section keeps the inline ID lists written in it. Two bare C4 IDs in a
// row that differ can't both name one state, and throw std::runtime_error.
// Text that opens with a bare C4 ID is a message fragment: its first
// section's baseID is that base, and ResolvePatchChain refuses it until the
// base's entries are put first.
std::vector<PatchSection> DecodePatchChain(std::istream &input);
std::vector<PatchSection> DecodePatchChain(std::string_view data);

// ResolvePatchChain applies patches sequentially. stopAt=0 means all. A
// chain whose first section names a base (a message fragment) throws,
// naming it: to
// resolve one, put the base's entries first, as a section with no base ID.
// The
// result carries the ID list of every range it holds, from whichever
// section carried it, and none for a range a patch removed. A section whose
// opening C4 ID names a state other than the one the sections before it
// make throws std::runtime_error naming both, before anything is returned.
Manifest ResolvePatchChain(const std::vector<PatchSection> &sections, int stopAt = 0);

// Merge performs a three-way merge. Returns merged manifest and conflicts.
// A file both sides changed differently is a conflict: the newer keeps the
// name, the other is kept as NAME.conflict. A file on one side and a
// directory of the same name on the other is a conflict on that name, both
// entries kept as they are, so the result names both, which no directory
// can hold: resolve every conflict before using it. A file whose C4 ID is
// null is the same change as another only when their lines are identical.
// Every directory the merge changes has the size and C4 ID derived from
// what the result holds and the time of the merge; one unchanged from any
// input (its derived C4 ID equals that input's) keeps that input's time. One
// the merge leaves with nothing in it is an empty directory, size 0 with the
// empty listing's C4 ID; through 1.0.28 it kept its old line.
// A directory carried by reference (its line and C4 ID, nothing listed under
// it) is listed from another input whose listing at the same path has that
// C4 ID, unless a directory in that listing has a null C4 ID (what it holds
// was never stated). Otherwise it keeps its line where the answer doesn't depend on
// what it holds, and where it does, Merge throws std::runtime_error naming
// the directory: it reads no store. Through 1.0.28 such a directory was taken
// for an empty one and its files were left out.
struct MergeResult {
    Manifest merged;
    std::vector<Conflict> conflicts;
};
MergeResult Merge(const Manifest &base, const Manifest &local, const Manifest &remote);

// -----------------------------------------------------------------------
// Utilities
// -----------------------------------------------------------------------

// Natural sort: numeric segments compared as integers.
// "file2.txt" < "file10.txt"
bool NaturalLess(const std::string &a, const std::string &b);

// Mode string conversion
std::string FormatMode(uint32_t mode);
uint32_t ParseMode(const std::string &s);

// Timestamp conversion (RFC3339 UTC)
std::string FormatTimestamp(int64_t unix_seconds);
int64_t ParseTimestamp(const std::string &s);

// SafeName encoding (Universal Filename Encoding, three-tier system).
// Tier 1: printable UTF-8 passthrough (except currency sign U+00A4 and backslash).
//   Printable is Go's unicode.IsPrint pinned to Unicode 17.0.0 (letters,
//   marks, numbers, punctuation, symbols, and U+0020), read from an
//   embedded table, never from the platform, so a name encodes the same
//   way on every build.
// Tier 2: backslash escapes: \0, \t, \n, \r, \\
// Tier 3: non-printable bytes as braille U+2800-U+28FF between currency sign delimiters
std::string SafeName(const std::string &raw);

// UnsafeName reverses SafeName encoding.
std::string UnsafeName(const std::string &encoded);

// EscapeField applies c4m field-boundary escaping on top of SafeName:
// space -> "\ ", double-quote -> "\"", and for non-sequences, [ -> "\[", ] -> "\]".
std::string EscapeField(const std::string &name, bool is_sequence);

// UnescapeField reverses EscapeField (field-boundary unescaping only).
std::string UnescapeField(const std::string &escaped);

// -----------------------------------------------------------------------
// c4m Detection
// -----------------------------------------------------------------------

// LooksLikeC4m performs the cheap Phase 1 heuristic: skip leading spaces,
// check if the first non-space byte is a valid c4m mode character
// ('-', 'd', 'l', 'p', 's', 'b', 'c'). Returns true if content might be
// c4m and deserves a full parse attempt.
[[deprecated("Since 1.0.27 nothing in libc4 identifies by this; to be removed in a later release")]]
bool LooksLikeC4m(std::string_view data);

// CanonicalizeC4m attempts to parse data as c4m. On success, returns the
// canonical encoding (sorted, deterministic). On failure, returns empty.
// Returns text, not an ID; nothing in libc4 identifies by it since 1.0.27.
[[deprecated("Since 1.0.27 nothing in libc4 identifies by this; to normalise, use Manifest::Parse(data).Encode(); to be removed in a later release")]]
std::string CanonicalizeC4m(std::string_view data);

} // namespace c4m

#endif // C4_C4M_HPP
