#include "scan/folder_policy.h"

#include "checks/checks.h"
#include "collections.h"
#include "filesystem/file_kinds.h"
#include "filesystem/location.h"
#include "parallel.h"
#include "scan/scanner.h"
#include "text.h"

#include <set>

namespace {

constexpr const char *LOG = "app.core.folder_policy";
// The entries a folder is shown by, and those of the one folder a wrapper holds.
constexpr size_t SHOWN = 24, SHOWN_INSIDE = 16;

// ".pdf" for a name with a short extension.
Text extension_of(const Text &name) {
    const size_t dot = name.rfind('.');
    if (dot == NONE || dot == 0 || length(name.substr(dot + 1)) > 10)
        return "(no extension)";
    return "." + lower(name.substr(dot + 1));
}

// Recursive counts within a bounded number of entries; truncated totals are shown with '+'.
struct Totals {
    long long files = 0, folders = 0, size = 0;
    size_t depth = 0, seen = 0;
    Counter<Text> types;
    bool truncated = false;

    void add(const Totals &other) {
        files += other.files;
        folders += other.folders;
        size += other.size;
        depth = std::max(depth, other.depth);
        for (const auto &[type, count] : other.types)
            types.add(type, count);
        truncated |= other.truncated;
    }

    Text amount() const {
        const char *more = truncated ? "+" : "";
        Text text = grouped(std::to_string(files)) + more + " file" + plural(files);
        if (folders)
            text += " in " + grouped(std::to_string(folders)) + more + " folder" + plural(folders);
        return text;
    }
};

Totals walk(const Text &path, size_t budget, const Cancelled &cancelled) {
    Totals totals;
    std::vector<std::pair<Text, size_t>> stack = {{path, 1}};
    while (!stack.empty()) {
        const auto [current, level] = stack.back();
        stack.pop_back();
        std::vector<std::pair<Text, Info>> entries;
        try {
            // One entry more than may still be counted shows that the folder holds more.
            entries = list_entries(current, budget - totals.seen + 1);
        } catch (const Failure &) {
            continue;
        }
        for (const auto &[name, info] : entries) {
            if (totals.seen >= budget) {
                totals.truncated = true;
                return totals;
            }
            ++totals.seen;
            if (totals.seen % 2048 == 0 && cancelled && cancelled())
                throw Interrupted("Folder inspection stopped");
#ifdef __APPLE__
            if (protected_mac_name(casefold(name), info.directory()))
                continue;
#endif
            if (info.directory()) {
                ++totals.folders;
                totals.depth = std::max(totals.depth, level);
                stack.emplace_back(joined(current, name), level + 1);
            } else if (info.regular()) {
                ++totals.files;
                totals.size += info.size;
                totals.types.add(extension_of(name));
            }
        }
    }
    return totals;
}

// What a folder directly holds.
struct Contents {
    size_t entries = 0;            // how many entries it has
    std::vector<Text> folders;     // the names of the folders among them
    Totals totals;                 // with everything below them
    std::vector<Text> lines;       // the first entries, one line each
    Json facts = Json::array();    // [name, identity..., mode] of every entry
};

// Direct entries (folders first, each with its recursive totals) and the folder's own totals.
Contents listing(const Text &path, const Cancelled &cancelled, const Included &include, size_t shown, size_t budget) {
    struct Entry {
        Text name, folded;
        Info info;
    };
    std::vector<Entry> entries;
    for (auto &[name, info] : list_entries(path))
        if (!include || include(joined(path, name)))
            entries.push_back({name, casefold(name), info});
    std::stable_sort(entries.begin(), entries.end(), [](const Entry &one, const Entry &other) {
        return std::pair(!one.info.directory(), one.folded) < std::pair(!other.info.directory(), other.folded);
    });
    Contents contents;
    contents.entries = entries.size();
    for (const Entry &entry : entries)
        if (entry.info.directory())
            contents.folders.push_back(entry.name);
    // Each subfolder gets a fair share of one overall budget; folders past it count as '+'.
    const size_t share = std::max<size_t>(2000, budget / std::max<size_t>(1, contents.folders.size()));
    long long remaining = static_cast<long long>(budget);
    Totals &totals = contents.totals;
    for (size_t index = 0; index < entries.size(); ++index) {
        const Text &name = entries[index].name;
        const Info &info = entries[index].info;
        if (cancelled && cancelled())
            throw Interrupted("Folder inspection stopped");
        Json facts = Json::array({name});
        const Json identified = identity(info);
        facts.items.insert(facts.items.end(), identified.items.begin(), identified.items.end());
        facts.items.push_back(info.mode);
        contents.facts.items.push_back(std::move(facts));
        Text line;
        if (info.symlink()) {
            line = name + " (link)";
        } else if (info.directory()) {
            Totals inner;
            if (remaining > 0)
                inner = walk(joined(path, name), std::min(share, static_cast<size_t>(remaining)), cancelled);
            inner.truncated |= remaining <= 0;
            remaining -= static_cast<long long>(inner.seen);
            totals.add(inner);
            ++totals.folders;
            totals.depth = std::max(totals.depth, inner.depth + 1);
            if (inner.files || inner.folders)
                line = name + "/ (" + inner.amount() + ", " + size_text(inner.size) + ")";
            else
                line = name + (inner.truncated ? "/ (not counted)" : "/ (empty)");
        } else {
            ++totals.files;
            totals.size += info.size;
            totals.types.add(extension_of(name));
            line = name + " (" + size_text(info.size) + (!WINDOWS && (info.mode & 0111) ? " executable" : "") + ")";
        }
        if (index < shown)
            contents.lines.push_back(line);
    }
    if (entries.size() > shown)
        contents.lines.push_back("... and " + std::to_string(entries.size() - shown) + " more");
    return contents;
}

// A judgment as it was remembered; an uncertain one never is.
std::optional<FolderAnswer> remembered(const Json &stored) {
    const auto text_of = [&](const char *name) {
        const Json *value = stored.get(name);
        return value && value->type == Json::String ? std::optional(value->text) : std::nullopt;
    };
    const std::optional<Text> what = text_of("what"), role = text_of("role"), kept = text_of("kept");
    if (!what || !role || !kept || (*role != "unit" && *role != "collection") || (*kept != "sorted" && *kept != "dump"))
        return std::nullopt;
    return FolderAnswer{*what, *role, *kept};
}

}  // namespace

FolderEvidence folder_evidence(const Text &path, const Cancelled &cancelled, const Included &include, const Text &heading,
                               const Text &location, size_t budget) {
    if (is_link(path))
        throw Failure::value("Folder became a link");
    Contents contents = listing(path, cancelled, include, SHOWN, budget);
    std::vector<Text> lines = {heading.empty() ? "Folder: " + name_of(path) : heading};
    if (!location.empty())
        lines.push_back("Located in: " + location);
    if (!contents.entries) {
        lines.push_back("Total: empty");
    } else {
        const Totals &totals = contents.totals;
        Text total = "Total: " + totals.amount() + ", " + size_text(totals.size);
        if (totals.depth)
            total += ", up to " + std::to_string(totals.depth) + " level" + plural(static_cast<long long>(totals.depth)) + " deep";
        lines.push_back(total);
        const long long count = totals.types.total();
        Text types;
        for (const auto &[type, number] : totals.types.most_common(6)) {
            types += (types.empty() ? "" : ", ") + type + " " + grouped(std::to_string(number));
            if (number * 10 >= count)
                types += " (" + std::to_string(number * 100 / count) + "%)";
        }
        if (count)
            lines.push_back("File types: " + types);
        lines.push_back("Contents (" + std::to_string(contents.entries) + "):");
        for (const Text &line : contents.lines)
            lines.push_back("  " + line);
        // A wrapper folder (one subfolder, little else) is judged by what it wraps.
        if (contents.folders.size() == 1 && contents.entries <= 3) {
            const Text &wrapped = contents.folders[0];
            try {
                const Contents inside = listing(joined(path, wrapped), cancelled, include, SHOWN_INSIDE, budget);
                lines.push_back("Contents of " + wrapped + "/ (" + std::to_string(inside.entries) + "):");
                for (const Text &line : inside.lines)
                    lines.push_back("  " + line);
                contents.facts.items.push_back(Json::array({wrapped, inside.facts}));
            } catch (const Failure &failure) {
                if (failure.kind != Failure::Os)
                    throw;
                // A subfolder that cannot be opened says nothing more; the folder is still judged.
                lines.push_back("Contents of " + wrapped + "/: cannot be read");
            }
        }
    }
    const Text evidence = join(lines, "\n");
    Json folder = Json::array({"folder"});
    const Json identified = identity(info_of(path));
    folder.items.insert(folder.items.end(), identified.items.begin(), identified.items.end());
    Json facts = Json::array({std::move(folder)});
    facts.items.insert(facts.items.end(), contents.facts.items.begin(), contents.facts.items.end());
    return {evidence, cache_key(Json::array({evidence, std::move(facts)}))};
}

FolderPolicy::FolderPolicy(Model &model, Text scanner, Status progress, Cancelled cancelled, const Text &cache_path)
    : model(model), scanner(std::move(scanner)), progress(std::move(progress)), cancelled(std::move(cancelled)), cache(cache_path),
      version(cache_key(Json::array({"folder-role-v4", model.folder_prompt, model.cache_key()}))) {}

FolderJudgment FolderPolicy::classify(const Text &path, const Included &include, const Text &heading, const Text &location,
                                      bool required) {
    if (cancelled && cancelled())
        throw Interrupted("Folder classification stopped");
    try {
        const FolderEvidence evidence = folder_evidence(path, cancelled, include, heading, location);
        const Json before = directory_state(path);
        const Text key = cache_key(Json::array({version, evidence.signature}));
        std::optional<FolderAnswer> answer = remembered(cache.get(key));
        const bool cached = answer.has_value();
        if (!cached) {
            answer = model.describe_folder(evidence.text);
            if (folder_evidence(path, cancelled, include, heading, location).signature != evidence.signature)
                throw Failure::value("Folder changed during classification");
        }
        if (directory_state(path) != before)
            throw Failure::value("Folder changed during classification");
        if (!cached && answer->role != "uncertain")
            cache.put(key, Json::object({{"what", answer->what}, {"role", answer->role}, {"kept", answer->kept}}));
        const bool dump = answer->role == "collection" && answer->kept == "dump";
        log(Level::Info, LOG, "Folder role: " + name_of(path) + " -> " + answer->role + (dump ? ", a dump" : "") + " (" + answer->what + ")");
        return {answer->role, before, answer->what, dump};
    } catch (const Failure &failure) {
        log(Level::Warning, LOG, "Folder could not be classified: " + path + ": " + failure.text());
        if (required)
            throw;
        return {"uncertain", Json(), "", false};
    }
}

Included scan_filter(const Text &root, const std::vector<Text> &patterns) {
    std::vector<Glob> excluded;
    for (const Text &pattern : patterns)
        excluded.emplace_back(normcase(pattern));
    return [root, excluded = std::move(excluded)](const Text &path) {
        if (excluded.empty())
            return true;
        const Text name = normcase(name_of(path)), relative = normcase(relative_to(path, root));
        for (const Glob &pattern : excluded)
            if (pattern.matches(name) || pattern.matches(relative))
                return false;
        return true;
    };
}

ScanInventory FolderPolicy::scan(const Text &selected, const std::vector<Text> &exclude_patterns, const Progress &scan_progress) {
    const Text root = resolve_safe(selected);
    const auto [selectable, reason] = validate_root_selection(root);
    if (!selectable)
        throw Failure::value(reason);
    const Included matches = scan_filter(root, exclude_patterns);
    const std::map<Text, Text> standard = standard_folders();
    const Text where = describe_location(root, standard), home_folder = comparable(resolve(home()));

    const Included include = [&](const Text &path) {
        // Hidden entries at the top level are never organized.
        if ((parent_of(path) == root && starts_with(name_of(path), ".")) || !matches(path))
            return false;
        const Text relative = relative_to(path, root);
        try {
            checked_read_path(root, relative);
            return true;
        } catch (const Failure &failure) {
            if (failure.kind != Failure::Os && failure.kind != Failure::Value)
                throw;
            return false;
        }
    };
    // The folders of a folder that may be judged, in the order of their names.
    const auto children = [&](const Text &parent) {
        std::vector<Text> names = list_names(parent);
        std::sort(names.begin(), names.end(), [](const Text &one, const Text &other) {
            return WINDOWS ? lower(one) < lower(other) : one < other;
        });
        std::vector<Text> folders;
        for (const Text &name : names) {
            const Text path = joined(parent, name);
            if (!starts_with(name, ".") && is_valid_filename(name) && include(path) && is_folder(path))
                folders.push_back(path);
        }
        return folders;
    };
    // The home folder and the standard folders are where a person keeps files by definition (an
    // operating system fact), whatever they hold; the model judges every other folder.
    const auto personal = [&](const Text &path) { return comparable(path) == home_folder || standard.count(comparable(path)) > 0; };
    const auto judge = [&](const Text &path) -> FolderJudgment {
        if (personal(path)) {
            const auto known = standard.find(comparable(path));
            try {
                return {"collection", directory_state(path), "The user's " + (known == standard.end() ? "home" : known->second) + " folder."};
            } catch (const Failure &failure) {
                log(Level::Warning, LOG, "Standard folder unavailable: " + path + ": " + failure.text());
                return {"uncertain", Json(), ""};
            }
        }
        const Text inside = parent_of(path) == root ? where + ", which is being organized"
                                                    : relative_to(parent_of(path), root) + "/ in " + where;
        return classify(path, include, "Folder: " + relative_to(path, root), inside);
    };

    if (progress)
        progress("Checking folder structure…");
    Json records = Json::object();
    std::map<Text, Text> notes;
    std::vector<Text> allowed, dumps, unentered;
    bool collection = false;
    long long failed = 0;
    staged(LOG, "Folder classification", [&] {
        log(Level::Info, LOG, "Location: " + where);
        const FolderJudgment chosen = personal(root) ? FolderJudgment{"collection", directory_state(root)}
                                                     : classify(root, include, "Folder: " + where + ", selected for organizing", "", true);
        collection = chosen.role == "collection";
        if (!collection)
            return;
        records.members.emplace_back(".", chosen.state);
        const int slots = model.slots();
        size_t budget = SURVEY_FOLDERS;
        std::vector<Text> pending = children(root);
        while (!pending.empty()) {
            if (pending.size() > budget) {
                log(Level::Warning, LOG, "Folder survey limit reached: " + std::to_string(pending.size() - budget) + " folders left unentered");
                for (size_t index = budget; index < pending.size(); ++index)
                    unentered.push_back(relative_to(pending[index], root));
                pending.resize(budget);
            }
            budget -= pending.size();
            const std::vector<FolderJudgment> judged = in_parallel(pending, slots, judge);
            std::vector<Text> following;
            for (size_t index = 0; index < pending.size(); ++index) {
                const Text relative = relative_to(pending[index], root);
                notes[relative] = judged[index].what;
                if (judged[index].role != "collection") {
                    if (judged[index].state.null())
                        ++failed;
                    unentered.push_back(relative);
                    continue;
                }
                // A folder can disappear or lose access between classification and listing.
                try {
                    for (const Text &child : children(pending[index]))
                        following.push_back(child);
                } catch (const Failure &failure) {
                    log(Level::Warning, LOG, "Folder unavailable: " + relative + ": " + failure.text());
                    ++failed;
                    unentered.push_back(relative);
                    continue;
                }
                records.members.emplace_back(item_key(relative), judged[index].state);
                allowed.push_back(relative);
                if (judged[index].dump)
                    dumps.push_back(relative);
            }
            pending = std::move(following);
        }
    });
    ScanInventory inventory;
    if (!collection) {
        inventory.root = root;
        inventory.protected_directories = {"."};
        return inventory;
    }
    staged(LOG, "Native inventory", [&] {
        inventory = Scanner(root, scanner, exclude_patterns, scan_progress, cancelled, 0, allowed).scan();
    });
    inventory.error_count += failed;
    inventory.authorization = std::move(records);
    inventory.folder_notes = std::move(notes);
    inventory.dumps = std::move(dumps);
    std::set<Text> held(inventory.protected_directories.begin(), inventory.protected_directories.end());
    held.insert(unentered.begin(), unentered.end());
    inventory.protected_directories.assign(held.begin(), held.end());
    log(Level::Info, LOG, "Inventory: files=" + std::to_string(inventory.entries.size()) + " folders=" + std::to_string(inventory.directories.size())
                              + " protected=" + std::to_string(inventory.protected_directories.size())
                              + " skipped=" + std::to_string(inventory.skipped_count) + " errors=" + std::to_string(inventory.error_count));
    return inventory;
}
