// Plan where the loose files of a selected folder belong. Nothing moves until the user applies.
//
// 1. Survey collections and leave projects, apps and datasets intact.
// 2. Prepare evidence and set exact duplicates aside before asking for descriptions.
// 3. Group described files and propose clearer names for files with vague ones.
// 4. Validate paths, collisions and snapshots before presenting a preview.
#pragma once

#include "organizer/duplicates.h"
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

    using Previews = std::map<int, Text>;  // file id to compressed preview

    void check() const;
    void keep_cache_outside(const Text &root);
    Text preview(const Text &root, const DescribedFile &file, const Previews &prepared) const;
    std::vector<std::vector<Text>> remembered_equal(const std::vector<Text> &alike, const Cancelled &stopped, const IdleWork &idle) const;
    Copies copies(OrganizationPlan &plan, std::vector<DescribedFile> &files, Previews *previews) const;
    std::vector<PlanAction> trash(const Text &root, const ScanInventory &inventory, const std::vector<DescribedFile> &files,
                                  const Copies &copies) const;
    void describe(OrganizationPlan &plan, std::vector<DescribedFile> &files, const Copies &copies, const Previews &previews);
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
