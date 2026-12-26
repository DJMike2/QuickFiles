// Grouping turns file descriptions into proposed destinations. Order matters: each step gets
// the files left by earlier decisions unless it is checking the arrangement as a whole.
//
// 1. Prefer existing folders. Confirm each addition separately and look for a fitting subfolder.
// 2. Group by the first named thing, combine alternate spellings, then consider secondary names.
// 3. Keep numbered series together and look for a shared purpose among readable files.
// 4. Group remaining files by kind, merge equivalent folders and reconsider unplaced files.
// 5. Refine mixed folder names and fit new folders into the existing hierarchy.
//
// A new folder needs at least two files. Watch mode only adds files to existing folders.
#pragma once

#include "collections.h"
#include "model.h"
#include "organizer/preparation.h"

#include <atomic>
#include <set>

// Part of the cache key of a finished grouping (Planner): change it whenever this file's decisions
// change, so an unchanged folder never reuses a result the current code would not produce.
constexpr const char *GROUPING_VERSION = "grouping-v13";

// A file with what the model said of it; nothing was said when 'what' is empty.
struct DescribedFile : PreparedFile {
    Text what;                 // what it is
    std::vector<Text> things;  // the named things it is about, the most specific first
    Text category;             // its general kind
    Text name_new;             // a clearer name for it, when its own says nothing
};
using FileRow = const DescribedFile *;
using FileRows = std::vector<FileRow>;

// A collection that can receive files, even if it only contains subfolders.
struct ExistingFolder {
    Text path;
    std::vector<Text> names;  // its own files
    Text about;               // the survey's description of it
};

// Where a file goes, and why.
struct Placement {
    Text folder, reason;
};

// Spelling-insensitive key: case, spacing and punctuation never distinguish two labels.
Text label_key(const Text &text);
// A model's folder answer as one valid folder name; empty when it cannot be one.
Text folder_name(const Text &text);
// The member rows, in name order, of every numbered series among the rows: at least four names
// in one folder that differ only in their digits.
std::vector<FileRows> series_of(const FileRows &rows);

class Grouping {
public:
    // root: the selected folder. existing: the collections a file may be moved into.
    Grouping(Model &model, const Text &root, std::vector<ExistingFolder> existing, bool allow_new = true, Status progress = nullptr);
    // The placement, by file id, of every file that has a supported folder.
    const Ordered<int, Placement> &place(const std::vector<DescribedFile> &files);
    // Model calls without a usable answer: the step went on without them, and the planner does not
    // keep the result of a run that had any.
    int failures() const { return failed_calls; }

private:
    struct Label {
        Text text;  // its most common spelling
        FileRows members;
    };
    struct Chunk {
        Text listing;
        std::vector<size_t> labels;  // the labels the listing numbers, from 1
    };
    using Verdicts = std::vector<std::optional<Verdict>>;
    using Judgment = Verdict (Model::*)(const Text &listing, int number, const Text &label);
    using Same = bool (Model::*)(const Text &first, const Text &second);
    using Reasoned = std::vector<std::pair<FileRow, Text>>;  // files, each with the reason it would be moved for
    using Planned = Ordered<Text, FileRows>;                  // new folder -> the files planned for it

    void failed(const Text &message, const ModelFailure &failure);
    void bound_existing();
    bool is_placed(FileRow row) const { return placed.count(row->id); }
    Text folder_of(FileRow row) const;
    FileRows unplaced(const FileRows &rows, bool readable_only = false) const;
    const Text &new_folder(const Text &key, const Text &path);
    bool for_a_thing(const Text &folder) const;
    Text only_media(const Text &path) const;

    static std::vector<Label> labels(const FileRows &rows, bool named);
    static Text label_text(const Label &label);
    Text existing_line(const Text &path) const;
    std::vector<Text> inner(const Text &path) const;
    std::vector<Chunk> chunks(const Text &heading, const std::vector<Label> &labels, bool describe) const;
    Verdicts judge(Judgment judgment, const Text &heading, const std::vector<Label> &labels, bool describe);
    Verdicts unify(const std::vector<Label> &labels, Verdicts verdicts, const Text &wanted, Same same);
    Verdicts confirm_cross(const std::vector<Label> &labels, Verdicts verdicts);
    void assign(const std::vector<Label> &labels, const Verdicts &verdicts, const Text &wanted, const Text &reason);
    Text resolve(const Text &answer, bool may_be_new = true) const;

    void existing_first(const FileRows &rows);
    void claim_kinds(const FileRows &rows);
    void join_named(const FileRows &rows);
    void keep_series(const FileRows &rows);
    void discover(const FileRows &rows);
    void merge_folders(const FileRows &rows);
    void place_leftovers(const FileRows &rows);
    void name_mixed(const FileRows &rows);
    void into_subfolders(const FileRows &rows);
    void beside_siblings(const FileRows &rows);
    void batch_parents(const FileRows &rows);

    Text folder_text(const Text &path, const FileRows &members, bool kinds = false) const;
    bool check(const Text &path, const FileRows &members, FileRow row, bool strict = true);
    Reasoned confirm(const Text &path, const Reasoned &members);
    Text narrow(const Text &path, FileRow row);
    Planned planned_folders(const FileRows &rows) const;
    Text folder_listing(const Planned &planned) const;
    std::map<Text, std::vector<Text>> subfolders() const;
    Text subfolder_line(const Text &parent, const std::vector<Text> &names, size_t limit) const;
    Text parent_text(const Text &parent, const std::vector<Text> &names) const;
    void rename_folder(const Text &old_path, const Text &new_path, const FileRows &rows);

    Model &model;
    Status progress;
    const bool allow_new;
    const int slots;                             // model requests answered at once
    const Text root_key;
    Ordered<Text, ExistingFolder> existing;      // by path, in the order of the paths without case
    bool brief = false;                          // existing folders are listed by path only
    std::map<Text, Text> existing_keys;          // label key -> the existing folder it names
    std::set<Text> taken;                        // root names a new folder cannot take
    std::map<Text, Text> media;                  // existing folder -> the one kind of media it holds
    Ordered<int, Placement> placed;              // file id -> its folder and the reason
    std::map<Text, Text> new_folders;            // label key -> planned new folder
    std::set<Text> categories;                   // planned new folders that hold a general kind of file
    std::map<Text, Text> things;                 // label key -> the folder its named thing got
    std::atomic<int> failed_calls{0};
    std::set<std::pair<Text, Text>> different;   // the folder keys of two labels compared and found different
    std::set<Text> series_folders;               // planned new folders that hold one numbered series
};
