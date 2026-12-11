// Metadata collected without changing the scanned files.
#pragma once

#include "core.h"

struct FileEntry {
    Text rel_path, extension, abs_path;
    long long size_bytes = 0;
    double modified_ts = 0;
    bool is_conservative = false;
    int depth = 0;

    Text filename() const { return rel_path.substr(rel_path.rfind('/') + 1); }
    // The folder it is in, as a relative path; "" for a loose file.
    Text folder() const {
        const size_t end = rel_path.rfind('/');
        return end == NONE ? "" : rel_path.substr(0, end);
    }
};

struct ScanInventory {
    Text root;
    std::vector<FileEntry> entries;
    std::vector<Text> directories, protected_directories;
    long long skipped_count = 0, error_count = 0;
    // Collections the survey found to be dumps of unrelated files: their own files are filed like
    // the loose ones, and nothing is filed into them.
    std::vector<Text> dumps;
};
