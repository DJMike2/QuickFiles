// What the organizer asks of the local model. The model runs outside the core; every answer here
// is already checked to have the form that was asked for.
#pragma once

#include "json.h"

// The model gave no usable answer: what Python code raises as LLMServerError.
struct ModelFailure : Failure {
    explicit ModelFailure(Text message, std::shared_ptr<void> origin = nullptr)
        : Failure(Runtime, std::move(message), 0, std::move(origin)) {}
};

struct FolderAnswer {
    Text what;  // a short description
    Text role;  // unit, collection or uncertain
    Text kept;  // sorted, or dump for unrelated files that were only put aside
};

struct FileAnswer {
    Text what;                 // what the file is
    std::vector<Text> things;  // the named things it is about, the most specific first
    Text category;             // its general kind
    Text name;                 // a clear name for it
};

// How one label of a listing was judged.
struct Verdict {
    Text kind;    // a named label: thing, owner, date or none; a category: useful or vague
    Text folder;  // the folder its files belong in, when the kind makes one
};

struct ProposedGroup {
    Text folder;
    std::vector<int> members;  // the files' numbers in the listing, counted from 1
};

class Model {
public:
    virtual ~Model() = default;

    // Whether the engine and a model are installed.
    virtual bool available() = 0;
    // How many requests are answered at once.
    virtual int slots() = 0;
    // The model and its settings: part of the key every answer is remembered under.
    virtual Text cache_key() = 0;

    virtual FolderAnswer describe_folder(const Text &evidence) = 0;
    // picture: a JPEG that shows a file without text, or nothing.
    virtual FileAnswer describe_file(const Text &request, const Text &picture) = 0;
    // One label of a listing, by its number in it.
    virtual Verdict judge_named(const Text &listing, int number, const Text &label) = 0;
    virtual Verdict judge_category(const Text &listing, int number, const Text &label) = 0;
    // Isolated yes or no: two labels or folders name one thing; the first folder's files belong
    // in the second; the file belongs in the folder.
    virtual bool same_thing(const Text &first, const Text &second) = 0;
    virtual bool check_join(const Text &first, const Text &second) = 0;
    virtual bool check_fit(const Text &folder, const Text &file, bool strict) = 0;
    // Proposals made with everything in view; none is acted on before it is checked.
    virtual std::vector<ProposedGroup> discover_groups(const Text &listing, int count) = 0;
    virtual Text place_file(const Text &listing, const Text &file) = 0;
    virtual Text propose_merge(const Text &listing, const Text &folder) = 0;
    virtual Text propose_parent(const Text &listing, const Text &folder) = 0;
    virtual Text name_folder(const Text &folder) = 0;
    virtual Text name_series(const Text &series) = 0;
    virtual Text name_subfolder(const Text &parent, const Text &files) = 0;
    // Whether a folder's subfolders are each one of a kind, and that kind in a few words.
    virtual std::pair<bool, Text> subfolder_kind(const Text &parent) = 0;
    // Whether a new folder is one more of the parent's subfolders, and its name in their style.
    virtual std::pair<bool, Text> check_sibling(const Text &parent, const Text &folder) = 0;

    // The instructions the model answers under. An answer is remembered for the instruction it was
    // given, so a changed instruction asks again.
    Text folder_prompt, file_prompt;
    Json organizer_prompts;
};

// A small JPEG that shows a file without text to the model (basis: image, scan or video), its
// longer side that many pixels; nothing when the file cannot be shown.
using Pictures = std::function<Text(const Text &path, const Text &basis, int side)>;
