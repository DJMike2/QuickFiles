// Which folders the organizer may enter. checks proves at apply time that they have not changed.
#pragma once

#include "filesystem/files.h"
#include "model.h"
#include "scan/inventory.h"
#include "storage/cache.h"

// One model judgment per folder, level by level from the top. A collection of thousands of
// subfolders (a photo library by day) must not turn a scan into hours, and the grouping step cannot
// show the model more destinations than this anyway; deeper folders past the limit stay unentered.
constexpr size_t SURVEY_FOLDERS = 200;

Included scan_filter(const Text &root, const std::vector<Text> &patterns);

struct FolderEvidence {
    Text text;       // the layout facts as the model reads them
    Text signature;  // another one whenever the folder's direct entries change
};

// Plain-text layout facts for one folder and a signature of its direct entries.
//
// Recursive totals and file types show what a folder is as a whole (a dataset, an app, a
// person's documents) without reading any file contents. budget: the most entries counted below
// the folder.
FolderEvidence folder_evidence(const Text &path, const Cancelled &cancelled, const Included &include = nullptr,
                               const Text &heading = "", const Text &location = "", size_t budget = 40000);

struct FolderJudgment {
    Text role;          // unit, collection or uncertain
    Json state;         // directory_state of the folder as it was judged; null for an uncertain one
    Text what;          // a short description
    bool dump = false;  // a collection of unrelated files that were only put aside
};

// Decides which folders the organizer may enter: only collections a person keeps.
//
// Units (apps, projects, datasets, extracted downloads, backups, device folders) and
// uncertain folders are recorded as protected and never entered or offered as destinations.
// A collection is also judged for how it is kept: one that is a dump of unrelated files is
// recorded, so its files can be filed with the loose ones instead of staying put aside.
class FolderPolicy {
public:
    // scanner: the scanner program.
    FolderPolicy(Model &model, Text scanner, Status progress = nullptr, Cancelled cancelled = nullptr, const Text &cache_path = "");
    FolderJudgment classify(const Text &path, const Included &include = nullptr, const Text &heading = "", const Text &location = "",
                            bool required = false);
    // The files of the selected folder and of every collection below it, with what each of those
    // folders held when it was judged.
    ScanInventory scan(const Text &root, const std::vector<Text> &exclude_patterns = {}, const Progress &scan_progress = nullptr);

private:
    Model &model;
    Text scanner;
    Status progress;
    Cancelled cancelled;
    LocalCache cache;
    Text version;  // what a remembered judgment depends on: the instruction and the model
};
