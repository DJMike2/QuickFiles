// Which new files in a watched folder are finished and may be filed.
#pragma once

#include "core.h"

#include <unordered_map>
#include <unordered_set>

// Remembers what a watched folder held, so only files that arrive later are filed.
class ArrivalWatch {
public:
    // Forget the files that were still being written.
    void reset() { pending_sizes.clear(); }
    // The files the folder holds now are not new.
    void note_present(const Text &root);
    // (names of new files that may be filed now, whether any file is still being written).
    // A file counts as finished once its size is the same on two checks.
    std::pair<std::vector<Text>, bool> ready(const Text &root, const std::vector<Text> &exclude_patterns, bool shortcuts_movable,
                                             bool executables_movable);

private:
    std::unordered_set<Text> seen;
    std::unordered_map<Text, long long> pending_sizes;
};
