#include "file_kinds.h"

#include "constants.h"
#include "text.h"

#include <cstdio>

namespace {

// The kinds in the order they are tried, each with the noun after the format in a type such as
// "PDF document"; code reads best as "PY file".
const std::pair<const char *, const char *> KIND_NOUNS[] = {
    {"code", "file"},     {"presentation", "presentation"}, {"spreadsheet", "spreadsheet"}, {"image", "image"},
    {"audio", "audio"},   {"video", "video"},               {"archive", "archive"},         {"ai model", "AI model"},
    {"disk image", "disk image"}, {"document", "document"}, {"installer", "installer"},     {"shortcut", "shortcut"}};

const Extensions &extensions_of(const Text &kind) {
    return std::find_if(SEARCH_KINDS.begin(), SEARCH_KINDS.end(), [&](const auto &known) { return known.first == kind; })->second;
}

// The lowered extensions a name ends with, such as ".tar" and ".gz". "v1.2 notes" has a dot but no
// extension: extensions are short and have no spaces.
std::vector<Text> suffixes(const Text &name) {
    std::vector<Text> found;
    const size_t begin = name.find_first_not_of('.');
    if (begin == NONE || name.back() == '.')
        return found;
    for (size_t dot = name.find('.', begin); dot != NONE;) {
        const size_t next = name.find('.', dot + 1);
        const Text suffix = name.substr(dot, next == NONE ? NONE : next - dot);
        const bool short_word = suffix.size() > 1 && suffix.size() <= 13
                                && suffix.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_+-", 1) == NONE;
        if (short_word)
            found.push_back(lowered(suffix));
        dot = next;
    }
    return found;
}

}  // namespace

Text kind_of(const Text &extension) {
    for (const auto &[kind, noun] : KIND_NOUNS)
        if (extensions_of(kind).count(extension))
            return kind;
    return "unknown";
}

Text type_label(const Text &name, bool is_dir, bool executable) {
    if (is_dir)
        return "Folder";
    const Text file = name.substr(name.rfind('/') + 1);
    const std::vector<Text> found = suffixes(file);
    if (found.empty() || !ends_with(lower(file), found.back()))
        return executable ? "Executable" : "File without extension";
    const Text &extension = found.back(), kind = kind_of(extension);
    // Compressed tarballs are known by both parts: "TAR.GZ archive".
    const bool tarball = kind == "archive" && found.size() > 1 && found[found.size() - 2] == ".tar";
    const Text shown = tarball ? ".tar" + extension : extension;
    const char *noun = "file";
    for (const auto &[known, its_noun] : KIND_NOUNS)
        if (kind == known)
            noun = its_noun;
    return upper(shown.substr(1)) + " " + noun;
}

Text size_text(long long size) {
    const std::pair<const char *, double> units[] = {{"GB", 1e9}, {"MB", 1e6}, {"KB", 1e3}};
    for (const auto &[unit, scale] : units) {
        if (static_cast<double>(size) < scale)
            continue;
        char digits[64];
        std::snprintf(digits, sizeof digits, "%.1f", static_cast<double>(size) / scale);
        Text amount = digits;
        // Thousands are grouped: "1,234.5 GB".
        for (size_t at = amount.find('.'); at > 3; at -= 3)
            amount.insert(at - 3, ",");
        return amount + " " + unit;
    }
    return std::to_string(size) + " bytes";
}
