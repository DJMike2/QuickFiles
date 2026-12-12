// Decide which folders a search enters: generated trees (builds, caches, packages) are skipped.
#pragma once

#include "filesystem/files.h"
#include "model.h"
#include "storage/cache.h"

#include <mutex>

// The scope of one search. The model judges a folder once, from its layout and a few previews;
// its role is remembered until the folder changes.
class SearchScope {
public:
    SearchScope(Model &model, const Text &cache_path, Status status = nullptr, Cancelled cancelled = nullptr);
    // Those of the folders that the search enters. include: whether an entry counts as part of
    // what its folder holds.
    std::vector<Text> allowed(const std::vector<Text> &paths, const Included &include = nullptr);

    // Requests made of the model, folders whose role was remembered, and folders left unjudged.
    int calls = 0, cached = 0, deferred = 0;

private:
    struct Pending;
    void check() const;
    void classify(const Pending *batch, size_t count, std::vector<char> &keep, const Included &include);

    Model &model;
    LocalCache cache;
    Status status;
    Cancelled cancelled;
    Text version;       // what a remembered role depends on: the instruction and the model
    std::mutex budget;  // guards calls and deferred while batches are judged at once
};
