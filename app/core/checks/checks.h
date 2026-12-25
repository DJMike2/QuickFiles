// The checks every file, folder and plan passes before the organizer reads or moves anything.
#pragma once

#include "collections.h"
#include "filesystem/files.h"
#ifdef __APPLE__
#include "filesystem/mac_items.h"
#endif
#include "organizer/plan.h"

#include <unordered_set>

// ---- names (naming.cpp)

// Whether a file or folder name is portable across supported systems.
bool is_valid_filename(const Text &name);
// A relative path with "/" between its parts, each a valid filename; either slash separates them as given.
Text relative(const Text &value);

// ---- protected locations (blocked_paths.cpp)

// Path(path).expanduser().resolve()
Text resolve_safe(const Text &path);
std::vector<Text> blocked_roots();
// System locations ignore case on Mac and Windows. User path containment stays strict on Mac.
Text protection_key(const Text &path);
// blocked_roots(), resolved and converted to protection keys.
std::shared_ptr<const std::vector<Text>> protected_roots();
bool is_blocked(const Text &path);
#ifdef __APPLE__
// A package or placeholder, including when it appears inside a folder being compared.
bool protected_mac_path(const Text &path);
#endif
// Whether the folder may be selected, and the reason when it may not.
std::pair<bool, Text> validate_root_selection(const Text &root);

// ---- items (paths.cpp)

// The item's path once it may be moved (checked_path) or read (checked_read_path).
Text checked_path(const Text &root, const Text &relative);
Text checked_read_path(const Text &root, const Text &given);
// checked_path for an item given by its full path below the selected folder.
Text checked_item(const Text &root, const Text &path);

// checked_read_path for a top-down walk of a validated, resolved root that enters only the folders
// this accepts. Those are real folders inside the root, so an entry resolves to itself unless it is
// a link, and only protected locations inside the root can contain it.
class WalkCheck {
public:
    explicit WalkCheck(const Text &root);
    // For an entry's path below the root and its full path.
    bool allowed(const Text &relative, const Text &path) const;

private:
    std::vector<Text> prefixes;  // the protected locations inside the root, as "folder/"
};

// ---- folders (folders.cpp)

// What is compared of an entry: a folder is its identity (its contents have their own record, and
// moves change its times), a file also its size and times.
State entry_state(const Info &info);
// entry_state as the list the journal holds.
Json recorded_state(const Info &info);
// What a plan remembers of a source: [device, inode, size, modified, changed].
Json identity(const Info &info);

struct Listing {
    Info info;
    std::vector<std::pair<Text, Info>> entries;
};

// The folder and every entry directly inside it.
Listing read_directory(const Text &path);
// The folder's identity and the state of every entry directly inside it, as the journal holds them:
// {"identity": [...], "entries": {name: [...]}}.
Json directory_state(const Text &path);
FolderRecord record_of(const Listing &listing);
// The records as the journal holds them: {key: {"identity": [...], "entries": {name: [...]}}}.
FolderRecords folder_records(const Json &authorization);

// While building a preview only, omit files changed since the survey and retain unaffected actions.
void refresh_preview(OrganizationPlan &plan, Json &authorization);

class FolderAuthorization {
public:
    // root is already resolved.
    FolderAuthorization(Text root, const FolderRecords &records);
    FolderAuthorization(const FolderAuthorization &) = delete;
    FolderAuthorization &operator=(const FolderAuthorization &) = delete;

    // What undo needs from the records, {key: {"identity": ...}}; null while the journal holds it.
    Json journal_state() const;
    // The journal now holds journal_state(); it is saved again once a folder is created or removed.
    void journal_saved() { journal_current = true; }
    // Apply has checked the whole plan against every folder and starts moving. Each file is still
    // checked by itself right before its move.
    void begin_moves() { moving = true; }
    // checked: the folders already confirmed in one pass, when the caller keeps them.
    void check(const Text &path, bool fresh = true, std::unordered_set<Text> *checked = nullptr);
    void created(const Text &path);
    void removed(const Text &source);
    void moved(const Text &source, const Text &destination);

private:
    Text key(const Text &path) const;
    FolderRecord &at(const Text &record_key);
    void forget(const Text &path);
    const std::vector<std::pair<Text, Text>> &folders_above(const Text &path);
    bool unchanged(const Text &folder, const Text &folder_key, const FolderRecord &record);

    Text root;
    Ordered<Text, FolderRecord> records;
    std::unordered_map<Text, std::vector<std::pair<Text, Text>>> chains;
    std::unordered_map<Text, double> read_at;
    bool journal_current = false, moving = false;
};

// ---- plans (validator.cpp)

struct ValidationReport {
    std::vector<PlanAction> valid_actions;
    std::vector<std::pair<PlanAction, Text>> rejected_actions;  // each with the reason
    std::vector<Text> warnings;
};

class Validator {
public:
    explicit Validator(const Text &root, bool shortcuts_movable = false, bool executables_movable = false);
    // folders: the plan's records as apply keeps them; the plan's own when none are given.
    // fresh=false trusts the folder snapshots and only confirms each folder is the same directory.
    ValidationReport validate_plan(const OrganizationPlan &plan, FolderAuthorization *folders = nullptr, bool fresh = true) const;

    Text root;  // the selected folder, resolved
    bool shortcuts_movable, executables_movable;
};
