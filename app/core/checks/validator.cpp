// Validate a complete plan before showing or executing its changes.
#include "checks/checks.h"
#include "constants.h"
#include "text.h"

#include <algorithm>
#ifdef __APPLE__
#include <QString>
#include <unistd.h>
#endif

namespace {

#ifdef __APPLE__
// Two proposed paths can name the same entry before either exists on disk.
// Keep the original spellings for authorization, execution and undo.
class PlannedNames {
public:
    explicit PlannedNames(const Text &root) : case_sensitive(::pathconf(root.c_str(), _PC_CASE_SENSITIVE) == 1) {}

    void add(const Text &path) {
        for (size_t end = path.find('/'); ; end = path.find('/', end + 1)) {
            const Text prefix = path.substr(0, end);
            const Text folded = case_sensitive ? prefix : casefold(prefix);
            const Text key = QString::fromStdString(folded).normalized(QString::NormalizationForm_C).toStdString();
            const auto [known, added] = names.emplace(key, prefix);
            if (!added && known->second != prefix)
                throw Failure::value("Conflicting destination names: " + known->second + " and " + prefix);
            if (end == NONE)
                return;
        }
    }

private:
    bool case_sensitive;
    std::unordered_map<Text, Text> names;
};
#endif

void reject_immovable(const Validator &validator, const Text &source, const Info &info) {
    const Text suffix = lower(stem_and_suffix(name_of(source)).second);
    if (LIBRARY_EXTENSIONS.count(suffix))
        throw Failure::value("Moving libraries and drivers is disabled");
    if (LIVE_DATA_EXTENSIONS.count(suffix))
        throw Failure::value("Moving live databases and disk images is disabled");
    if (PARTIAL_DOWNLOAD_EXTENSIONS.count(suffix))
        throw Failure::value("Moving a download in progress is disabled");
    if (SHORTCUT_EXTENSIONS.count(suffix) && !validator.shortcuts_movable)
        throw Failure::value("Moving shortcuts is disabled");
    if (EXECUTABLE_EXTENSIONS.count(suffix) && !validator.executables_movable)
        throw Failure::value("Moving executables is disabled");
    if (!WINDOWS && (info.mode & 0111) && !validator.executables_movable)
        throw Failure::value("Moving executable files requires explicit opt-in");
}

}  // namespace

Validator::Validator(const Text &selected, bool shortcuts_movable, bool executables_movable)
    : root(resolve_safe(selected)), shortcuts_movable(shortcuts_movable), executables_movable(executables_movable) {}

ValidationReport Validator::validate_plan(const OrganizationPlan &plan, FolderAuthorization *folders, bool fresh) const {
    const auto [selectable, reason] = validate_root_selection(root);
    if (!selectable)
        throw Failure::value(reason);
    if (comparable(resolve_safe(plan.root)) != comparable(root))
        throw Failure::value("The plan belongs to a different folder");

    std::optional<FolderAuthorization> own;
    if (!folders)
        folders = &own.emplace(root, plan.authorization);
    std::unordered_set<Text> checked;

    ValidationReport report;
    report.warnings = plan.warnings;
    // Duplicates go first: each is compared with the copy that stays before anything moves.
    std::vector<PlanAction> actions = plan.actions;
    std::stable_partition(actions.begin(), actions.end(), [](const PlanAction &action) { return action.type == "trash"; });

    // Keys of what the accepted actions use: sources, duplicates bound for the Trash, destinations
    // with the type of their action, and every folder above a destination.
    std::unordered_set<Text> sources, trashed, planned_folders;
    std::unordered_map<Text, Text> destinations;
#ifdef __APPLE__
    PlannedNames planned_names(root);
#endif
    for (const PlanAction &original : actions) {
        try {
            PlanAction action = original;
            // The source as it is now; it must be the one the preview showed.
            const auto snapshot = [&](const Text &source) {
                Json current = identity(info_of(source));
                if (!original.source_identity.null() && original.source_identity != current)
                    throw Failure::value("Source changed since preview; scan again");
                return current;
            };
            if (action.type == "trash") {
                // A duplicate bound for the Trash: an item directly inside the selected folder, beside
                // the equal item that stays (dst_rel). Their contents are compared again when the plan
                // is applied.
                const Text duplicate = relative(original.src_rel), stays = relative(original.dst_rel);
                if (duplicate.find('/') != NONE || stays.find('/') != NONE || duplicate == stays)
                    throw Failure::value("Only an item directly inside the selected folder can go to the Trash as a duplicate");
                const Text source = checked_path(root, duplicate), kept = checked_path(root, stays);
                Info info, kept_info;
                if (!find(source, info) || !find(kept, kept_info)
                    || !((info.regular() && kept_info.regular()) || (info.directory() && kept_info.directory())))
                    throw Failure::value("The duplicate or the copy that stays is missing: " + duplicate);
                if (trashed.count(item_key(duplicate)) || trashed.count(item_key(stays)))
                    throw Failure::value("More than one operation uses this item");
                if (info.regular())
                    reject_immovable(*this, source, info);
                folders->check(source, fresh, &checked);
                action.src_rel = duplicate;
                action.dst_rel = stays;
                action.source_identity = snapshot(source);
                report.valid_actions.push_back(action);
                trashed.insert(item_key(duplicate));
                continue;
            }
            if (action.type != "move" && action.type != "rename" && action.type != "mkdir")
                throw Failure::value("Unsupported action: " + action.type);
            for (const Text &given : {original.src_rel, original.dst_rel}) {
                const Text key = item_key(given);
                if (!given.empty() && trashed.count(key.substr(0, key.find('/'))))
                    throw Failure::value("The operation uses a duplicate that goes to the Trash");
            }
            const Text target = relative(original.dst_rel), target_key = item_key(target);
            const Text destination = checked_path(root, target);
            folders->check(destination, fresh, &checked);
            action.dst_rel = target;
            Text source_key;
            if (action.type != "mkdir") {
                const Text origin = relative(original.src_rel);
                source_key = item_key(origin);
                const Text source = checked_path(root, origin);
                Info info;
                if (!find(source, info) || !info.regular())
                    throw Failure::value("Source is not an existing file: " + origin);
                if (sources.count(source_key))
                    throw Failure::value("More than one operation uses this source");
                reject_immovable(*this, source, info);
                folders->check(source, fresh, &checked);
                action.src_rel = origin;
                action.source_identity = snapshot(source);
                if (source_key == target_key)
                    throw Failure::value("Source and destination are identical");
                if (action.type == "move" && folder_part(origin) == folder_part(target))
                    throw Failure::value("A move must change the containing folder");
            }
            Info existing;
            if (find(destination, existing, false) || destinations.count(target_key))
                throw Failure::value("Destination already exists: " + target);
            for (Text above = folder_part(target); !above.empty(); above = folder_part(above)) {
                const Text parent = item_path(root, above);
                if (find(parent, existing) && !existing.directory())
                    throw Failure::value("Destination parent is a file: " + name_of(parent));
                const auto planned = destinations.find(item_key(above));
                if (planned != destinations.end() && planned->second != "mkdir")
                    throw Failure::value("Destination parent is a planned file");
            }
            if (action.type != "mkdir" && planned_folders.count(target_key))
                throw Failure::value("Destination conflicts with a planned folder");
            // MAX_PATH includes the terminating null, so 259 characters can still fail.
            if (WINDOWS && length(destination) >= 259)
                throw Failure::value("Destination exceeds the Windows path limit");
#ifdef __APPLE__
            planned_names.add(target);
#endif
            report.valid_actions.push_back(action);
            destinations[target_key] = action.type;
            for (Text above = folder_part(target_key); !above.empty(); above = folder_part(above))
                planned_folders.insert(above);
            if (action.type != "mkdir")
                sources.insert(source_key);
        } catch (const Failure &failure) {
            if (failure.kind == Failure::Key)
                throw;
            report.rejected_actions.emplace_back(original, failure.text());
            report.warnings.push_back("Rejected: " + failure.text());
        }
    }
    return report;
}
