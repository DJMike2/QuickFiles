#include "organizer/planner.h"

#include "checks/checks.h"
#include "filesystem/file_kinds.h"
#include "parallel.h"
#include "reading/inkskim.h"
#include "scan/folder_policy.h"
#include "text.h"

namespace {

constexpr const char *LOG = "app.core.planner";
// Titles, headings and identifying codes come first in a document; the beginning is enough to
// say what a file is and keeps each request small.
constexpr size_t DESCRIBE_CHARS = 1500;
// The long side, in pixels, of the picture that shows a file without text to the model.
const std::map<Text, int> PICTURE_SIDE = {{"image", 1024}, {"scan", 1280}, {"video", 1024}};
// Names on each side of a file in name order: series and families sit next to each other.
constexpr size_t NEIGHBOURS = 2;

Json listed(const std::vector<Text> &texts) {
    return Json::array(std::vector<Json>(texts.begin(), texts.end()));
}

// The collections a file may be moved into: their paths, file names and survey description.
// One that only holds subfolders so far (Photos/ with a folder per trip) is a destination too.
std::vector<ExistingFolder> existing_folders(const ScanInventory &inventory) {
    std::map<Text, std::vector<Text>> names;
    for (const FileEntry &entry : inventory.entries)
        if (entry.depth)
            names[folder_part(entry.rel_path)].push_back(name_part(entry.rel_path));
    std::vector<ExistingFolder> existing;
    for (const Text &path : inventory.directories) {
        const bool dump = std::find(inventory.dumps.begin(), inventory.dumps.end(), path) != inventory.dumps.end();
        if (dump || !inventory.authorization.get(item_key(path)))
            continue;
        sort_by(names[path], casefold);
        const auto note = inventory.folder_notes.find(path);
        existing.push_back({path, names[path], note == inventory.folder_notes.end() ? "" : note->second});
    }
    return existing;
}

// A numbered series takes precedence over nearby names. Walk each sorted folder once
// instead of searching the same list for every file.
std::map<int, Text> name_context(const FileRows &rows) {
    std::map<int, Text> context;
    for (const FileRows &members : series_of(rows)) {
        const Text series = "\nOne of a series of " + std::to_string(members.size()) + " files named " + members.front()->name + " to "
                            + members.back()->name;
        for (const FileRow row : members)
            context[row->id] = series;
    }
    std::map<Text, FileRows> folders;
    for (const FileRow row : rows)
        folders[folder_part(row->rel_path)].push_back(row);
    for (auto &[folder, files] : folders) {
        sort_by(files, [](FileRow file) { return casefold(file->name); });
        for (size_t index = 0; index < files.size(); ++index) {
            Text &hint = context[files[index]->id];
            if (!hint.empty())
                continue;
            const size_t first = index - std::min(index, NEIGHBOURS);
            const size_t end = std::min(files.size(), index + 1 + NEIGHBOURS);
            std::vector<Text> nearby;
            for (size_t other = first; other < end; ++other)
                if (other != index)
                    nearby.push_back(files[other]->name);
            if (!nearby.empty())
                hint = "\nNearby files: " + join(nearby, " | ");
        }
    }
    return context;
}

Text request_text(const DescribedFile &file, const Text &context) {
    Text request = "File: " + file.name + "\nType: " + type_label(file.name) + ", " + size_text(file.size) + ", modified "
                   + local_date(file.modified);
    if (!file.facts.empty())
        request += "\nDetails: " + file.facts;
    if (file.basis == "content")
        request += Text("\nText") + (length(file.evidence) > DESCRIBE_CHARS ? " (beginning only)" : "") + ":\n"
                   + first(file.evidence, DESCRIBE_CHARS);
    else if (file.basis == "archive_listing")
        request += "\nArchive contents (names only, not opened):\n" + first(file.evidence, DESCRIBE_CHARS);
    else if (file.basis == "image")
        request += "\nContents: the attached picture is this file.";
    else if (file.basis == "scan")
        request += "\nContents: no text layer; the attached picture is its first page.";
    else if (file.basis == "video")
        request += "\nContents: the attached picture shows four moments of this video.";
    else
        request += "\nContents: not readable; only the name and type are known.";
    request += context;
    return request;
}

// The words of a name as people read them: its runs of three letters or more, and its numbers
// of two digits or more.
std::vector<Text> name_words(const Text &stem) {
    std::vector<Text> words;
    Characters word;
    bool number = false;
    // The space at the end closes the last word.
    for (const char32_t character : characters(casefold(stem) + " ")) {
        const bool digit = is_digit(character), letter = is_word(character) && !digit && character != '_';
        if (!word.empty() && (number ? digit : letter)) {
            word += character;
            continue;
        }
        if (word.size() >= (number ? 2u : 3u))
            words.push_back(utf8(word));
        word.clear();
        if (digit || letter) {
            word += character;
            number = digit;
        }
    }
    return words;
}

// The proposed name as a file name when the file's own name says nothing about it, else "".
//
// A name says something when one of its words occurs in what the file was found to be: "lab3
// writeup" names a lab, "5038", "IMG_0412" and "t" name nothing. Only a file whose text or picture
// was seen, and whose name is for people rather than programs (a document or a picture), gets a
// new one.
Text clear_name(const DescribedFile &file, const FileAnswer &answer) {
    // Types whose names are chosen by people. Code, configuration and data files are found by name.
    static const Extensions named_by_people = merged(
        {extensions_of("image"), extensions_of("document"), extensions_of("spreadsheet"), extensions_of("presentation")});
    const auto [stem, extension] = split_extension(file.name);
    Text name = folder_name(answer.name);
    if (ends_with(casefold(name), casefold(extension))) {
        name = first(name, length(name) - std::min(length(name), length(extension)));
        name.erase(name.find_last_not_of(" .") + 1);
    }
    const bool seen = file.basis == "content" || PICTURE_SIDE.count(file.basis);
    if (!seen || !named_by_people.count(lower(extension)) || name.empty() || label_key(name) == label_key(stem)
        || !is_valid_filename(name + extension))
        return "";
    const Text found = label_key(answer.what + " " + join(answer.things, " ") + " " + name);
    const std::vector<Text> words = name_words(stem);
    const bool says_something = std::any_of(words.begin(), words.end(), [&](const Text &word) { return found.find(word) != NONE; });
    return says_something ? "" : name + extension;
}

// The model's answer as the file's facts: distinct things only, and the proposed name when it is
// a clearer one. A file known only by its name (and the tags it carries) can be about nothing they
// do not say; a thing from elsewhere (a nearby file's name) is dropped.
void accept(DescribedFile &file, const FileAnswer &answer) {
    // The camera that took a picture is a fact about the file, not what the file is about.
    const Text camera = label_key(camera_named(file.facts));
    const Text own = label_key(file.name + file.facts);
    std::set<Text> seen;
    file.things.clear();
    for (const Text &thing : answer.things) {
        const Text key = label_key(thing);
        if (key.empty() || (!camera.empty() && (camera.find(key) != NONE || key.find(camera) != NONE)))
            continue;
        if ((file.basis != "filename" || own.find(key) != NONE) && seen.insert(key).second)
            file.things.push_back(thing);
    }
    file.what = answer.what;
    file.category = answer.category;
    file.name_new = clear_name(file, answer);
}

// An empty result means no copies. Each group must contain distinct paths from this comparison.
std::optional<std::vector<std::vector<Text>>> equal_groups(const Json &stored, const std::vector<Text> &alike) {
    if (stored.type != Json::Array)
        return std::nullopt;
    std::unordered_set<Text> remaining(alike.begin(), alike.end());
    std::vector<std::vector<Text>> groups;
    for (const Json &same : stored.items) {
        if (same.type != Json::Array || same.items.size() < 2)
            return std::nullopt;
        auto &group = groups.emplace_back();
        for (const Json &path : same.items) {
            if (path.type != Json::String || !remaining.erase(path.text))
                return std::nullopt;
            group.push_back(path.text);
        }
    }
    return groups;
}

// A description as it was remembered, when it is one.
std::optional<FileAnswer> remembered(const Json &stored) {
    const Json *what = stored.get("what"), *things = stored.get("things"), *category = stored.get("category"), *name = stored.get("name");
    if (stored.members.size() != 4 || !what || !things || !category || !name || what->type != Json::String || what->text.empty()
        || things->type != Json::Array || category->type != Json::String || name->type != Json::String)
        return std::nullopt;
    FileAnswer answer{what->text, {}, category->text, name->text};
    for (const Json &thing : things->items) {
        if (thing.type != Json::String)
            return std::nullopt;
        answer.things.push_back(thing.text);
    }
    return answer;
}

// The clearer name of every file that gets one. Where that name is already used in the folder the
// file ends up in, it is numbered ("Receipt 2.jpg").
std::map<int, Text> new_names(const Text &root, const std::vector<DescribedFile> &files, const std::map<int, Placement> &placed) {
    // A file that is not moved stays in its own folder (a dump's file is renamed there).
    const auto folder_of = [&](const DescribedFile &file) {
        const auto moved = placed.find(file.id);
        return moved == placed.end() ? folder_part(file.rel_path) : moved->second.folder;
    };
    std::set<std::pair<Text, Text>> used;  // a folder, and a name in it without case
    for (const DescribedFile &file : files)
        if (file.name_new.empty())
            used.insert({folder_of(file), casefold(file.name)});
    std::map<int, Text> names;
    for (const DescribedFile &file : files) {
        if (file.name_new.empty())
            continue;
        const Text folder = folder_of(file);
        const auto [stem, extension] = split_extension(file.name_new);
        Text name = file.name_new;
        for (int number = 2; used.count({folder, casefold(name)}) || exists(item_path(root, folder.empty() ? name : folder + "/" + name)); ++number)
            name = stem + " " + std::to_string(number) + extension;
        used.insert({folder, casefold(name)});
        names[file.id] = name;
    }
    return names;
}

}  // namespace

Planner::Planner(Model &model, Text scanner, Status progress, Cancelled cancelled, bool shortcuts_movable, bool executables_movable,
                 Text cache_path, RecordingFacts recording_facts, Pictures pictures)
    : model(model), scanner(std::move(scanner)), progress(std::move(progress)), cancelled(std::move(cancelled)),
      shortcuts_movable(shortcuts_movable), executables_movable(executables_movable), cache_path(std::move(cache_path)),
      recording_facts(std::move(recording_facts)), pictures(std::move(pictures)) {}

void Planner::check() const {
    if (cancelled && cancelled())
        throw Interrupted("Planning stopped");
}

// A cache inside the selected folder would itself be scanned and organized.
void Planner::keep_cache_outside(const Text &root) {
    if (!cache_path.empty() && within(resolve(cache_path), root))
        cache_path.clear();
    cache = LocalCache(cache_path);
}

std::pair<ScanInventory, OrganizationPlan> Planner::scan(const Text &selected, const std::vector<Text> &exclude_patterns,
                                                         const Progress &scan_progress, const std::unordered_set<Text> *only_files,
                                                         bool existing_only) {
    if (!model.available())
        throw ModelFailure("Local AI is required. Install the AI engine and model using Setup AI.");
    const Text root = resolve(selected);
    keep_cache_outside(root);
    ScanInventory inventory = FolderPolicy(model, scanner, progress, cancelled, cache_path).scan(root, exclude_patterns, scan_progress);
    OrganizationPlan made = plan(inventory, only_files, existing_only, existing_only ? nullptr : &inventory.authorization);
    return {std::move(inventory), std::move(made)};
}

Text Planner::preview(const Text &root, const DescribedFile &file, const Previews &prepared) const {
    const Text path = checked_path(root, relative(file.rel_path));
    if (!pictures || identity(info_of(path)) != file.source_identity)
        throw Failure::value("File changed or could not be decoded");
    if (const auto ready = prepared.find(file.id); ready != prepared.end())
        return ready->second;
    Text image = pictures(path, file.basis, PICTURE_SIDE.at(file.basis));
    if (image.empty() || identity(info_of(checked_path(root, relative(file.rel_path)))) != file.source_identity)
        throw Failure::value("File changed or could not be decoded");
    return image;
}

// equal_items, remembered while none of the files changes: large equal files are compared once,
// not on every scan. Apply always compares the contents again.
std::vector<std::vector<Text>> Planner::remembered_equal(const std::vector<Text> &alike, const Cancelled &stopped,
                                                          const IdleWork &idle) const {
    Json unchanged = Json::array();
    for (const Text &path : alike)
        unchanged.items.push_back(Json::array({path, identity(info_of(path))}));
    const Text key = cache_key(Json::array({"equal-files-v1", unchanged}));
    if (const auto groups = equal_groups(cache.get(key), alike))
        return *groups;
    const std::vector<std::vector<Text>> groups = equal_items(alike, stopped, scanner, idle);
    Json kept = Json::array();
    for (const std::vector<Text> &same : groups)
        kept.items.push_back(listed(same));
    cache.put(key, kept);
    return groups;
}

// The extra copies among the files directly inside the selected folder: only those can be
// offered for the Trash.
Planner::Copies Planner::copies(OrganizationPlan &plan, std::vector<DescribedFile> &files, Previews *previews) const {
    std::vector<Text> paths;
    std::map<Text, int> ids;
    const auto changed = [&](const DescribedFile &file) {
        if (file.rel_path.find('/') != NONE)
            return false;
        try {
            const Text path = checked_path(plan.root, relative(file.rel_path));
            if (identity(info_of(path)) != file.source_identity)
                return true;
            paths.push_back(path);
            ids[path] = file.id;
            return false;
        } catch (const Failure &) {
            return true;
        }
    };
    const size_t before = files.size();
    files.erase(std::remove_if(files.begin(), files.end(), changed), files.end());
    if (before != files.size())
        plan.warnings.push_back("Skipped files that changed or became inaccessible before comparison.");

    // A loose file of unique size cannot be trashed as a duplicate. Start with scans
    // and videos, leaving the model calls in their usual order after comparison.
    FileRows jobs;
    size_t cursor = 0, budget = 4 * 1024 * 1024;
    const IdleWork prepare_one = [&] {
        if (!previews || !budget)
            return false;
        if (jobs.empty()) {
            std::map<long long, int> counts;
            for (const auto &file : files)
                ++counts[file.size];
            for (const char *kind : {"scan", "video", "image"})
                for (const auto &file : files)
                    if (file.basis == kind && counts[file.size] == 1 && file.rel_path.find('/') == NONE)
                        jobs.push_back(&file);
        }
        if (cursor == jobs.size())
            return false;
        const auto &file = *jobs[cursor++];
        try {
            Text image = preview(plan.root, file, *previews);
            if (image.size() > budget)
                return false;
            budget -= image.size();
            previews->emplace(file.id, std::move(image));
        } catch (const Failure &) {
            // Description will retry and report any failure.
        }
        return cursor < jobs.size() && budget > 0;
    };
    Copies found;
    for (const auto &[copy, kept] : find_duplicates(paths, cancelled, [&](const std::vector<Text> &alike, const Cancelled &stopped) {
             return remembered_equal(alike, stopped, prepare_one);
         }))
        found.emplace_back(ids.at(copy), ids.at(kept));
    return found;
}

// Compare protected projects as whole folders. Their contents are never individually moved.
std::vector<PlanAction> Planner::trash(const Text &root, const ScanInventory &inventory, const std::vector<DescribedFile> &files,
                                       const Copies &copies) const {
    std::map<int, const DescribedFile *> by_id;
    for (const DescribedFile &file : files)
        by_id[file.id] = &file;
    std::vector<PlanAction> actions;
    for (const auto &[copy, kept] : copies)
        actions.push_back({"trash", by_id.at(copy)->rel_path, by_id.at(kept)->rel_path, "", "Exact copy of " + by_id.at(kept)->name,
                           by_id.at(copy)->source_identity});
    std::vector<Text> folders;
    // A protected folder can also appear in the full directory list. Compare each path once.
    std::set<Text> seen;
    for (const std::vector<Text> *names : {&inventory.directories, &inventory.protected_directories})
        for (const Text &name : *names)
            if (name != "." && name.find('/') == NONE && seen.insert(name).second)
                folders.push_back(joined(root, name));
    const Included include = scan_filter(root, inventory.exclude_patterns);
    std::vector<std::pair<Text, Text>> same = find_duplicates(folders, cancelled, nullptr, include);
    sort_by(same, [](const std::pair<Text, Text> &pair) { return comparable(pair.first); });
    for (const auto &[copy, kept] : same)
        actions.push_back({"trash", name_of(copy), name_of(kept), "", "Exact copy of the folder " + name_of(kept), Json()});
    return actions;
}

// What the model says each file is: its description, named things, category and a clear name.
// A file stays without them when the model gave no usable answer.
void Planner::describe(OrganizationPlan &plan, std::vector<DescribedFile> &files, const Copies &copies, const Previews &previews) {
    FileRows rows;
    std::map<int, DescribedFile *> by_id;
    for (DescribedFile &file : files) {
        rows.push_back(&file);
        if (!copies.empty())
            by_id[file.id] = &file;
    }
    const auto context = name_context(rows);
    struct Pending {
        DescribedFile *file;
        Text request, key;
    };
    std::vector<Pending> pending;
    const Text model_key = model.cache_key();
    for (DescribedFile &file : files) {
        if (std::any_of(copies.begin(), copies.end(), [&](const std::pair<int, int> &copy) { return copy.first == file.id; }))
            continue;
        const Text request = request_text(file, context.at(file.id));
        // A picture is not in the request text; the file's identity stands for it in the key.
        const auto side = PICTURE_SIDE.find(file.basis);
        const Json shown = side == PICTURE_SIDE.end() ? Json() : Json::array({file.source_identity, side->second});
        const Text key = cache_key(Json::array({"file-description-v3", model.file_prompt, model_key, request, shown}));
        if (const std::optional<FileAnswer> answer = remembered(cache.get(key)))
            accept(file, *answer);
        else
            pending.push_back({&file, request, key});
    }
    if (!pending.empty() && progress)
        progress("Reading what each file is…");
    std::atomic<int> failed_pictures{0}, failed_answers{0};
    each_in_parallel(pending.size(), model.slots(), [&](size_t index) {
        Pending &asked = pending[index];
        DescribedFile &file = *asked.file;
        Text picture;
        if (PICTURE_SIDE.count(file.basis)) {
            try {
                picture = preview(plan.root, file, previews);
            } catch (const Failure &failure) {
                ++failed_pictures;
                log(Level::Warning, LOG, "Preview failed for " + file.rel_path + ": " + failure.text());
                return;
            }
        }
        FileAnswer answer;
        try {
            answer = model.describe_file(asked.request, picture);
        } catch (const ModelFailure &failure) {
            ++failed_answers;
            log(Level::Warning, LOG, "File description failed; the file stays: " + file.rel_path + ": " + failure.text());
            return;
        }
        accept(file, answer);
        cache.put(asked.key, Json::object({{"what", answer.what}, {"things", listed(answer.things)}, {"category", answer.category},
                                           {"name", answer.name}}));
    });
    if (const int count = failed_answers.load())
        plan.warnings.push_back("Local AI could not describe " + std::to_string(count) + " file" + plural(count) + ". Left in place.");
    // A broken picture can itself have copies. Keep them with the original if decoding failed.
    if (const int count = failed_pictures.load()) {
        plan.warnings.push_back("Could not preview " + std::to_string(count) + " media file" + plural(count) + ". Left in place.");
        std::unordered_set<Text> held;
        for (const DescribedFile &file : files)
            if (file.what.empty() && PICTURE_SIDE.count(file.basis))
                held.insert(file.rel_path);
        plan.actions.erase(std::remove_if(plan.actions.begin(), plan.actions.end(), [&](const PlanAction &action) {
                               return action.type == "trash" && held.count(action.dst_rel);
                           }), plan.actions.end());
    }
    for (const auto &[copy, original] : copies) {
        // A copy keeps its own name.
        by_id.at(copy)->what = by_id.at(original)->what;
        by_id.at(copy)->things = by_id.at(original)->things;
        by_id.at(copy)->category = by_id.at(original)->category;
    }
    log(Level::Info, LOG, "File descriptions: files=" + std::to_string(files.size()) + " described=" + std::to_string(pending.size())
                              + " cached=" + std::to_string(files.size() - pending.size() - copies.size()) + " copies="
                              + std::to_string(copies.size()));
}

// Reuse the last grouping only when the file descriptions, destinations, prompts, model and
// grouping rules still match. Paths outlive the IDs assigned during a single scan.
std::map<int, Placement> Planner::group(OrganizationPlan &plan, const std::vector<DescribedFile> &files, const std::vector<ExistingFolder> &existing,
                                        bool existing_only) {
    std::map<Text, int> ids;
    const Text &root = plan.root;
    std::map<int, Text> paths;
    Json facts = Json::array(), folders = Json::array();
    for (const DescribedFile &file : files) {
        ids[file.rel_path] = file.id;
        paths[file.id] = file.rel_path;
        facts.items.push_back(Json::array({file.rel_path, file.basis, file.what, listed(file.things), file.category}));
    }
    std::sort(facts.items.begin(), facts.items.end(), [](const Json &one, const Json &other) { return one.items[0].text < other.items[0].text; });
    for (const ExistingFolder &folder : existing)
        folders.items.push_back(Json::object({{"path", folder.path}, {"names", listed(folder.names)}, {"about", folder.about}}));
    const Text key = cache_key(Json::array({GROUPING_VERSION, model.organizer_prompts, model.cache_key(), root, facts, folders, existing_only}));
    const Json stored = cache.get(key);
    std::map<int, Placement> placed;
    bool reusable = stored.type == Json::Object;
    for (const auto &[path, placement] : stored.members) {
        reusable = reusable && ids.count(path) && placement.type == Json::Array && placement.items.size() == 2
                   && placement.items[0].type == Json::String && placement.items[1].type == Json::String;
        if (!reusable)
            break;
        placed[ids.at(path)] = {placement.items[0].text, placement.items[1].text};
    }
    if (reusable) {
        log(Level::Info, LOG, "Grouping reused for an unchanged folder: files=" + std::to_string(files.size()));
        return placed;
    }
    Grouping grouping(model, root, existing, !existing_only, progress);
    const Ordered<int, Placement> &grouped = grouping.place(files);
    // A run in which model calls failed (the engine was busy or still starting) is shown but
    // not remembered: the next scan asks again instead of repeating a thinner result.
    if (grouping.failures()) {
        plan.warnings.push_back("Local AI could not finish grouping. Scan again to retry.");
    } else {
        Json kept = Json::object();
        for (const auto &[id, placement] : grouped)
            kept.members.emplace_back(paths.at(id), Json::array({placement.folder, placement.reason}));
        cache.put(key, kept);
    }
    return {grouped.begin(), grouped.end()};
}

OrganizationPlan Planner::plan(const ScanInventory &inventory, const std::unordered_set<Text> *only_files, bool existing_only, Json *preview) {
    check();
    OrganizationPlan plan;
    plan.root = clean(inventory.root);
    plan.authorization = folder_records(inventory.authorization);
    const Text &root = plan.root;
    keep_cache_outside(root);
    if (inventory.authorization.members.empty()) {
        if (!inventory.entries.empty())
            throw Failure::value("Folder authorization is missing; collect the inventory with Planner.scan");
        return plan;
    }
    std::vector<DescribedFile> files;
    bool prepare_previews = false;
    staged(LOG, "Content preparation", [&] {
        Preparation preparation(progress, cancelled, cache_path, shortcuts_movable, executables_movable, recording_facts,
                                inkskim_binary(scanner));
        for (PreparedFile &file : preparation.prepare(inventory, only_files))
            files.push_back({std::move(file)});
        prepare_previews = pictures && !existing_only && preparation.cache_hits.load() == 0;
        if (const int count = preparation.locked.load())
            plan.warnings.push_back("Skipped " + std::to_string(count) + " password-protected PDF" + plural(count) + ".");
        if (const int count = preparation.unreadable.load())
            plan.warnings.push_back("Could not read " + std::to_string(count) + " file" + plural(count) + ". Left in place.");
    });
    std::vector<ExistingFolder> existing = existing_folders(inventory);
    Copies same;
    Previews previews;
    staged(LOG, "Duplicates", [&] {
        same = copies(plan, files, prepare_previews ? &previews : nullptr);
        if (existing_only)
            return;
        // A full scan ends in a preview, so the extra copies are offered for the Trash and
        // leave the plan here: the model never sees them. A watched arrival is applied
        // without a preview; there a copy is only described once and filed with its twin.
        plan.actions = trash(root, inventory, files, same);
        std::set<Text> gone;
        for (const PlanAction &action : plan.actions)
            gone.insert(action.src_rel);
        // A duplicate folder also covers any loose files the survey found inside it.
        const auto trashed = [&](const Text &path) { return gone.count(path.substr(0, path.find('/'))) > 0; };
        files.erase(std::remove_if(files.begin(), files.end(), [&](const DescribedFile &file) { return trashed(file.rel_path); }),
                    files.end());
        existing.erase(std::remove_if(existing.begin(), existing.end(), [&](const ExistingFolder &folder) { return trashed(folder.path); }),
                       existing.end());
        same.clear();
        log(Level::Info, LOG, "Duplicates: " + std::to_string(gone.size()) + " offered for the Trash");
    });
    if (!files.empty() && (!existing.empty() || !existing_only)) {
        staged(LOG, "File descriptions", [&] { describe(plan, files, same, previews); });
        previews.clear();
        std::map<int, Placement> placed;
        staged(LOG, "Grouping", [&] { placed = group(plan, files, existing, existing_only); });
        // A watched arrival is applied without a preview, so it keeps its name.
        const std::map<int, Text> renamed = existing_only ? std::map<int, Text>() : new_names(root, files, placed);
        for (const DescribedFile &file : files) {
            const auto moved = placed.find(file.id);
            const Text folder = moved == placed.end() ? "" : moved->second.folder;
            log(Level::Info, LOG, "File " + file.rel_path + " -> " + (folder.empty() ? "stays" : folder) + " (things: "
                                      + (file.things.empty() ? "-" : join(file.things, " | ")) + "; category: "
                                      + (file.category.empty() ? "-" : file.category) + ")");
            const auto named = renamed.find(file.id);
            const Text name = named == renamed.end() ? file.name : named->second;
            const Text why_renamed = name == file.name ? "" : "\nRenamed from " + file.name + ": that name said nothing about the file.";
            if (!folder.empty())
                plan.actions.push_back({"move", file.rel_path, folder + "/" + name, folder,
                                        file.what + "\nWhy here: " + moved->second.reason + why_renamed, file.source_identity});
            else if (!why_renamed.empty())
                plan.actions.push_back({"rename", file.rel_path, file.rel_path.substr(0, file.rel_path.rfind('/') + 1) + name, "",
                                        file.what + why_renamed, file.source_identity});
        }
    }
    check();
    if (preview)
        refresh_preview(plan, *preview);
    const ValidationReport report = Validator(root, shortcuts_movable, executables_movable).validate_plan(plan);
    // A rejected move can leave a new folder with a single file; that folder is not made.
    std::map<Text, int> moves;
    for (const PlanAction &action : report.valid_actions)
        moves[action.category] += action.type == "move";
    const auto kept_folder = [&](const Text &path) {
        return std::any_of(existing.begin(), existing.end(), [&](const ExistingFolder &folder) { return folder.path == path; });
    };
    plan.actions.clear();
    for (const PlanAction &action : report.valid_actions)
        if (action.type != "move" || moves[action.category] >= 2 || kept_folder(action.category))
            plan.actions.push_back(action);
    plan.warnings = report.warnings;
    // A duplicate folder can contain many inventoried files, or none if it was protected.
    std::unordered_set<Text> sources;
    for (const PlanAction &action : plan.actions)
        sources.insert(action.src_rel);
    for (const FileEntry &entry : inventory.entries)
        if (!sources.count(entry.rel_path) && !sources.count(entry.rel_path.substr(0, entry.rel_path.find('/'))))
            ++plan.excluded_count;
    log(Level::Info, LOG, "Preview ready: moves=" + std::to_string(plan.actions.size()) + " held=" + std::to_string(plan.excluded_count)
                              + " warnings=" + std::to_string(plan.warnings.size()));
    return plan;
}
