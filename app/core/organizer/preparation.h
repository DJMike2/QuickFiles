// The files of an inventory that may be organized, each with what was read from it.
#pragma once

#include "reading/file_reading.h"
#include "reading/media_facts.h"
#include "storage/cache.h"

#include <unordered_set>

struct PreparedFile {
    int id = 0;  // counted from 1 in the order of the relative paths
    Text name, rel_path;
    long long size = 0;
    double modified = 0;
    Text basis;  // what the file is described from: content, archive_listing, filename, image, video or scan
    Text facts, evidence;
    Json source_identity;
};

class Preparation {
public:
    Preparation(Status progress, Cancelled cancelled, const Text &cache_path = "", bool shortcuts_movable = false,
                bool executables_movable = false, RecordingFacts recording_facts = nullptr);
    // The loose files and the files put aside in a dump, without those that are held back; only
    // the files named when a set is given.
    std::vector<PreparedFile> prepare(const ScanInventory &inventory, const std::unordered_set<Text> *only_files = nullptr);

    int cache_hits = 0;

private:
    void check() const;
    // What the file says, and its identity while it was read.
    std::pair<ContentEvidence, Json> read(const Text &root, const FileEntry &entry);

    Status progress;
    Cancelled cancelled;
    LocalCache cache;
    bool shortcuts_movable, executables_movable;
    RecordingFacts recording_facts;
    // An installed PDF text tool can read what the bundled reader could not; it is part of the key.
    bool readers;
};
