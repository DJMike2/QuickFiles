// The protected locations, and which folder may be selected.
#include "checks/checks.h"
#include "constants.h"
#include "text.h"

#include <algorithm>
#include <mutex>

namespace {

const char *const UNIX_BLOCKED_ROOTS[] = {"/bin", "/sbin", "/usr", "/lib", "/lib64", "/lib32", "/etc", "/var",
                                          "/run", "/sys", "/proc", "/dev", "/boot", "/snap", "/opt"};
const char *const WINDOWS_DRIVE_NAMES[] = {
    "Windows", "Program Files", "Program Files (x86)", "Program Files (Arm)", "ProgramData", "$Recycle.Bin", "Recovery",
    "System Volume Information", "Windows.old", "Config.Msi", "Boot", "EFI", "PerfLogs", "inetpub"};
// The protected locations are resolved again after this long.
constexpr double RESOLVE_SECONDS = 2.0;

// The top folder of the drive Windows is installed on.
Text system_drive() {
    const Text drive = environment("SystemDrive");
    return clean((drive.empty() ? "C:" : drive) + "\\");
}

bool same(const Text &first, const Text &second) {
#ifdef __APPLE__
    return casefold(first) == casefold(second);
#else
    return comparable(first) == comparable(second);
#endif
}

// Where the program keeps its own data.
Text app_data_path() {
#ifdef __APPLE__
    return joined(home(), Text("Library/Application Support/") + APP_DATA_DIR_NAME);
#else
    if (!WINDOWS)
        return joined(home(), Text(".local/share/") + APP_DATA_DIR_NAME);
    const Text roaming = environment("APPDATA");
    return joined(roaming.empty() ? joined(home(), "AppData\\Roaming") : clean(roaming), APP_DATA_DIR_NAME);
#endif
}

std::vector<Text> windows_profile_roots() {
    std::vector<Text> roots;
    bool appdata_covered = false;
    for (const char *variable : {"APPDATA", "LOCALAPPDATA"}) {
        const Text value = environment(variable);
        if (value.empty())
            continue;
        const Text path = clean(value), parent = parent_of(path);
        if (casefold(name_of(parent)) != "appdata") {
            roots.push_back(path);
            continue;
        }
        if (std::none_of(roots.begin(), roots.end(), [&](const Text &root) { return same(root, parent); }))
            roots.push_back(parent);
        appdata_covered = true;
    }
    if (!appdata_covered) {
        roots.push_back(joined(home(), "AppData"));
        const Text local = environment("LOCALAPPDATA");
        if (!local.empty()) {
            roots.push_back(joined(clean(local), "Temp"));
            roots.push_back(joined(clean(local), "Programs"));
        }
    }
    return roots;
}

Text account_selection_error(const Text &canonical) {
    std::optional<Text> own;
    try {
        own = resolve_safe(home());
    } catch (const Failure &) {
    }
    try {
#ifdef __APPLE__
        const Text accounts = "/Users";
#else
        const Text accounts = resolve_safe(WINDOWS ? joined(system_drive(), "Users") : "/home");
#endif
        if (same(canonical, accounts))
            return "Select a folder inside your account. This folder contains every account.";
        if (same(parent_of(canonical), accounts) && !(own && same(canonical, *own)))
            return "This folder belongs to another account. Select a folder inside your account.";
    } catch (const Failure &) {
    }
    return "";
}

// A whole Windows drive may be organized unless it holds the operating system.
bool storage_drive(const Text &drive) {
    return WINDOWS && !same(drive, system_drive());
}

}  // namespace

Text resolve_safe(const Text &path) {
    // Resolution errors must not bypass symlink checks.
    return resolve(expand_user(path));
}

std::vector<Text> blocked_roots() {
    std::vector<Text> roots;
    if (!WINDOWS) {
        roots.assign(std::begin(UNIX_BLOCKED_ROOTS), std::end(UNIX_BLOCKED_ROOTS));
#ifdef __APPLE__
        roots.insert(roots.end(), {"/System", "/Library", "/Applications", "/private", "/cores",
                                  joined(home(), "Library"), joined(home(), "Applications")});
#else
        roots.push_back(joined(home(), "snap"));
#endif
    } else {
        for (const char *name : WINDOWS_DRIVE_NAMES)
            roots.push_back(joined(system_drive(), name));
        for (const char *variable : {"SystemRoot", "windir", "ProgramFiles", "ProgramFiles(x86)", "ProgramData"})
            if (!environment(variable).empty())
                roots.push_back(clean(environment(variable)));
        const std::vector<Text> profile = windows_profile_roots();
        roots.insert(roots.end(), profile.begin(), profile.end());
    }
    roots.push_back(app_data_path());
    return roots;
}

// Resolved again when the environment names other folders, and at least every RESOLVE_SECONDS: a
// scan checks thousands of paths against the same list, and a new link is noticed within seconds.
std::shared_ptr<const std::vector<Text>> protected_roots() {
    static std::mutex guard;
    static std::vector<Text> listed;
    static std::shared_ptr<const std::vector<Text>> resolved;
    static double read_at = 0;
    const std::vector<Text> roots = blocked_roots();
    const std::lock_guard<std::mutex> lock(guard);
    const double now = monotonic();
    if (!resolved || roots != listed || now - read_at > RESOLVE_SECONDS) {
        std::vector<Text> fresh;
        for (const Text &root : roots) {
#ifdef __APPLE__
            fresh.push_back(casefold(resolve_safe(root)));
#else
            fresh.push_back(comparable(resolve_safe(root)));
#endif
        }
        resolved = std::make_shared<const std::vector<Text>>(std::move(fresh));
        listed = roots;
        read_at = now;
    }
    return resolved;
}

std::pair<bool, Text> validate_root_selection(const Text &root) {
    try {
        Info info;
        if (!find(root, info) || !info.directory())
            return {false, "Folder does not exist: " + root};
        if (is_blocked(root))
            return {false, "Protected system location: " + root};
        const Text canonical = resolve_safe(root);
        if (names_begin(canonical) == canonical.size() && !storage_drive(canonical))
            return {false, "Select a folder rather than the system drive."};
        const Text reason = account_selection_error(canonical);
        return {reason.empty(), reason};
    } catch (const Failure &failure) {
        return {false, failure.text()};
    }
}
