// Folders from per-file facts, decided by short, focused model judgments.
//
// Each file arrives with three short model facts (see Planner): what it is, the named things it is
// about (most specific first) and its general category. Grouping turns them into folders:
// 0. Where folders are already kept, each loose file is first offered to them with all of them in
//    view, and an isolated check confirms the pick: the location's own arrangement comes before any
//    new folder. An existing folder that holds one kind of media and is named for the kind a loose
//    file is (Screenshots, Wallpapers, Music) is then offered that file too.
// 1. Each file's first named thing is its label. A label is judged on its own against the whole
//    label list, so spellings, codes and titles of one thing get one folder, while owners, dates and
//    bare file names get none. Labels that share a word are then compared in pairs (another
//    spelling, a short form, a part): a "same" answer joins them unless another pair across the two
//    groups was judged different. A label filed under another label's folder must pass the same
//    isolated same-thing check.
// 2. A file whose first thing made no folder joins the folder of another thing it names, when it
//    names the things of exactly one folder and an isolated check confirms it.
//    Then the numbered series (a camera's pictures, a recorder's clips, a scanner's pages) are kept
//    together: when most of a series already has one folder the rest joins it, and otherwise the
//    members without a folder get one for the series, named from its facts and a few of its files.
// 3. Readable files still without a folder: the model proposes sets that serve one purpose (a trip,
//    an apartment, a job), with all of them in view; each member is confirmed on its own.
// 4. The categories of the files still without a folder are judged and paired like the named labels.
// 5. Duplicate planned folders become one. Candidates are the pairs the model proposes with every
//    folder in view (each naming the other) and the pairs whose names share a word; two folders for
//    named things join only when an isolated check finds them to be the same thing, two category
//    folders only when it finds the same kind of file. A planned folder proposed for an existing
//    one joins it file by file, as a new subfolder when that folder keeps its files in subfolders.
//    A named thing's folder never dissolves into a general category.
// 6. Each remaining file may join a listed folder. A file whose own category is the one most of a
//    folder's files have goes there; otherwise the model proposes a folder with all of them in view
//    and an isolated check confirms it. A readable file may join a planned folder for the same
//    course or project even when it does not name it; a move into an existing folder, or of a file
//    known only by its name, gets the strict check.
// 7. A category folder that ended up holding several kinds of file gets a name that fits them all.
// 8. The planned folders are arranged the way the location already works. Files bound for a folder
//    that keeps its files in subfolders get a new subfolder when they are one more thing of that
//    kind (a new unit beside the units); a new folder for a named thing that is one more of an
//    existing folder's subfolders goes inside it (a new client inside Clients); and batches of one
//    kind of media whose names share a word get one parent (two years of photos inside Photos).
//    The first two are proposed with everything in view and confirmed on their own.
// A new folder needs at least two files. Every move into an existing folder is confirmed per file,
// because existing folders are the user's own and a wrong addition there is the costliest mistake;
// a file confirmed for an existing folder goes into the subfolder of it that fits, when one does.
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

// A collection that already holds files.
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
