// The files below a folder, as the scanner program (win32/fastscan_mt.cpp) lists them.
#pragma once

#include "json.h"
#include "scan/inventory.h"

class QString;

class Scanner {
public:
    // binary: the scanner program. threads: 0 lets it choose. filing_folders: when given, the only
    // folders it enters.
    Scanner(const Text &root, Text binary, std::vector<Text> exclude_patterns = {}, Progress progress = nullptr,
            Cancelled cancelled = nullptr, int threads = 0, std::optional<std::vector<Text>> filing_folders = std::nullopt);
    ScanInventory scan();

    Text root;               // the folder, resolved
    Text binary;
    int native_threads = 0;  // the threads the program used

private:
    void stop_if_cancelled() const;
    void write_policy(const QString &path) const;
    void add(const Json &record, const Text &kind, ScanInventory &inventory);

    std::vector<Text> exclude_patterns;
    Progress progress;
    Cancelled cancelled;
    int threads;
    std::optional<std::vector<Text>> filing_folders;
};
