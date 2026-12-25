// Plan where the loose files of a selected folder belong. Nothing moves until the user applies.
//
// 1. Survey (FolderPolicy): each subfolder is judged a person's collection or a unit (an app, a
//    project, a dataset, an extracted download...). Only collections are entered, and collections
//    that hold files are the existing destinations.
// 2. Describe: one model call per loose file reads its name, type, size, date, the beginning of its
//    text (or a picture of it: an image, or the first page of a PDF without text) and the names
//    next to it, and answers what it is, the named things it is about and its general category.
//    Exact duplicates are found first (see duplicates.h) and offered for the Trash instead of being
//    described; answers are cached between scans.
// 3. Group (Grouping): the labels become folders.
// 4. Validate: paths, collisions and file and folder snapshots are checked before a preview.
#pragma once

#include "organizer/grouping.h"
#include "organizer/plan.h"
#include "reading/media_facts.h"
#include "storage/cache.h"

class Planner {
public:
    // scanner: the scanner program. pictures: shows a file without text to the model.
    Planner(Model &model, Text scanner, Status progress = nullptr, Cancelled cancelled = nullptr, bool shortcuts_movable = false,
            bool executables_movable = false, Text cache_path = "", RecordingFacts recording_facts = nullptr, Pictures pictures = nullptr);
    // The inventory of the selected folder, and the plan for it.
    std::pair<ScanInventory, OrganizationPlan> scan(const Text &root, const std::vector<Text> &exclude_patterns = {},
                                                    const Progress &scan_progress = nullptr,
                                                    const std::unordered_set<Text> *only_files = nullptr, bool existing_only = false);
    // only_files: plan these relative paths alone. existing_only: file into existing folders only,
    // as for a watched arrival, which is applied without a preview.
    OrganizationPlan plan(const ScanInventory &inventory, const std::unordered_set<Text> *only_files = nullptr,
                          bool existing_only = false, Json *preview = nullptr);

private:
    using Copies = std::vector<std::pair<int, int>>;  // a file's id, and the id of the identical file kept in its place

    void check() const;
    void keep_cache_outside(const Text &root);
    std::vector<std::vector<Text>> remembered_equal(const std::vector<Text> &alike, const Cancelled &stopped) const;
    Copies copies(OrganizationPlan &plan, std::vector<DescribedFile> &files) const;
    std::vector<PlanAction> trash(const Text &root, const ScanInventory &inventory, const std::vector<DescribedFile> &files,
                                  const Copies &copies) const;
    void describe(OrganizationPlan &plan, std::vector<DescribedFile> &files, const Copies &copies);
    std::map<int, Placement> group(OrganizationPlan &plan, const std::vector<DescribedFile> &files, const std::vector<ExistingFolder> &existing,
                                   bool existing_only);

    Model &model;
    Text scanner;
    Status progress;
    Cancelled cancelled;
    bool shortcuts_movable, executables_movable;
    Text cache_path;
    LocalCache cache;
    RecordingFacts recording_facts;
    Pictures pictures;
};
