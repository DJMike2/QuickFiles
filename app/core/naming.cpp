// One set of portable filename rules for validation and inline editing.
#include "checks.h"
#include "text.h"

#include <algorithm>

namespace {

// Names Windows keeps for devices, with or without an extension.
const std::unordered_set<Text> RESERVED = {
    "CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$",
    "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
    "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
constexpr size_t LONGEST_RESERVED = 7;

bool forbidden(char32_t ch) {
    return ch < 0x20 || ch == '<' || ch == '>' || ch == ':' || ch == '"' || ch == '/' || ch == '\\' || ch == '|'
           || ch == '?' || ch == '*';
}

// The rules for the characters [begin, end) of a path.
bool valid(const Characters &path, size_t begin, size_t end) {
    if (end <= begin || end - begin > 255)
        return false;
    if (is_space(path[begin]) || is_space(path[end - 1]) || path[end - 1] == '.')
        return false;
    // The stem is what stands before the first dot.
    size_t stem_end = end;
    bool plain_stem = true;
    for (size_t index = begin; index < end; ++index) {
        if (forbidden(path[index]))
            return false;
        if (stem_end == end) {
            if (path[index] == '.')
                stem_end = index;
            else if (path[index] >= 128)
                plain_stem = false;
        }
    }
    if (plain_stem && stem_end - begin > LONGEST_RESERVED)
        return true;
    // Other letters than the plain ones can still spell a reserved name: a dotless i becomes I.
    return !RESERVED.count(upper(utf8(path.substr(begin, stem_end - begin))));
}

// Calls part(begin, end) for each part of a relative path; false as soon as one answers false.
template <typename Part> bool each_part(const Characters &path, Part &&part) {
    size_t begin = 0;
    for (size_t index = 0; index <= path.size(); ++index) {
        if (index < path.size() && path[index] != '/' && path[index] != '\\')
            continue;
        if (!part(begin, index))
            return false;
        begin = index + 1;
    }
    return true;
}

// The characters of a relative path whose every part is a valid name.
Characters checked_relative(const Text &value) {
    Characters path = characters(value);
    if (!each_part(path, [&](size_t begin, size_t end) { return valid(path, begin, end); }))
        throw Failure::value("Invalid relative path: " + repr(value));
    return path;
}

}  // namespace

bool is_valid_filename(const Text &name) {
    const Characters path = characters(name);
    return valid(path, 0, path.size());
}

std::vector<Text> relative_parts(const Text &value) {
    const Characters path = checked_relative(value);
    std::vector<Text> parts;
    each_part(path, [&](size_t begin, size_t end) {
        parts.push_back(utf8(path.substr(begin, end - begin)));
        return true;
    });
    return parts;
}

Text relative(const Text &value) {
    checked_relative(value);
    Text normalized = value;
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    return normalized;
}
