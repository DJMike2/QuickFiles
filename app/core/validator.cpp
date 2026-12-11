// Validate a complete plan before showing or executing its changes.
#include "checks.h"

#include <algorithm>

namespace {

// The kinds of file that stay where they are, by extension (app/constants.py).
struct Immovable {
    std::unordered_set<Text> library, live, partial, shortcut, executable;
};

const Immovable &immovable() {
    static const Immovable kinds = [] {
        const py::module_ constants = py::module_::import("app.constants");
        const auto extensions = [&](const char *name) {
            std::unordered_set<Text> values;
            for (const py::handle value : constants.attr(name))
                values.insert(fs(value));
            return values;
        };
        return Immovable{extensions("LIBRARY_EXTENSIONS"), extensions("LIVE_DATA_EXTENSIONS"),
                         extensions("PARTIAL_DOWNLOAD_EXTENSIONS"), extensions("SHORTCUT_EXTENSIONS"),
                         extensions("EXECUTABLE_EXTENSIONS")};
    }();
    return kinds;
}

// pathlib's suffix, lowered as str.lower() does.
Text lowered_suffix(const Text &name) {
    const size_t dot = name.rfind('.');
    if (dot == NONE || dot == 0 || dot + 1 == name.size())
        return "";
    const Text suffix = name.substr(dot);
    return ascii(suffix) ? lowered(suffix) : fs(text(suffix).attr("lower")());
}

void reject_immovable(const Validator &validator, const Text &source, const Info &info) {
    const Immovable &kinds = immovable();
    const Text suffix = lowered_suffix(name_of(source));
    if (kinds.library.count(suffix))
        throw Failure::value("Moving libraries and drivers is disabled");
    if (kinds.live.count(suffix))
        throw Failure::value("Moving live databases and disk images is disabled");
    if (kinds.partial.count(suffix))
        throw Failure::value("Moving a download in progress is disabled");
    if (kinds.shortcut.count(suffix) && !validator.shortcuts_movable)
        throw Failure::value("Moving shortcuts is disabled");
    if (kinds.executable.count(suffix) && !validator.executables_movable)
        throw Failure::value("Moving executables is disabled");
    if (!WINDOWS && (info.mode & 0111) && !validator.executables_movable)
        throw Failure::value("Moving executable files requires explicit opt-in");
}

// The folder part of a relative path, "" for an item directly inside the selected folder.
Text folder_of(const Text &relative) {
    const size_t slash = relative.rfind('/');
    return slash == NONE ? "" : relative.substr(0, slash);
}

// len(str(path)) on Windows, where Text is UTF-8.
size_t characters(const Text &path) {
    return static_cast<size_t>(std::count_if(path.begin(), path.end(), [](unsigned char ch) { return (ch & 0xC0) != 0x80; }));
}

}  // namespace

Validator::Validator(py::object selected, bool shortcuts, bool executables)
    : root(blocked_paths().attr("resolve_safe")(selected)), shortcuts_movable(shortcuts), executables_movable(executables) {}

ValidationReport Validator::validate_plan(py::object plan, py::object folder_state, bool fresh) const {
    const py::tuple selection = blocked_paths().attr("validate_root_selection")(root);
    if (!selection[0].cast<bool>())
        throw Failure::value(fs(selection[1]));
    const py::object plan_root = py::module_::import("pathlib").attr("Path")(plan.attr("root"));
    if (blocked_paths().attr("resolve_safe")(plan_root).not_equal(root))
        throw Failure::value("The plan belongs to a different folder");

    const Text folder = fs(root);
    std::optional<FolderAuthorization> own;
    if (folder_state.is_none())
        own.emplace(folder, plan.attr("authorization"));
    FolderAuthorization &authorization = own ? *own : folder_state.cast<FolderAuthorization &>();
    std::unordered_set<Text> confirmed;
    Checked checked{&confirmed, {}};

    ValidationReport report;
    report.warnings = py::list(plan.attr("warnings"));
    const py::object copy = py::module_::import("copy").attr("copy");
    const auto is_trash = [](const py::object &action) { return Text(py::str(action.attr("type"))) == "trash"; };
    // Duplicates go first: each is compared with the copy that stays before anything moves.
    std::vector<py::object> actions;
    for (const py::handle action : plan.attr("actions"))
        actions.push_back(py::reinterpret_borrow<py::object>(action));
    std::stable_partition(actions.begin(), actions.end(), is_trash);

    // Keys of what the accepted actions use: sources, duplicates bound for the Trash, destinations
    // with the type of their action, and every folder above a destination.
    std::unordered_set<Text> sources, trashed, planned_folders;
    std::unordered_map<Text, Text> destinations;
    for (const py::object &original : actions) {
        const auto reject = [&](const py::str &reason) {
            report.rejected_actions.append(py::make_tuple(original, reason));
            report.warnings.append(py::str("Rejected: {}").format(reason));
        };
        try {
            const Text type = py::str(original.attr("type"));
            const py::object recorded = original.attr("source_identity");
            // The source as it is now; it must be the one the preview showed.
            const auto snapshot = [&](const Text &source) {
                py::list identity = identity_list(info_of(source));
                if (!recorded.is_none() && recorded.not_equal(identity))
                    throw Failure::value("Source changed since preview; scan again");
                return identity;
            };
            if (type == "trash") {
                // A duplicate bound for the Trash: an item directly inside the selected folder, beside
                // the equal item that stays (dst_rel). Their contents are compared again when the plan
                // is applied.
                const Text duplicate = relative(original.attr("src_rel")), stays = relative(original.attr("dst_rel"));
                if (duplicate.find('/') != NONE || stays.find('/') != NONE || duplicate == stays)
                    throw Failure::value("Only an item directly inside the selected folder can go to the Trash as a duplicate");
                const Text source = checked_path(folder, duplicate), kept = checked_path(folder, stays);
                Info info, kept_info;
                if (!find(source, info) || !find(kept, kept_info)
                    || !((info.regular() && kept_info.regular()) || (info.directory() && kept_info.directory())))
                    throw Failure::value("The duplicate or the copy that stays is missing: " + duplicate);
                if (trashed.count(item_key(duplicate)) || trashed.count(item_key(stays)))
                    throw Failure::value("More than one operation uses this item");
                if (info.regular())
                    reject_immovable(*this, source, info);
                authorization.check(source, fresh, checked);
                const py::object action = copy(original);
                action.attr("src_rel") = text(duplicate);
                action.attr("dst_rel") = text(stays);
                action.attr("source_identity") = snapshot(source);
                report.valid_actions.append(action);
                trashed.insert(item_key(duplicate));
                continue;
            }
            if (type != "move" && type != "rename" && type != "mkdir")
                throw Failure::value("Unsupported action: " + type);
            for (const char *field : {"src_rel", "dst_rel"}) {
                const py::object given = original.attr(field);
                if (PyObject_IsTrue(given.ptr()) != 1)
                    continue;
                const Text key = item_key(fs(given));
                if (trashed.count(key.substr(0, key.find('/'))))
                    throw Failure::value("The operation uses a duplicate that goes to the Trash");
            }
            const Text target = relative(original.attr("dst_rel")), target_key = item_key(target);
            const Text destination = checked_path(folder, target);
            authorization.check(destination, fresh, checked);
            const py::object action = copy(original);
            action.attr("dst_rel") = text(target);
            Text source_key;
            if (type != "mkdir") {
                const Text origin = relative(original.attr("src_rel"));
                source_key = item_key(origin);
                const Text source = checked_path(folder, origin);
                Info info;
                if (!find(source, info) || !info.regular())
                    throw Failure::value("Source is not an existing file: " + origin);
                if (sources.count(source_key))
                    throw Failure::value("More than one operation uses this source");
                reject_immovable(*this, source, info);
                authorization.check(source, fresh, checked);
                action.attr("src_rel") = text(origin);
                action.attr("source_identity") = snapshot(source);
                if (source_key == target_key)
                    throw Failure::value("Source and destination are identical");
                if (type == "move" && folder_of(origin) == folder_of(target))
                    throw Failure::value("A move must change the containing folder");
            }
            Info existing;
            if (find(destination, existing, false) || destinations.count(target_key))
                throw Failure::value("Destination already exists: " + target);
            for (Text above = folder_of(target); !above.empty(); above = folder_of(above)) {
                const Text parent = item_path(folder, above);
                if (find(parent, existing) && !existing.directory())
                    throw Failure::value("Destination parent is a file: " + name_of(parent));
                const auto planned = destinations.find(item_key(above));
                if (planned != destinations.end() && planned->second != "mkdir")
                    throw Failure::value("Destination parent is a planned file");
            }
            if (type != "mkdir" && planned_folders.count(target_key))
                throw Failure::value("Destination conflicts with a planned folder");
            // MAX_PATH includes the terminating null, so 259 characters can still fail.
            if (WINDOWS && characters(destination) >= 259)
                throw Failure::value("Destination exceeds the Windows path limit");
            report.valid_actions.append(action);
            destinations[target_key] = type;
            for (Text above = folder_of(target_key); !above.empty(); above = folder_of(above))
                planned_folders.insert(above);
            if (type != "mkdir")
                sources.insert(source_key);
        } catch (const Failure &failure) {
            if (failure.kind == Failure::Key)
                throw;
            reject(py::str(exception_of(failure)));
        } catch (py::error_already_set &error) {
            if (!error.matches(PyExc_OSError) && !error.matches(PyExc_RuntimeError) && !error.matches(PyExc_ValueError))
                throw;
            reject(py::str(error.value()));
        }
    }
    return report;
}
