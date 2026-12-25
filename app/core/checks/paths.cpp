// Canonical path checks shared by scanning, applying, and undo.
#include "checks/checks.h"
#include "text.h"

#include <algorithm>
#include <mutex>

#ifdef __APPLE__
bool protected_mac_path(const Text &path) {
    const Text folded = casefold(path);
    std::string_view rest = folded;
    for (size_t slash; (slash = rest.find('/')) != rest.npos; rest.remove_prefix(slash + 1))
        if (protected_mac_name(rest.substr(0, slash), true))
            return true;
    return protected_mac_name(rest, false) || (protected_mac_name(rest, true) && is_folder(path));
}
#endif

namespace {

const std::unordered_set<Text> SHELL_NAMES = {"desktop.ini", "thumbs.db", "ehthumbs.db"};
// Every Windows drive, including storage drives, carries these at its root.
const std::unordered_set<Text> EVERY_DRIVE = {"$recycle.bin", "system volume information", "recovery"};
// FILE_ATTRIBUTE_SYSTEM, plus offline / recall attributes used by cloud placeholders.
constexpr unsigned long SYSTEM = 0x4, CLOUD = 0x1000 | 0x40000 | 0x400000;
// The selected folder is resolved again after this long, so a new link is noticed within seconds.
constexpr double RESOLVE_SECONDS = 2.0;

bool protected_filename(const Text &name) {
    const Text folded = casefold(name);
    if (starts_with(folded, "~$") || SHELL_NAMES.count(folded) || folded == "ntuser.ini")
        return true;
    for (const Text stem : {"ntuser.dat", "usrclass.dat"})
        if (folded == stem || starts_with(folded, stem + ".") || starts_with(folded, stem + "{"))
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

// Whether a resolved path, in its comparable form, is a protected location.
bool blocked(const Text &canonical) {
#ifdef __APPLE__
    if (protected_mac_path(canonical))
        return true;
#endif
    if (WINDOWS) {
        const size_t begin = names_begin(canonical);
        if (EVERY_DRIVE.count(canonical.substr(begin, canonical.find(SEPARATOR, begin) - begin)))
            return true;
    }
    const auto roots = protected_roots();
#ifdef __APPLE__
    // Protect system folders on case-insensitive volumes without folding user paths for containment checks.
    const Text path = casefold(canonical);
    return std::any_of(roots->begin(), roots->end(), [&](const Text &root) { return within(path, root); });
#else
    return std::any_of(roots->begin(), roots->end(), [&](const Text &root) { return within(canonical, root); });
#endif
}

struct Selected {
    Text resolved, comparable;
    double read_at;
};

// The selected folder, resolved.
Selected selected(const Text &root) {
    static std::mutex guard;
    static std::unordered_map<Text, Selected> known;
    const std::lock_guard<std::mutex> lock(guard);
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
    Selected folder{};
    bool inside = false, in_protected = true;
    try {
        const Text canonical = comparable(resolve(path));
        folder = selected(root);
        inside = within(canonical, folder.comparable);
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
    if (inside_link(path, folder.resolved))
        throw Failure::value("Path is inside a link: " + path);
    if (protected_filename(name_of(path)))
        throw Failure::value("Protected file: " + name_of(path));
    const Text reason = WINDOWS ? file_block_reason(path) : "";
    if (!reason.empty())
        throw Failure::value(reason);
}

}  // namespace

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

bool whole_share(const Text &drive) {
    if (!starts_with(drive, "\\") || drive.back() == '\\')
        return false;
    const size_t parts = static_cast<size_t>(std::count(drive.begin(), drive.end(), '\\')) + 1;
    const size_t server_end = drive.find('\\', 2);
    const Text server = drive.substr(2, server_end == NONE ? NONE : server_end - 2);
    return parts == 6 || (parts == 4 && Text("?.").find(server) == NONE);
}

Text clean(const Text &path) {
    Text given = path;
    if (WINDOWS)
        std::replace(given.begin(), given.end(), '/', SEPARATOR);
    const size_t begin = names_begin(given);
    Text result = given.substr(0, begin);
    if (WINDOWS && whole_share(result))
        result += SEPARATOR;
    for (size_t start = begin, end = 0; start <= given.size(); start = end + 1) {
        end = std::min(given.find(SEPARATOR, start), given.size());
        const Text name = given.substr(start, end - start);
        if (name.empty() || name == ".")
            continue;
        if (result.size() > begin)
            result += SEPARATOR;
        result += name;
    }
    return result.empty() ? "." : result;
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

std::pair<Text, Text> split_extension(const Text &name) {
    // A name that only begins with dots has no extension: ".bashrc".
    const size_t dot = name.rfind('.');
    if (dot == NONE || name.find_first_not_of('.') > dot)
        return {name, ""};
    return {name.substr(0, dot), name.substr(dot)};
}

std::pair<Text, Text> stem_and_suffix(const Text &name) {
    const size_t dot = name.rfind('.');
    if (dot == NONE || dot == 0 || dot + 1 == name.size())
        return {name, ""};
    return {name.substr(0, dot), name.substr(dot)};
}

Text joined(const Text &folder, const Text &name) {
    return !folder.empty() && folder.back() == SEPARATOR ? folder + name : folder + SEPARATOR + name;
}

Text item_path(const Text &root, const Text &relative) {
    Text below = relative;
    std::replace(below.begin(), below.end(), '/', SEPARATOR);
    return joined(root, below);
}

Text folder_part(const Text &relative) {
    const size_t slash = relative.rfind('/');
    return slash == NONE ? "" : relative.substr(0, slash);
}

Text name_part(const Text &relative) {
    return relative.substr(relative.rfind('/') + 1);
}

bool within(const Text &path, const Text &root) {
    if (root.empty() || root.size() > path.size() || path.compare(0, root.size(), root) != 0)
        return false;
    return path.size() == root.size() || root.back() == SEPARATOR || path[root.size()] == SEPARATOR;
}

Text relative_to(const Text &path, const Text &root) {
    if (!within(path, root))
        throw Failure::value(repr(path) + " is not in the subpath of " + repr(root));
    if (path.size() == root.size())
        return ".";
    Text below = path.substr(root.back() == SEPARATOR ? root.size() : root.size() + 1);
    std::replace(below.begin(), below.end(), SEPARATOR, '/');
    return below;
}

Text item_key(const Text &relative) {
    Text key = normcase(relative);
    std::replace(key.begin(), key.end(), '\\', '/');
    return key;
}

Text comparable(const Text &path) {
    return WINDOWS ? casefold(path) : path;
}

bool is_link(const Text &path) {
    Info info;
    return find(path, info, false) && (info.symlink() || info.junction);
}

bool exists(const Text &path) {
    Info info;
    return find(path, info);
}

bool is_folder(const Text &path) {
    Info info;
    return find(path, info) && info.directory();
}

bool is_file(const Text &path) {
    Info info;
    return find(path, info) && info.regular();
}

bool is_blocked(const Text &path) {
    try {
        return blocked(comparable(resolve_safe(path)));
    } catch (const Failure &) {
        return true;
    }
}

Text checked_path(const Text &root, const Text &relative) {
    const Text path = item_path(root, relative);
    check_item(root, path);
    return path;
}

Text checked_item(const Text &root, const Text &path) {
    return checked_path(root, relative(relative_to(path, root)));
}

Text checked_read_path(const Text &root, const Text &given) {
    const char *outside = "Search path must stay inside the selected folder";
    Text path = root;
#ifdef _WIN32
    // A drive or a leading separator replaces part of the folder's own path.
    if (given.find(':') != NONE || given.find_first_of("/\\") == 0) {
        if (!join_given(root, given, path))
            throw Failure::value(outside);
        check_item(root, path);
        return path;
    }
#endif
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
    check_item(root, path);
    return path;
}

WalkCheck::WalkCheck(const Text &root) {
    const Text folder = comparable(root);
    for (const Text &location : *protected_roots()) {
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
#ifdef __APPLE__
    if (blocked(comparable(path)))
        return false;
#endif
    const Text folder = comparable(relative) + "/";
    for (const Text &prefix : prefixes)
        if (starts_with(folder, prefix))
            return false;
    return !protected_filename(name_part(relative)) && (!WINDOWS || file_block_reason(path).empty());
}
