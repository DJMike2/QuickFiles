#include "organizer/arrival.h"

#include "constants.h"
#include "filesystem/files.h"
#include "text.h"

#include <algorithm>

namespace {

// Download leftovers and the scan's own exclusion patterns are skipped.
bool ignored(const Text &name, const std::vector<Glob> &excluded) {
    const Text folded = casefold(name);
    // A browser's temporary name for a file it is still writing.
    if (ends_with(folded, ".tmp"))
        return true;
    for (const Text &extension : PARTIAL_DOWNLOAD_EXTENSIONS)
        if (ends_with(folded, extension))
            return true;
    const Text matched = normcase(folded);
    return std::any_of(excluded.begin(), excluded.end(), [&](const Glob &pattern) { return pattern.matches(matched); });
}

bool movable(const Text &name, long long size, bool shortcuts_movable, bool executables_movable) {
    if (size <= 0)
        return false;
    const Text extension = lower(stem_and_suffix(name).second);
    if (SHORTCUT_EXTENSIONS.count(extension))
        return shortcuts_movable;
    if (EXECUTABLE_EXTENSIONS.count(extension))
        return executables_movable;
    return !CONSERVATIVE_EXTENSIONS.count(extension);
}

// The files directly inside a folder, each with its size.
std::vector<std::pair<Text, long long>> files_in(const Text &folder) {
    std::vector<std::pair<Text, long long>> files;
    for (const Text &name : list_names(folder)) {
        Info info;
        if (find(joined(folder, name), info) && info.regular())
            files.emplace_back(name, info.size);
    }
    return files;
}

}  // namespace

void ArrivalWatch::note_present(const Text &root) {
    std::unordered_set<Text> present;
    for (const auto &file : files_in(root))
        present.insert(file.first);
    seen = std::move(present);
}

std::pair<std::vector<Text>, bool> ArrivalWatch::ready(const Text &root, const std::vector<Text> &exclude_patterns,
                                                       bool shortcuts_movable, bool executables_movable) {
    std::vector<Text> ready;
    bool waiting = false;
    std::vector<std::pair<Text, long long>> files;
    try {
        files = files_in(root);
    } catch (const Failure &failure) {
        if (failure.kind != Failure::Os)
            throw;
        return {ready, waiting};
    }
    std::vector<Glob> excluded;
    for (const Text &pattern : exclude_patterns)
        excluded.emplace_back(normcase(casefold(pattern)));
    for (const auto &[name, size] : files) {
        if (seen.count(name) || ignored(name, excluded))
            continue;
        const auto pending = pending_sizes.find(name);
        if (pending == pending_sizes.end() || pending->second != size) {
            pending_sizes[name] = size;
            waiting = true;
            continue;
        }
        pending_sizes.erase(pending);
        seen.insert(name);
        if (movable(name, size, shortcuts_movable, executables_movable))
            ready.push_back(name);
    }
    return {ready, waiting};
}
