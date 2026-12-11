// Canonical path checks shared by scanning, applying, and undo.
#include "checks.h"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace {

const std::unordered_set<Text> SHELL_NAMES = {"desktop.ini", "thumbs.db", "ehthumbs.db"};
// Every Windows drive, including storage drives, carries these at its root.
const std::unordered_set<Text> EVERY_DRIVE = {"$recycle.bin", "system volume information", "recovery"};
// FILE_ATTRIBUTE_SYSTEM, plus offline / recall attributes used by cloud placeholders.
constexpr unsigned long SYSTEM = 0x4, CLOUD = 0x1000 | 0x40000 | 0x400000;
// The selected folder is resolved again after this long, so a new link is noticed within seconds.
constexpr double RESOLVE_SECONDS = 2.0;

// str.casefold()
Text casefold(const Text &value) {
    return ascii(value) ? lowered(value) : fs(text(value).attr("casefold")());
}

// The form in which resolved paths are compared: as written on Linux, without case on Windows.
Text comparable(const Text &path) {
    return WINDOWS ? casefold(path) : path;
}

// Where the names of a path begin: after "/" on Linux, after "C:\" or "\\server\share\" on Windows.
size_t names_begin(const Text &path) {
    const auto at = [&](size_t index, char ch) { return index < path.size() && path[index] == ch; };
    if (!WINDOWS)
        return at(0, '/') ? (at(1, '/') && !at(2, '/') ? 2 : 1) : 0;
    if (at(0, '\\') && at(1, '\\')) {
        // \\?\UNC\server\share\ names a share the long way.
        const size_t server = lowered(path.substr(0, 8)) == "\\\\?\\unc\\" ? 8 : 2;
        const size_t share = path.find('\\', server);
        const size_t end = share == NONE ? NONE : path.find('\\', share + 1);
        return end == NONE ? path.size() : end + 1;
    }
    if (at(1, ':'))
        return at(2, '\\') ? 3 : 2;
    return at(0, '\\') ? 1 : 0;
}

bool protected_filename(const Text &name) {
    const Text folded = casefold(name);
    if (folded.rfind("~$", 0) == 0 || SHELL_NAMES.count(folded) || folded == "ntuser.ini")
        return true;
    for (const Text stem : {"ntuser.dat", "usrclass.dat"})
        if (folded == stem || folded.rfind(stem + ".", 0) == 0 || folded.rfind(stem + "{", 0) == 0)
            return true;
    return false;
}

// Whether a folder between the item and the selected folder is a link.
bool inside_link(const Text &path, const Text &root) {
    for (Text current = parent_of(path); current != root && current != parent_of(current); current = parent_of(current)) {
        try {
            if (is_link(current))
                return true;
        } catch (const Failure &) {
            return true;
        }
    }
    return false;
}

// Why a Windows file stays where it is: a system file, or one that is only in the cloud.
Text file_block_reason(const Text &path) {
    Info info;
    try {
        if (!find(path, info, false) || info.directory())
            return "";
    } catch (const Failure &) {
        return "";
    }
    if (info.attributes & SYSTEM)
        return "System file: " + name_of(path);
    return info.attributes & CLOUD ? "Cloud-only file: " + name_of(path) : "";
}

// The protected locations in their comparable form. blocked_paths.protected_roots() lists them;
// the list is converted when Python hands out a new one.
const std::vector<Text> &protected_roots() {
    struct Kept {
        py::object listed;
        std::vector<Text> roots;
    };
    static Kept *kept = new Kept;  // never freed: a Python object cannot be released once Python has ended
    py::object listed;
    try {
        listed = blocked_paths().attr("protected_roots")();
    } catch (py::error_already_set &error) {
        fail(error);
    }
    if (!listed.is(kept->listed)) {
        std::vector<Text> roots;
        for (const py::handle root : listed)
            roots.push_back(comparable(fs(root)));
        kept->roots = std::move(roots);
        kept->listed = listed;
    }
    return kept->roots;
}

// Whether a resolved path, in its comparable form, is a protected location.
bool blocked(const Text &canonical) {
    if (WINDOWS) {
        const size_t begin = names_begin(canonical);
        if (EVERY_DRIVE.count(canonical.substr(begin, canonical.find(SEPARATOR, begin) - begin)))
            return true;
    }
    const std::vector<Text> &roots = protected_roots();
    return std::any_of(roots.begin(), roots.end(), [&](const Text &root) { return within(canonical, root); });
}

struct Selected {
    Text resolved, comparable;
    double read_at;
};

// The selected folder, resolved.
const Selected &selected(const Text &root) {
    static std::unordered_map<Text, Selected> known;
    const double now = monotonic();
    auto found = known.find(root);
    if (found == known.end() || now - found->second.read_at > RESOLVE_SECONDS) {
        const Text resolved = resolve(root);
        found = known.insert_or_assign(root, Selected{resolved, comparable(resolved), now}).first;
    }
    return found->second;
}

// The checks of the item at path, which is written below the selected folder.
void check_item(const Text &root, const Text &path) {
    const Selected *folder = nullptr;
    bool inside = false, in_protected = true;
    try {
        const Text canonical = comparable(resolve(path));
        folder = &selected(root);
        inside = within(canonical, folder->comparable);
        in_protected = inside && blocked(canonical);
    } catch (const Failure &) {
        // Resolution errors must not bypass the checks.
        inside = false;
    }
    if (!inside)
        throw Failure::value("Path is outside the selected folder: " + path);
    if (in_protected)
        throw Failure::value("Protected system location: " + path);
    if (is_link(path))
        throw Failure::value("Links are not movable: " + path);
    if (inside_link(path, folder->resolved))
        throw Failure::value("Path is inside a link: " + path);
    if (protected_filename(name_of(path)))
        throw Failure::value("Protected file: " + name_of(path));
    const Text reason = WINDOWS ? file_block_reason(path) : "";
    if (!reason.empty())
        throw Failure::value(reason);
}

}  // namespace

bool ascii(const Text &value) {
    return std::all_of(value.begin(), value.end(), [](unsigned char ch) { return ch < 128; });
}

Text lowered(Text value) {
    for (char &ch : value)
        if (ch >= 'A' && ch <= 'Z')
            ch = static_cast<char>(ch - 'A' + 'a');
    return value;
}

Text name_of(const Text &path) {
    const size_t cut = path.rfind(SEPARATOR);
    return path.substr(std::max(names_begin(path), cut == NONE ? 0 : cut + 1));
}

Text parent_of(const Text &path) {
    const size_t begin = names_begin(path), cut = path.rfind(SEPARATOR);
    if (cut == NONE || cut < begin)
        return begin ? path.substr(0, begin) : ".";
    return path.substr(0, cut);
}

Text joined(const Text &folder, const Text &name) {
    return !folder.empty() && folder.back() == SEPARATOR ? folder + name : folder + SEPARATOR + name;
}

Text item_path(const Text &root, const Text &relative) {
    Text below = relative;
    std::replace(below.begin(), below.end(), '/', SEPARATOR);
    return joined(root, below);
}

bool within(const Text &path, const Text &root) {
    if (root.empty() || root.size() > path.size() || path.compare(0, root.size(), root) != 0)
        return false;
    return path.size() == root.size() || root.back() == SEPARATOR || path[root.size()] == SEPARATOR;
}

Text item_key(const Text &relative) {
    Text key = !WINDOWS ? relative
               : ascii(relative) ? lowered(relative)
               : fs(py::module_::import("os").attr("path").attr("normcase")(text(relative)));
    std::replace(key.begin(), key.end(), '\\', '/');
    return key;
}

bool is_link(const Text &path) {
    Info info;
    return find(path, info, false) && (info.symlink() || info.junction);
}

bool is_blocked(py::handle path) {
    try {
        py::object resolved;
        try {
            resolved = blocked_paths().attr("resolve_safe")(path);
        } catch (py::error_already_set &error) {
            fail(error);
        }
        return blocked(comparable(fs(resolved)));
    } catch (const Failure &) {
        return true;
    }
}

Text checked_path(const Text &root, const Text &relative) {
    const Text path = item_path(root, relative);
    check_item(root, path);
    return path;
}

Text checked_read_path(const Text &root, const Text &given) {
    const char *outside = "Search path must stay inside the selected folder";
    Text path = root;
    if (WINDOWS && (given.find(':') != NONE || given.find_first_of("/\\") == 0)) {
        // A drive or a leading separator replaces part of the folder's own path; pathlib joins them.
        const py::object pathlib = py::module_::import("pathlib").attr("Path");
        const py::object relative = pathlib(text(given));
        if (relative.attr("is_absolute")().cast<bool>() || relative.attr("parts").contains(".."))
            throw Failure::value(outside);
        path = fs(pathlib(text(root)) / relative);
    } else {
        if (given.find('/') == 0)
            throw Failure::value(outside);
        for (size_t start = 0, end = 0; end != given.size(); start = end + 1) {
            end = std::min(given.find_first_of(WINDOWS ? "/\\" : "/", start), given.size());
            const Text part = given.substr(start, end - start);
            if (part.empty() || part == ".")
                continue;
            if (part == "..")
                throw Failure::value(outside);
            path = joined(path, part);
        }
    }
    check_item(root, path);
    return path;
}

WalkCheck::WalkCheck(const Text &root) {
    const Text folder = comparable(root);
    for (const Text &location : protected_roots()) {
        if (!within(location, folder))
            continue;
        Text below = location.substr(folder.size());
        if (!below.empty() && below[0] == SEPARATOR)
            below.erase(0, 1);
        std::replace(below.begin(), below.end(), SEPARATOR, '/');
        prefixes.push_back(below + "/");
    }
    if (WINDOWS && names_begin(root) == root.size())
        for (const Text &name : EVERY_DRIVE)
            prefixes.push_back(name + "/");
}

bool WalkCheck::allowed(const Text &relative, const Text &path) const {
    try {
        if (is_link(path))
            return false;
    } catch (const Failure &) {
        // An item that cannot be read is not known to be a link.
    }
    const Text folder = comparable(relative) + "/";
    for (const Text &prefix : prefixes)
        if (folder.compare(0, prefix.size(), prefix) == 0)
            return false;
    return !protected_filename(relative.substr(relative.rfind('/') + 1)) && (!WINDOWS || file_block_reason(path).empty());
}
