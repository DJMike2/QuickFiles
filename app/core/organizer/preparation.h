// The files of an inventory that may be organized, each with what was read from it.
#pragma once

#include "reading/file_reading.h"
#include "reading/media_facts.h"
#include "storage/cache.h"

#include <atomic>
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
                bool executables_movable = false, RecordingFacts recording_facts = nullptr, Text pdf_binary = "");
    // The loose files and the files put aside in a dump, without those that are held back; only
    // the files named when a set is given.
    std::vector<PreparedFile> prepare(const ScanInventory &inventory, const std::unordered_set<Text> *only_files = nullptr);

    std::atomic<int> cache_hits{0}, locked{0}, unreadable{0};

private:
    void check() const;
    std::optional<PreparedFile> prepare_file(const Text &root, const FileEntry &entry, InkSkim *pdfs);
    // Only cache evidence when the same file is still in place after reading.
    ContentEvidence read(const Text &root, const FileEntry &entry, const Json &identity_before, InkSkim *pdfs);

    Status progress;
    Cancelled cancelled;
    LocalCache cache;
    bool shortcuts_movable, executables_movable;
    RecordingFacts recording_facts;
    Text pdf_binary;
    bool has_pdftotext;
};
