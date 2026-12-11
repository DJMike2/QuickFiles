#include "grouping.h"

#include "checks.h"
#include "file_kinds.h"
#include "file_reading.h"
#include "parallel.h"
#include "text.h"

#include <iterator>
#include <numeric>
#include <tuple>

namespace {

const char *const LOG = "app.core.grouping";
// A listing is the shared prefix of every judgment request in its batch. This bound keeps it near
// 3,000 tokens, so several concurrent requests still fit the shared model context together.
constexpr size_t LISTING_CHARS = 9000;
// The share of a listing that the existing folders may take.
constexpr size_t EXISTING_CHARS = LISTING_CHARS / 3;
constexpr size_t EXAMPLE_WHAT = 70;
// A word shared by more labels than this says little about any two of them (a year, "the"), so it
// does not make them candidates for a same-thing comparison.
constexpr long long COMMON_WORD_LABELS = 8;
// Files that one device or program numbered: this many names that differ only in their digits.
constexpr size_t SERIES_MIN = 4, SERIES_SHOWN = 6;

using Words = std::set<Text>;

// The folder and the name of a relative path; a name alone is in no folder.
Text folder_part(const Text &path) {
    const size_t slash = path.rfind('/');
    return slash == NONE ? "" : path.substr(0, slash);
}

Text name_part(const Text &path) {
    return path.substr(path.rfind('/') + 1);
}

// The words of a text without case: its runs of letters and digits that are at least that long.
Words words_of(const Text &text, size_t shortest = 3) {
    Words words;
    Characters word;
    // The space at the end closes the last word.
    for (const char32_t character : characters(casefold(compact(text)) + " ")) {
        if (is_word(character) && character != '_') {
            word += character;
            continue;
        }
        if (word.size() >= shortest)
            words.insert(utf8(word));
        word.clear();
    }
    return words;
}

// The words of a kind of file, singular or plural alike: "Game screenshots" -> game, screenshot.
Words kind_words(const Text &text) {
    Words words;
    for (const Text &word : words_of(text))
        words.insert(length(word) > 3 && ends_with(word, "s") ? word.substr(0, word.size() - 1) : word);
    return words;
}

Words shared(const Words &one, const Words &other) {
    Words both;
    std::set_intersection(one.begin(), one.end(), other.begin(), other.end(), std::inserter(both, both.end()));
    return both;
}

bool all_in(const Words &words, const Words &others) {
    return std::includes(others.begin(), others.end(), words.begin(), words.end());
}

// Whether two sets of words share one that few labels have.
bool share_a_telling_word(const Words &one, const Words &other, const Counter<Text> &spread) {
    const Words both = shared(one, other);
    return std::any_of(both.begin(), both.end(), [&](const Text &word) { return spread.of(word) <= COMMON_WORD_LABELS; });
}

std::pair<Text, Text> in_order(const Text &one, const Text &other) {
    return one < other ? std::pair(one, other) : std::pair(other, one);
}

// The names that stood for one folder stand for another.
void redirect(std::map<Text, Text> &names, const Text &from, const Text &to) {
    for (auto &[key, folder] : names)
        if (folder == from)
            folder = to;
}

// No name stands for the folder any more.
void forget(std::map<Text, Text> &names, const Text &folder) {
    for (auto name = names.begin(); name != names.end();)
        name = name->second == folder ? names.erase(name) : std::next(name);
}

// A name the model coined, in plain words: it tends to copy the file names' style.
Text spaced(Text name) {
    std::replace(name.begin(), name.end(), '_', ' ');
    return name;
}

// str.capitalize() for a word without case.
Text capitalized(const Text &word) {
    const Text initial = first(word, 1);
    return upper(initial) + lower(word.substr(initial.size()));
}

Text files_counted(size_t count) {
    return std::to_string(count) + " file" + plural(static_cast<long long>(count));
}

// "image", "video" or "audio" for a picture, a video or a sound file; "" for any other file.
Text media_kind(const Text &name) {
    const Text extension = lower(split_extension(name).second);
    for (const char *kind : {"image", "video", "audio"})
        if (extensions_of(kind).count(extension))
            return kind;
    return "";
}

// "4 .mp4, 1 .png": what kinds of file a folder holds, the most common first.
Text file_kinds(const std::vector<Text> &names) {
    Counter<Text> kinds;
    for (const Text &name : names) {
        const Text extension = lower(split_extension(name).second);
        kinds.add(extension.empty() ? "no extension" : extension);
    }
    Text text;
    for (const auto &[kind, count] : kinds.most_common(4))
        text += (text.empty() ? "" : ", ") + std::to_string(count) + " " + kind;
    return text;
}

std::vector<Text> names_of(const FileRows &rows) {
    std::vector<Text> names;
    for (const FileRow row : rows)
        names.push_back(row->name);
    return names;
}

// One file as a judgment sees it: its name, what it is and the named things found in it.
Text file_text(FileRow row) {
    return "File: " + row->name + "\nWhat it is: " + row->what + (row->things.empty() ? "" : "\nNames in it: " + join(row->things, "; "));
}

// "- name: what it is" for the first files, one on each line.
Text file_lines(const FileRows &rows, size_t limit, const char *lead) {
    std::vector<Text> lines;
    for (size_t index = 0; index < std::min(limit, rows.size()); ++index)
        lines.push_back(lead + rows[index]->name + ": " + rows[index]->what);
    return join(lines, "\n");
}

// The rows whose check passed.
FileRows fitting(const FileRows &rows, const std::vector<bool> &fits) {
    FileRows chosen;
    for (size_t index = 0; index < rows.size(); ++index)
        if (fits[index])
            chosen.push_back(rows[index]);
    return chosen;
}

// The files, each to be moved for the same reason.
std::vector<std::pair<FileRow, Text>> each_for(const FileRows &rows, const Text &reason) {
    std::vector<std::pair<FileRow, Text>> members;
    for (const FileRow row : rows)
        members.emplace_back(row, reason);
    return members;
}

FileRows without(const FileRows &rows, FileRow left_out) {
    FileRows others;
    for (const FileRow row : rows)
        if (row != left_out)
            others.push_back(row);
    return others;
}

// The files a planned folder holds so far.
const FileRows &members_of(const Ordered<Text, FileRows> &planned, const Text &path) {
    static const FileRows none;
    const FileRows *members = planned.find(path);
    return members ? *members : none;
}

// The most common value, and how many times it was counted.
std::pair<Text, size_t> most_common(const Counter<Text> &counter) {
    if (counter.empty())
        return {"", 0};
    const auto [value, count] = counter.most_common(1)[0];
    return {value, static_cast<size_t>(count)};
}

// The things at least two of a planned folder's files name, most common first: what the folder
// is about beyond its name (a course code's title, a project's client).
Text known_by(const FileRows &members) {
    std::map<Text, Counter<Text>> spelling;
    for (const FileRow row : members)
        for (const Text &thing : row->things)
            spelling[label_key(thing)].add(thing);
    std::vector<std::pair<long long, Text>> named;
    for (const auto &[key, spellings] : spelling)
        if (spellings.total() >= 2)
            named.emplace_back(-spellings.total(), key);
    std::sort(named.begin(), named.end());
    std::vector<Text> known;
    for (const auto &[count, key] : named)
        known.push_back(most_common(spelling.at(key)).first);
    return join(known, ", ", 4);
}

// The date after "taken ", as the facts of a picture give it.
Text date_taken(const Text &facts) {
    static const Characters lead = U"taken ";
    const Characters text = characters(facts);
    for (size_t at = text.find(lead); at != NONE; at = text.find(lead, at + 1)) {
        const Characters date = text.substr(at + lead.size(), 10);
        bool written = date.size() == 10;
        for (size_t index = 0; written && index < date.size(); ++index)
            written = index == 4 || index == 7 ? date[index] == '-' : is_digit(date[index]);
        if (written)
            return utf8(date);
    }
    return "";
}

// The camera after "camera: ", up to the next comma.
Text camera_of(const Text &facts) {
    static const Text lead = "camera: ";
    for (size_t at = facts.find(lead); at != NONE; at = facts.find(lead, at + 1)) {
        const size_t begin = at + lead.size(), end = std::min(facts.find(',', begin), facts.size());
        if (end > begin)
            return facts.substr(begin, end - begin);
    }
    return "";
}

// One line of facts about a series: how many files, their names' range, when and with what.
Text series_facts(const FileRows &members) {
    Text facts = "Series: " + std::to_string(members.size()) + " files named " + members.front()->name + " to " + members.back()->name;
    std::vector<Text> taken;
    Counter<Text> cameras;
    for (const FileRow row : members) {
        const Text date = date_taken(row->facts), camera = camera_of(row->facts);
        if (!date.empty())
            taken.push_back(date);
        if (!camera.empty())
            cameras.add(camera);
    }
    std::sort(taken.begin(), taken.end());
    if (taken.size() * 2 > members.size())
        facts += "\nTaken " + taken.front() + (taken.front() == taken.back() ? "" : " to " + taken.back());
    const auto [camera, count] = most_common(cameras);
    if (count * 2 > members.size())
        facts += "\nCamera: " + camera;
    return facts;
}

// The rows in name order, split so each listing of them stays within LISTING_CHARS.
std::vector<FileRows> discovery_chunks(FileRows rows) {
    sort_by(rows, [](FileRow row) { return casefold(row->name); });
    std::vector<FileRows> chunks;
    size_t size = 0;
    for (const FileRow row : rows) {
        const size_t line = length(row->name) + length(row->what) + 8;
        if (chunks.empty() || size + line > LISTING_CHARS) {
            chunks.emplace_back();
            size = 0;
        }
        chunks.back().push_back(row);
        size += line;
    }
    return chunks;
}

}  // namespace

Text label_key(const Text &text) {
    Characters key;
    for (const char32_t character : characters(casefold(compact(text))))
        if (is_word(character) && character != '_')
            key += character;
    return utf8(key);
}

Text folder_name(const Text &text) {
    const Text name = strip(squeezed(text), " .");
    return is_valid_filename(name) ? name : "";
}

std::vector<FileRows> series_of(const FileRows &rows) {
    // What the files of one series share: their folder, their type and their name with every
    // number left out (DSC_0412.JPG and DSC_0413.JPG; two clips named by date and time).
    Ordered<std::tuple<Text, Text, Text>, FileRows> groups;
    for (const FileRow row : rows) {
        const auto [stem, extension] = split_extension(row->name);
        Characters pattern;
        bool number = false;
        for (const char32_t character : characters(stem)) {
            const bool digit = is_digit(character);
            if (!digit)
                pattern += character;
            else if (!number)
                pattern += U'#';
            number = digit;
        }
        const Text shape = casefold(utf8(pattern));
        if (shape.find('#') != NONE)
            groups[{folder_part(row->rel_path), casefold(extension), shape}].push_back(row);
    }
    std::vector<FileRows> series;
    for (auto &[key, members] : groups) {
        if (members.size() < SERIES_MIN)
            continue;
        sort_by(members, [](FileRow row) { return casefold(row->name); });
        series.push_back(std::move(members));
    }
    return series;
}

Grouping::Grouping(Model &model, const Text &root, std::vector<ExistingFolder> folders, bool allow_new, Status progress)
    : model(model), progress(std::move(progress)), allow_new(allow_new), slots(model.slots()), root_key(label_key(name_of(root))) {
    sort_by(folders, [](const ExistingFolder &folder) { return casefold(folder.path); });
    for (ExistingFolder &folder : folders) {
        const Text path = folder.path;
        existing[path] = std::move(folder);
    }
    bound_existing();
    // An existing folder is named by its path, or by its own name when no other folder shares it.
    Counter<Text> leaves;
    for (const auto &[path, folder] : existing)
        leaves.add(label_key(name_part(path)));
    for (const auto &[path, folder] : existing)
        if (leaves.of(label_key(name_part(path))) == 1)
            existing_keys[label_key(name_part(path))] = path;
    for (const auto &[path, folder] : existing)
        existing_keys[label_key(path)] = path;
    // Root names a new folder cannot take: files, and folders that are not collections to file into.
    for (const Text &name : list_names(root))
        taken.insert(normcase(name));
    for (const auto &[path, folder] : existing)
        taken.erase(normcase(path));
    // A folder that holds one kind of media ("image", "video", "audio") with everything inside it,
    // at least two files and nothing else: Clips with its folders of clips, Screenshots, Music.
    std::map<Text, std::pair<size_t, Words>> held;  // folder -> how many files it holds, and their kinds
    for (const auto &[path, folder] : existing) {
        Words kinds;
        for (const Text &name : folder.names)
            kinds.insert(media_kind(name));
        for (Text above = path; !above.empty(); above = folder_part(above)) {
            held[above].first += folder.names.size();
            held[above].second.insert(kinds.begin(), kinds.end());
        }
    }
    for (const auto &[path, folder] : existing) {
        const auto &[files, kinds] = held[path];
        if (files >= 2 && kinds.size() == 1 && !kinds.begin()->empty())
            media[path] = *kinds.begin();
    }
}

// A model call that gave no usable answer.
void Grouping::failed(const Text &message, const ModelFailure &failure) {
    ++failed_calls;
    log(Level::Warning, LOG, message + ": " + failure.text());
}

// Every judgment lists the existing folders, so their lines must leave room for the rest: paths
// only when the full lines are too long, and only the shallowest folders when even the paths are.
// A folder that is not listed is not a destination.
void Grouping::bound_existing() {
    const auto size = [&] {
        size_t total = 0;
        for (const auto &[path, folder] : existing)
            total += length(existing_line(path)) + 1;
        return total;
    };
    if (size() <= EXISTING_CHARS)
        return;
    brief = true;
    if (size() <= EXISTING_CHARS)
        return;
    std::vector<Text> paths;
    for (const auto &[path, folder] : existing)
        paths.push_back(path);
    sort_by(paths, [](const Text &path) { return std::pair(std::count(path.begin(), path.end(), '/'), casefold(path)); });
    size_t kept = 0, used = 0;
    while (kept < paths.size() && (used += length(paths[kept]) + 3) <= EXISTING_CHARS)
        ++kept;
    log(Level::Warning, LOG, "Existing folders offered as destinations: " + std::to_string(kept) + " of " + std::to_string(paths.size()));
    for (size_t index = kept; index < paths.size(); ++index)
        existing.erase(paths[index]);
}

Text Grouping::folder_of(FileRow row) const {
    const Placement *placement = placed.find(row->id);
    return placement ? placement->folder : "";
}

// The rows without a folder so far. readable_only: not those known only by their name.
FileRows Grouping::unplaced(const FileRows &rows, bool readable_only) const {
    FileRows left;
    for (const FileRow row : rows)
        if (!is_placed(row) && !(readable_only && row->basis == "filename"))
            left.push_back(row);
    return left;
}

// The new folder planned under a key: the one already planned there, or else this one.
const Text &Grouping::new_folder(const Text &key, const Text &path) {
    return new_folders.emplace(key, path).first->second;
}

// Whether a named thing got this folder.
bool Grouping::for_a_thing(const Text &folder) const {
    return std::any_of(things.begin(), things.end(), [&](const auto &thing) { return thing.second == folder; });
}

// The one kind of media that an existing folder holds; "" for every other folder.
Text Grouping::only_media(const Text &path) const {
    const auto known = media.find(path);
    return known == media.end() ? "" : known->second;
}

const Ordered<int, Placement> &Grouping::place(const std::vector<DescribedFile> &files) {
    FileRows rows;
    for (const DescribedFile &file : files)
        if (!file.what.empty())
            rows.push_back(&file);
    if (rows.empty() || (!allow_new && existing.empty()))
        return placed;
    if (progress)
        progress("Grouping related files…");
    existing_first(rows);
    claim_kinds(unplaced(rows));
    const std::vector<Label> named = labels(unplaced(rows), true);
    Verdicts verdicts = judge(&Model::judge_named, "Labels (id. label - files; examples):", named, true);
    verdicts = unify(named, confirm_cross(named, std::move(verdicts)), "thing", &Model::same_thing);
    assign(named, verdicts, "thing", "It belongs to ");
    join_named(rows);
    keep_series(rows);
    discover(unplaced(rows, true));
    const std::vector<Label> kinds = labels(unplaced(rows), false);
    verdicts = judge(&Model::judge_category, "Categories (id. category - files; examples):", kinds, false);
    verdicts = unify(kinds, std::move(verdicts), "useful", &Model::check_join);
    assign(kinds, verdicts, "useful", "Same kind of file: ");
    merge_folders(rows);
    place_leftovers(rows);
    // With most files filed, the few that are left are looked at together once more: a shared
    // purpose is easier to see among ten files than among a hundred.
    discover(unplaced(rows, true));
    name_mixed(rows);
    if (allow_new) {
        into_subfolders(rows);
        beside_siblings(rows);
        batch_parents(rows);
    }
    return placed;
}

// The most common spelling and the member rows of every distinct label, in alphabetical order.
// named: a file's label is its first named thing; otherwise it is its category.
std::vector<Grouping::Label> Grouping::labels(const FileRows &rows, bool named) {
    const auto label_of = [&](FileRow row) { return !named ? row->category : row->things.empty() ? "" : row->things[0]; };
    Ordered<Text, FileRows> groups;
    for (const FileRow row : rows) {
        const Text key = label_key(label_of(row));
        if (!key.empty())
            groups[key].push_back(row);
    }
    std::vector<Label> labels;
    for (auto &[key, members] : groups) {
        Counter<Text> spellings;
        for (const FileRow row : members)
            spellings.add(label_of(row));
        labels.push_back({most_common(spellings).first, std::move(members)});
    }
    sort_by(labels, [](const Label &label) { return casefold(label.text); });
    return labels;
}

Text Grouping::label_text(const Label &label) {
    return "\"" + label.text + "\" (" + files_counted(label.members.size()) + "), for example:\n" + file_lines(label.members, 2, "  - ");
}

Text Grouping::existing_line(const Text &path) const {
    if (brief)
        return "- " + path;
    const ExistingFolder &folder = *existing.find(path);
    const Text about = folder.about.empty() ? "" : ": " + folder.about;
    if (!folder.names.empty())
        return "- " + path + " (" + std::to_string(folder.names.size()) + " files; e.g. " + join(folder.names, ", ", 3) + ")" + about;
    // The survey's note on a folder that only keeps subfolders describes what is in them
    // (Photos: "photos of a trip to Japan"); its subfolders say what it is for.
    const std::vector<Text> inside = inner(path);
    return inside.empty() ? "- " + path + " (no files of its own)" + about
                          : "- " + path + " (no files of its own; subfolders: " + join(inside, ", ", 6) + ")";
}

// The names of the existing folders directly inside an existing folder, in the order of their
// names without case, which is the order `existing` keeps them in.
std::vector<Text> Grouping::inner(const Text &path) const {
    std::vector<Text> names;
    for (const auto &[folder, facts] : existing)
        if (folder_part(folder) == path)
            names.push_back(name_part(folder));
    return names;
}

// The label lines split so each listing stays within LISTING_CHARS. describe: the first example
// carries what the file is. A named thing is judged by it; a kind of file is judged by the file
// names, which a description of one file would only blur.
std::vector<Grouping::Chunk> Grouping::chunks(const Text &heading, const std::vector<Label> &labels, bool describe) const {
    Text lead = existing.empty() ? "Existing folders: none" : "Existing folders:";
    for (const auto &[path, folder] : existing)
        lead += "\n" + existing_line(path);
    lead += "\n" + heading;
    const size_t base = length(lead);
    std::vector<Chunk> chunks;
    size_t size = base;
    for (size_t index = 0; index < labels.size(); ++index) {
        const FileRows &members = labels[index].members;
        Text entry = labels[index].text + " - " + files_counted(members.size()) + "; e.g. ";
        for (size_t example = 0; example < std::min<size_t>(3, members.size()); ++example) {
            entry += (example ? "; " : "") + members[example]->name;
            if (describe && example == 0)
                entry += " (" + first(members[example]->what, EXAMPLE_WHAT) + ")";
        }
        const size_t line = length(entry) + 6;
        if (chunks.empty() || size + line > LISTING_CHARS) {
            chunks.push_back({lead, {}});
            size = base;
        }
        Chunk &chunk = chunks.back();
        chunk.labels.push_back(index);
        chunk.listing += "\n" + std::to_string(chunk.labels.size()) + ". " + entry;
        size += line;
    }
    return chunks;
}

// One verdict per label, or none. A label of a single file is judged only when a word of it occurs
// in another label or an existing folder (or the reverse): alone it makes no folder, and with
// nothing in common it is not another form of anything listed.
Grouping::Verdicts Grouping::judge(Judgment judgment, const Text &heading, const std::vector<Label> &labels, bool describe) {
    std::vector<Text> keys;
    std::vector<Words> words;
    const auto listed = [&](const Text &name) {
        keys.push_back(label_key(name));
        words.push_back(words_of(name));
    };
    for (const Label &label : labels)
        listed(label.text);
    for (const auto &[path, folder] : existing)
        listed(path);
    const auto occurs = [&](size_t one, size_t other) {
        return std::any_of(words[one].begin(), words[one].end(), [&](const Text &word) { return keys[other].find(word) != NONE; });
    };
    const auto related = [&](size_t index) {
        for (size_t other = 0; other < keys.size(); ++other)
            if (other != index && (occurs(index, other) || occurs(other, index)))
                return true;
        return false;
    };
    Verdicts verdicts(labels.size());
    for (const Chunk &chunk : chunks(heading, labels, describe)) {
        std::vector<size_t> positions(chunk.labels.size());
        std::iota(positions.begin(), positions.end(), 0);
        const Verdicts judged = in_parallel(positions, slots, [&](size_t position) -> std::optional<Verdict> {
            const Label &label = labels[chunk.labels[position]];
            if (label.members.size() < 2 && !related(chunk.labels[position]))
                return std::nullopt;
            try {
                return (model.*judgment)(chunk.listing, static_cast<int>(position) + 1, label.text);
            } catch (const ModelFailure &failure) {
                failed("Label judgment failed; its files go to the next step: " + label.text, failure);
                return std::nullopt;
            }
        });
        for (const size_t position : positions)
            verdicts[chunk.labels[position]] = judged[position];
    }
    return verdicts;
}

// Verdicts whose folder is shared by every label judged the same: two names of one thing
// (same: same_thing) or two words for one kind of file (same: check_join).
Grouping::Verdicts Grouping::unify(const std::vector<Label> &labels, Verdicts verdicts, const Text &wanted, Same same) {
    std::vector<size_t> found;
    std::vector<Text> keys(labels.size());
    std::vector<Words> words(labels.size());
    Counter<Text> spread;
    for (size_t index = 0; index < labels.size(); ++index) {
        if (!verdicts[index] || verdicts[index]->kind != wanted || label_key(verdicts[index]->folder).empty())
            continue;
        found.push_back(index);
        keys[index] = label_key(verdicts[index]->folder);
        words[index] = words_of(labels[index].text + " " + verdicts[index]->folder);
        for (const Text &word : words[index])
            spread.add(word);
    }
    using Pair = std::pair<size_t, size_t>;
    std::vector<Pair> pairs;
    for (const size_t one : found)
        for (const size_t other : found)
            if (one < other && keys[one] != keys[other] && share_a_telling_word(words[one], words[other], spread))
                pairs.emplace_back(one, other);
    const std::vector<std::optional<bool>> answers = in_parallel(pairs, slots, [&](const Pair &pair) -> std::optional<bool> {
        const Label &one = labels[pair.first], &other = labels[pair.second];
        try {
            return (model.*same)(label_text(one), label_text(other));
        } catch (const ModelFailure &failure) {
            failed("Label comparison failed: " + one.text + " / " + other.text, failure);
            return std::nullopt;
        }
    });
    std::vector<Pair> alike;
    std::set<Pair> apart;
    for (size_t index = 0; index < pairs.size(); ++index) {
        if (!answers[index])
            continue;
        if (*answers[index]) {
            alike.push_back(pairs[index]);
        } else {
            apart.insert(pairs[index]);
            different.insert(in_order(keys[pairs[index].first], keys[pairs[index].second]));
        }
    }
    // Every label starts as a group of its own; two groups join when a label of each is the same.
    std::vector<std::shared_ptr<std::set<size_t>>> group(labels.size());
    for (const size_t index : found)
        group[index] = std::make_shared<std::set<size_t>>(std::set<size_t>{index});
    for (const auto &[one, other] : alike) {
        const std::shared_ptr<std::set<size_t>> joined = group[one], joining = group[other];
        if (joined == joining)
            continue;
        // A pair judged different across the two groups vetoes joining them.
        bool vetoed = false;
        for (const size_t left : *joined)
            for (const size_t right : *joining)
                vetoed |= apart.count({std::min(left, right), std::max(left, right)}) > 0;
        if (vetoed)
            continue;
        joined->insert(joining->begin(), joining->end());
        for (const size_t index : *joining)
            group[index] = joined;
    }
    for (const size_t index : found) {
        const std::set<size_t> &members = *group[index];
        if (members.size() < 2 || *members.begin() != index)
            continue;
        // The folder answer most files share; the shortest form when tied.
        Counter<Text> weight;
        std::vector<Text> names;
        for (const size_t member : members) {
            weight.add(verdicts[member]->folder, static_cast<long long>(labels[member].members.size()));
            names.push_back(labels[member].text);
        }
        const Text folder = std::min_element(weight.begin(), weight.end(), [](const auto &one, const auto &other) {
            return std::tuple(-one.second, length(one.first), one.first) < std::tuple(-other.second, length(other.first), other.first);
        })->first;
        std::sort(names.begin(), names.end());
        log(Level::Info, LOG, "Same thing: " + join(names, ", ") + " -> " + folder);
        for (const size_t member : members)
            verdicts[member]->folder = folder;
    }
    return verdicts;
}

// A label the judge filed under another label's folder (not a short form of its own words) claims
// to be that thing; an isolated same-thing check must confirm the claim.
Grouping::Verdicts Grouping::confirm_cross(const std::vector<Label> &labels, Verdicts verdicts) {
    std::map<Text, std::vector<size_t>> owners;  // folder key -> labels whose answer names their own words
    std::vector<size_t> cross;
    for (size_t index = 0; index < labels.size(); ++index) {
        if (!verdicts[index] || verdicts[index]->kind != "thing")
            continue;
        const Text &folder = verdicts[index]->folder;
        const Text key = label_key(folder);
        if (key.empty())
            continue;
        // Its own words in any order, or its own letters with other spacing ("CMPSC497_x" -> "CMPSC 497").
        if (all_in(words_of(folder, 1), words_of(labels[index].text, 1)) || label_key(labels[index].text).find(key) != NONE)
            owners[key].push_back(index);
        else
            cross.push_back(index);
    }
    using Check = std::pair<size_t, size_t>;  // a label, and the owner of the folder it was filed under
    std::vector<Check> checks;
    for (const size_t index : cross) {
        const auto owning = owners.find(label_key(verdicts[index]->folder));
        if (owning != owners.end())
            checks.emplace_back(index, *std::max_element(owning->second.begin(), owning->second.end(), [&](size_t one, size_t other) {
                return labels[one].members.size() < labels[other].members.size();
            }));
    }
    const std::vector<bool> same = in_parallel(checks, slots, [&](const Check &claim) {
        try {
            return model.same_thing(label_text(labels[claim.first]), label_text(labels[claim.second]));
        } catch (const ModelFailure &failure) {
            failed("Label check failed: " + labels[claim.first].text, failure);
            return false;
        }
    });
    for (size_t index = 0; index < checks.size(); ++index) {
        if (same[index])
            continue;
        Verdict &verdict = *verdicts[checks[index].first];
        log(Level::Info, LOG, "Label not confirmed as " + verdict.folder + ": " + labels[checks[index].first].text);
        verdict = {"none", ""};
    }
    return verdicts;
}

// The files of every label judged to make a folder go to it. reason: why, before the label.
void Grouping::assign(const std::vector<Label> &labels, const Verdicts &verdicts, const Text &wanted, const Text &reason) {
    struct Group {
        Reasoned members;
        Counter<Text> spelling;    // how many files each spelling of the folder got
        std::vector<Text> labels;
    };
    Ordered<Text, Group> groups;  // by existing folder, or by the key of a new one
    for (size_t index = 0; index < labels.size(); ++index) {
        if (!verdicts[index] || verdicts[index]->kind != wanted)
            continue;
        const Text path = resolve(verdicts[index]->folder);
        if (path.empty())
            continue;
        Group &group = groups[existing.count(path) ? path : label_key(path)];
        group.spelling.add(path, static_cast<long long>(labels[index].members.size()));
        group.labels.push_back(labels[index].text);
        for (const FileRow row : labels[index].members)
            group.members.emplace_back(row, reason + labels[index].text);
    }
    for (const auto &[key, group] : groups) {
        const Text path = most_common(group.spelling).first;
        if (existing.count(path)) {
            confirm(path, group.members);
        } else if (group.members.size() >= 2 || new_folders.count(key)) {
            if (!new_folders.count(key) && wanted != "thing")
                categories.insert(path);
            const Text &folder = new_folder(key, path);
            for (const auto &[row, why] : group.members)
                placed[row->id] = {folder, why};
        } else {
            continue;
        }
        if (wanted == "thing") {
            const auto planned = new_folders.find(key);
            const Text folder = planned == new_folders.end() ? path : planned->second;
            for (const Text &label : group.labels)
                things[label_key(label)] = folder;
            things[label_key(name_part(folder))] = folder;
        }
    }
}

// The existing folder or planned folder an answer refers to, a new folder name when new folders
// may be made, or nothing.
Text Grouping::resolve(const Text &answer, bool may_be_new) const {
    const Text key = label_key(answer);
    if (key.empty() || key == root_key)
        return "";  // empty, or the selected folder itself: the files are already there
    if (const auto known = existing_keys.find(key); known != existing_keys.end())
        return known->second;
    if (const auto planned = new_folders.find(key); planned != new_folders.end())
        return planned->second;
    const Text name = folder_name(answer);
    return may_be_new && allow_new && !taken.count(normcase(name)) ? name : "";
}

// Where folders are already kept, each loose file is first offered to them with all of them in
// view, and an isolated check confirms the pick. A file's own subject can otherwise pull it past
// the folder a person keeps for exactly that kind of file (a class's grade export goes to the
// class, not to the folder of grade exports).
void Grouping::existing_first(const FileRows &rows) {
    if (existing.empty())
        return;
    Text listing = "Folders:", paths = "Folders:";
    for (const auto &[path, folder] : existing) {
        listing += "\n" + existing_line(path);
        paths += "\n- " + path;
    }
    if (length(listing) > LISTING_CHARS)
        listing = paths;
    const std::vector<Text> homes = in_parallel(rows, slots, [&](FileRow row) -> Text {
        Text path;
        try {
            path = resolve(model.place_file(listing, file_text(row)), false);
        } catch (const ModelFailure &failure) {
            failed("Placement proposal failed: " + row->rel_path, failure);
            return "";
        }
        return existing.count(path) && check(path, {}, row) ? narrow(path, row) : "";
    });
    size_t joined = 0;
    for (size_t index = 0; index < rows.size(); ++index) {
        if (homes[index].empty())
            continue;
        placed[rows[index]->id] = {homes[index], "Fits the folder " + homes[index]};
        ++joined;
    }
    log(Level::Info, LOG, "Existing folders first: " + std::to_string(joined) + " of " + std::to_string(rows.size()) + " files joined one");
}

// Existing folders that hold one kind of media take the loose files whose own category is what
// the folder is named for, each confirmed on its own: a game's screenshot goes to Screenshots,
// where screenshots are kept, before its game's name can pull it elsewhere.
void Grouping::claim_kinds(const FileRows &rows) {
    struct Home {
        Text path, kind;
        Words name;
    };
    std::vector<Home> homes;
    for (const auto &[path, kind] : media)
        homes.push_back({path, kind, kind_words(name_part(path))});
    Reasoned offers;  // files, each with the one folder it is offered
    for (const FileRow row : rows) {
        const Text kind = media_kind(row->name);
        const Words words = kind_words(row->category);
        std::vector<Text> found;
        for (const Home &home : homes)
            if (home.kind == kind && !home.name.empty() && all_in(home.name, words))
                found.push_back(home.path);
        if (found.size() == 1)
            offers.emplace_back(row, found[0]);
    }
    const std::vector<bool> fits = in_parallel(offers, slots, [&](const std::pair<FileRow, Text> &offer) {
        return check(offer.second, {}, offer.first);
    });
    size_t joined = 0;
    for (size_t index = 0; index < offers.size(); ++index) {
        const auto &[row, path] = offers[index];
        if (!fits[index])
            continue;
        placed[row->id] = {narrow(path, row), "Same kind of file as the folder " + path};
        ++joined;
    }
    if (!offers.empty())
        log(Level::Info, LOG, "Kind folders: " + std::to_string(joined) + " of " + std::to_string(offers.size()) + " offered files joined");
}

// A file's first named thing may be its own (an invoice's vendor) while a later one is the thing
// other files are filed under. Each folder for a named thing is known by the labels filed under it
// and by every thing at least two of its files name. A file that names the things of exactly one
// folder joins it when an isolated check confirms it; a file that names several folders' things
// (a timesheet listing two jobs) is about none of them.
void Grouping::join_named(const FileRows &rows) {
    const Planned planned = planned_folders(rows);
    std::map<Text, std::set<Text>> folders;  // thing key -> folders known by it
    for (const auto &[key, path] : things)
        folders[key].insert(path);
    for (const auto &[path, members] : planned) {
        if (!for_a_thing(path))
            continue;
        Counter<Text> naming;  // thing key -> how many of the folder's files name it
        for (const FileRow row : members) {
            std::set<Text> keys;
            for (const Text &thing : row->things)
                keys.insert(label_key(thing));
            for (const Text &key : keys)
                naming.add(key);
        }
        for (const auto &[key, count] : naming)
            if (count >= 2)
                folders[key].insert(path);
    }
    struct Candidate {
        FileRow row;
        Text thing, path;
    };
    std::vector<Candidate> candidates;
    for (const FileRow row : rows) {
        std::vector<Text> named;
        std::set<Text> found;
        for (size_t position = 0; position < row->things.size(); ++position) {
            const Text key = label_key(row->things[position]);
            const auto known = folders.find(key);
            // The first thing was the file's own label: where that led was decided in step 1.
            if (known == folders.end() || (position == 0 && things.count(key)))
                continue;
            named.push_back(row->things[position]);
            found.insert(known->second.begin(), known->second.end());
        }
        if (!is_placed(row) && found.size() == 1)
            candidates.push_back({row, named[0], *found.begin()});
    }
    const std::vector<bool> confirmed = in_parallel(candidates, slots, [&](const Candidate &candidate) {
        const bool strict = existing.count(candidate.path) || candidate.row->basis == "filename";
        return check(candidate.path, members_of(planned, candidate.path), candidate.row, strict);
    });
    for (size_t index = 0; index < candidates.size(); ++index) {
        const auto &[row, thing, path] = candidates[index];
        if (confirmed[index])
            placed[row->id] = {narrow(path, row), "It belongs to " + thing};
    }
}

// Keeps each numbered series together. A camera's pictures or a recorder's clips are one batch
// whatever each of them shows, so they are not spread over folders by subject: the members without
// a folder join the one most of the series has, or get one for the series.
void Grouping::keep_series(const FileRows &rows) {
    const std::vector<FileRows> batches = series_of(rows);
    // A new folder made only of series members, with less than most of every series it draws
    // from, splits batches by what single pictures show (the sunflowers of two cameras): its
    // files count as not filed, and each returns to its own batch below.
    std::map<int, size_t> batch_of;
    for (size_t index = 0; index < batches.size(); ++index)
        for (const FileRow row : batches[index])
            batch_of[row->id] = index;
    Ordered<Text, std::vector<int>> holds;
    for (const auto &[id, placement] : placed)
        holds[placement.folder].push_back(id);
    for (const auto &[folder, ids] : holds) {
        std::map<size_t, size_t> share;  // batch -> how many of the folder's files are its members
        for (const int id : ids)
            if (const auto batch = batch_of.find(id); batch != batch_of.end())
                ++share[batch->second];
        size_t members = 0;
        bool most_of_one = false;
        for (const auto &[batch, count] : share) {
            members += count;
            most_of_one |= count * 2 > batches[batch].size();
        }
        if (existing.count(folder) || members < ids.size() || most_of_one)
            continue;
        for (const int id : ids)
            placed.erase(id);
        forget(new_folders, folder);
        forget(things, folder);
        log(Level::Info, LOG, "Series kept whole: " + std::to_string(ids.size()) + " files are not split off into " + folder);
    }
    for (const FileRows &members : batches) {
        const FileRows rest = unplaced(members);
        if (rest.empty())
            continue;
        const Text counts = " (" + std::to_string(rest.size()) + " of " + std::to_string(members.size()) + " files) -> ";
        Counter<Text> homes;
        for (const FileRow row : members)
            if (is_placed(row))
                homes.add(folder_of(row));
        const auto [home, count] = most_common(homes);
        if (count * 2 > members.size()) {
            const Text why = "Part of the same series as the " + std::to_string(count) + " files in " + home;
            if (existing.count(home)) {
                confirm(home, each_for(rest, why));
            } else {
                for (const FileRow row : rest)
                    placed[row->id] = {home, why};
            }
            log(Level::Info, LOG, "Series joined: " + members.front()->name + counts + home);
            continue;
        }
        if (rest.size() < SERIES_MIN || !allow_new)
            continue;
        FileRows shown;
        for (size_t index = 0; index < rest.size() && shown.size() < SERIES_SHOWN; index += std::max<size_t>(1, rest.size() / SERIES_SHOWN))
            shown.push_back(rest[index]);
        Text name;
        try {
            name = model.name_series(series_facts(members) + "\nSome of them:\n" + file_lines(shown, SERIES_SHOWN, "- "));
        } catch (const ModelFailure &failure) {
            failed("Series naming failed: " + members.front()->name, failure);
            continue;
        }
        const Text path = resolve(spaced(name));
        if (path.empty())
            continue;
        const Text why = "One series of " + std::to_string(members.size()) + " files: " + name;
        if (existing.count(path)) {
            confirm(path, each_for(rest, why));
        } else {
            const Text key = label_key(path);
            if (!new_folders.count(key))
                series_folders.insert(path);
            const Text &folder = new_folder(key, path);
            for (const FileRow row : rest)
                placed[row->id] = {folder, why};
        }
        log(Level::Info, LOG, "Series folder: " + members.front()->name + counts + path);
    }
}

// New folders for readable files that serve one purpose but share no named thing.
void Grouping::discover(const FileRows &rows) {
    if (rows.size() < 2 || !allow_new)
        return;
    for (const FileRows &chunk : discovery_chunks(rows)) {
        Text listing = "Files:";
        for (size_t index = 0; index < chunk.size(); ++index)
            listing += "\n" + std::to_string(index + 1) + ". " + chunk[index]->name + ": " + chunk[index]->what;
        std::vector<ProposedGroup> groups;
        try {
            groups = model.discover_groups(listing, static_cast<int>(chunk.size()));
        } catch (const ModelFailure &failure) {
            failed("Purpose grouping failed for " + std::to_string(chunk.size()) + " files", failure);
            continue;
        }
        for (const ProposedGroup &group : groups) {
            FileRows members;
            for (const int number : group.members)
                if (number >= 1 && static_cast<size_t>(number) <= chunk.size() && !is_placed(chunk[number - 1]))
                    members.push_back(chunk[number - 1]);
            const Text path = resolve(spaced(group.folder));
            if (members.size() < 2 || path.empty())
                continue;
            if (existing.count(path)) {
                confirm(path, each_for(members, "Same purpose as the folder"));
                continue;
            }
            // Each member must fit the set formed by the others, judged on its own. With two or
            // more other files to compare against, the proposed name is left out: it is the
            // claim being checked, and a broad name ("household bills") would make any file
            // look like it fits. A pair keeps it; one other file alone does not show a purpose.
            const Text shown = members.size() == 2 ? path : "";
            const FileRows kept = fitting(members, in_parallel(members, slots, [&](FileRow row) {
                return check(shown, without(members, row), row);
            }));
            const Text key = label_key(path);
            if (kept.size() < 2 && (kept.empty() || !new_folders.count(key)))
                continue;
            const Text &folder = new_folder(key, path);
            log(Level::Info, LOG, "Purpose folder: " + path + " (" + std::to_string(kept.size()) + " of " + std::to_string(members.size())
                                      + " files)");
            for (const FileRow row : kept)
                placed[row->id] = {folder, "Same purpose: " + group.folder};
        }
    }
}

// A folder as a judgment sees it. kinds: also say which kinds of file a planned folder holds, for
// the judgments about where the folder itself goes; a check of one file against a planned folder
// is not told, so a resume is not kept from two cover letters by its type.
Text Grouping::folder_text(const Text &path, const FileRows &members, bool kinds) const {
    if (const ExistingFolder *folder = existing.find(path)) {
        const std::vector<Text> inside = inner(path);
        if (folder->names.empty() && !inside.empty())
            return "Existing folder \"" + path + "\" (no files of its own; it keeps the subfolders: " + join(inside, ", ", 8) + ")";
        Text text = "Existing folder \"" + path + "\" (" + std::to_string(folder->names.size()) + " files)";
        if (!folder->about.empty())
            text += "\nAbout: " + folder->about;
        // What kinds of file it holds: three names cannot show that a folder is all videos.
        if (!folder->names.empty())
            text += "\nIts files: " + file_kinds(folder->names) + "\nFor example: " + join(folder->names, ", ", 3);
        return text;
    }
    Text text = (path.empty() ? "A folder not named yet" : "Folder \"" + path + "\"") + " (" + files_counted(members.size());
    text += (kinds ? ": " + file_kinds(names_of(members)) : "") + ")";
    // A set proposed for a shared purpose has no name yet and shares no named thing: a name two
    // of its files happen to share (one employer among several applications) would mislead.
    const Text known = path.empty() ? "" : known_by(members);
    if (!known.empty())
        text += "\nNames in its files: " + known;
    // What most of its files are, in their own category words: three examples cannot show it.
    Counter<Text> kinds_of_file;
    for (const FileRow row : members)
        kinds_of_file.add(row->category);
    const auto [kind, count] = most_common(kinds_of_file);
    if (!kind.empty() && count * 2 > members.size() && count > 1)
        text += "\nMost of its files are: " + kind;
    return text + "\nFor example:\n" + file_lines(members, 3, "  - ");
}

// Whether the file belongs in the folder, which so far holds these members.
bool Grouping::check(const Text &path, const FileRows &members, FileRow row, bool strict) {
    // A fact, not a judgment: a folder of videos is not where a picture or a document goes,
    // whatever they are about (a game's screenshot does not join that game's clips).
    // A new folder planned inside an existing one follows what that one holds.
    const Text kind = only_media(existing.count(path) ? path : folder_part(path));
    if (!kind.empty() && media_kind(row->name) != kind)
        return false;
    try {
        return model.check_fit(folder_text(path, members), file_text(row), strict);
    } catch (const ModelFailure &failure) {
        failed("Folder check failed; the file stays: " + row->rel_path, failure);
        return false;
    }
}

// Moves the files into an existing folder where an isolated check confirms each; returns the rest.
Grouping::Reasoned Grouping::confirm(const Text &path, const Reasoned &members) {
    const std::vector<bool> fits = in_parallel(members, slots, [&](const std::pair<FileRow, Text> &member) { return check(path, {}, member.first); });
    Reasoned rest;
    for (size_t index = 0; index < members.size(); ++index) {
        const auto &[row, why] = members[index];
        if (fits[index])
            placed[row->id] = {narrow(path, row), why};
        else
            rest.push_back(members[index]);
    }
    return rest;
}

// The existing folder inside `path` that the file belongs in, when there is one: a 2025 tax form
// goes to Taxes/2025, not next to it in Taxes. The model picks among the subfolders with all of
// them in view, so a file is not put in the first one that seems close (a genetics worksheet in
// the cells unit), and an isolated check confirms the pick.
Text Grouping::narrow(const Text &path, FileRow row) {
    std::vector<Text> inside;
    for (const auto &[folder, facts] : existing)
        if (folder_part(folder) == path)
            inside.push_back(folder);
    if (inside.empty() || !existing.count(path))
        return path;
    Text choice = inside[0];
    if (inside.size() > 1) {
        Text listing = "Folders:";
        for (const Text &folder : inside)
            listing += "\n" + existing_line(folder);
        try {
            choice = resolve(model.place_file(listing, file_text(row)), false);
        } catch (const ModelFailure &failure) {
            failed("Subfolder choice failed; the file goes to " + path + ": " + row->rel_path, failure);
            return path;
        }
    }
    const bool offered = std::find(inside.begin(), inside.end(), choice) != inside.end();
    return offered && check(choice, {}, row) ? narrow(choice, row) : path;
}

Grouping::Planned Grouping::planned_folders(const FileRows &rows) const {
    Planned planned;
    for (const FileRow row : rows)
        if (is_placed(row) && !existing.count(folder_of(row)))
            planned[folder_of(row)].push_back(row);
    return planned;
}

// Every existing and planned folder with examples; names alone when that is too long.
Text Grouping::folder_listing(const Planned &planned) const {
    std::vector<Text> folders;
    for (const auto &[path, folder] : existing)
        folders.push_back(path);
    for (const auto &[path, members] : planned)
        folders.push_back(path);
    sort_by(folders, [](const Text &path) { return std::pair(casefold(path), path); });
    Text listing = "Folders:", paths = "Folders:";
    for (const Text &path : folders) {
        paths += "\n- " + path;
        const FileRows *members = planned.find(path);
        if (!members) {
            listing += "\n" + existing_line(path);
            continue;
        }
        listing += "\n- " + path + " (" + std::to_string(members->size()) + " files): ";
        for (size_t index = 0; index < std::min<size_t>(2, members->size()); ++index)
            listing += (index ? "; " : "") + (*members)[index]->name + " (" + first((*members)[index]->what, 60) + ")";
        const Text known = known_by(*members);
        if (!known.empty())
            listing += "; names in its files: " + known;
    }
    return length(listing) > LISTING_CHARS ? paths : listing;
}

void Grouping::merge_folders(const FileRows &rows) {
    Planned planned = planned_folders(rows);
    if (existing.size() + planned.size() < 2 || planned.empty())
        return;
    const Text listing = folder_listing(planned);
    std::vector<Text> names;
    for (const auto &[name, members] : planned)
        names.push_back(name);
    sort_by(names, casefold);
    const std::vector<Text> proposed = in_parallel(names, slots, [&](const Text &name) -> Text {
        Text target;
        try {
            target = resolve(model.propose_merge(listing, name), false);
        } catch (const ModelFailure &failure) {
            failed("Folder merge proposal failed: " + name, failure);
            return "";
        }
        return target != name && (existing.count(target) || planned.count(target)) ? target : "";
    });
    std::map<Text, Text> targets;
    for (size_t index = 0; index < names.size(); ++index)
        targets[names[index]] = proposed[index];
    const auto size_of = [&](const Text &folder) { return planned.find(folder)->size(); };
    // The smaller of two planned folders is the one that would join the other.
    const auto joining = [&](const Text &one, const Text &other) {
        return std::pair(size_of(one), one) < std::pair(size_of(other), other) ? std::pair(one, other) : std::pair(other, one);
    };
    // The model proposes a target for each planned folder with every folder in view. Two
    // planned folders are a candidate pair only when each names the other (Photos, Images): a
    // one-sided proposal is the model's habit of always picking something. Existing folders
    // cannot propose, so a proposal to join one is enough; its files are confirmed one by one
    // (Specifications next to Specs, Kyoto next to Photos/Japan 2025).
    using Pair = std::pair<Text, Text>;  // a planned folder, and the folder it would join
    std::set<Pair> pairs;
    for (const auto &[name, target] : targets) {
        if (existing.count(target))
            pairs.insert({name, target});
        else if (!target.empty() && targets.at(target) == name)
            pairs.insert(joining(name, target));
    }
    // Two planned folders whose names share a word may also be one thing under two names
    // (Chelan Lake, Lake Chelan Trip): a candidate pair unless their labels were already
    // compared and found different. Every pair gets one isolated check below.
    std::map<Text, Words> words;
    Counter<Text> spread;
    for (const Text &name : names) {
        words[name] = words_of(name);
        for (const Text &word : words[name])
            spread.add(word);
    }
    for (const Text &one : names)
        for (const Text &other : names)
            if (one < other && share_a_telling_word(words[one], words[other], spread) && !different.count(in_order(label_key(one), label_key(other))))
                pairs.insert(joining(one, other));
    const std::vector<Pair> candidates(pairs.begin(), pairs.end());
    const std::vector<bool> joins = in_parallel(candidates, slots, [&](const Pair &pair) {
        // Merging unifies duplicates; it never lets one folder absorb another. Two category
        // folders must hold the same kind of file, two folders for things must name the same
        // thing, and folders of different kinds stay apart.
        const auto &[source, target] = pair;
        if (existing.count(target))
            return true;  // its files are confirmed one by one below
        if (series_folders.count(source) || series_folders.count(target))
            return false;  // one device's batch stays its own folder (see batch_parents)
        if (categories.count(source) != categories.count(target))
            return false;
        const Text one = folder_text(source, members_of(planned, source)), other = folder_text(target, members_of(planned, target));
        try {
            return for_a_thing(source) ? model.same_thing(one, other) : model.check_join(one, other);
        } catch (const ModelFailure &failure) {
            failed("Folder merge check failed: " + source + " -> " + target, failure);
            return false;
        }
    });
    std::vector<Pair> accepted;
    for (size_t index = 0; index < candidates.size(); ++index)
        if (joins[index])
            accepted.push_back(candidates[index]);
    sort_by(accepted, [&](const Pair &pair) { return size_of(pair.first); });
    std::set<Text> moved;
    for (const Pair &pair : accepted) {
        const Text &source = pair.first;
        Text target = pair.second;
        if (moved.count(source) || moved.count(target) || !planned.count(source))
            continue;
        Reasoned members, rest;
        for (const FileRow row : *planned.find(source)) {
            members.emplace_back(row, placed.find(row->id)->reason);
            placed.erase(row->id);
        }
        planned.erase(source);
        if (existing.count(target)) {
            rest = confirm(target, members);
            // An existing folder that keeps its files in subfolders (School/PHYS 211) gets
            // this one as a new subfolder; otherwise the files join it directly.
            const bool keeps_subfolders = std::any_of(existing.begin(), existing.end(), [&](const auto &folder) {
                return starts_with(folder.first, target + "/");
            });
            if (keeps_subfolders && members.size() - rest.size() >= 2) {
                const Text inside = target + "/" + source;
                for (const auto &[row, why] : members)
                    if (folder_of(row) == target)
                        placed[row->id] = {inside, why};
                redirect(new_folders, source, inside);
                new_folders[label_key(inside)] = inside;
                target = inside;
            }
        } else {
            for (const auto &[row, why] : members)
                placed[row->id] = {target, why};
        }
        FileRows &joined = planned[target];
        for (const auto &[row, why] : members)
            if (folder_of(row) == target)
                joined.push_back(row);
        if (rest.size() >= 2) {
            FileRows &left = planned[source];
            for (const auto &[row, why] : rest) {
                placed[row->id] = {source, why};
                left.push_back(row);
            }
        } else {
            moved.insert(source);
            redirect(new_folders, source, target);
        }
        log(Level::Info, LOG, "Folder merge: " + source + " -> " + target + " (" + std::to_string(members.size() - rest.size()) + " of "
                                  + std::to_string(members.size()) + " files)");
    }
}

void Grouping::place_leftovers(const FileRows &rows) {
    const Planned planned = planned_folders(rows);
    const FileRows leftovers = unplaced(rows);
    if (leftovers.empty() || (planned.empty() && existing.empty()))
        return;
    const Text listing = folder_listing(planned);
    const auto words_for = [](const Text &category) {
        const Words words = words_of(category);
        return words.empty() ? Words{label_key(category)} : words;
    };
    // A planned folder most of whose files share one category is the home of that category,
    // and of its narrower forms: "Food photos" are Photos.
    std::vector<std::pair<Text, Words>> kinds;
    for (const auto &[path, members] : planned) {
        if (series_folders.count(path))
            continue;  // one batch from one device: not the home of every other file of that kind
        Counter<Text> kinds_of_file;
        for (const FileRow member : members)
            kinds_of_file.add(member->category);
        const auto [kind, count] = most_common(kinds_of_file);
        if (!label_key(kind).empty() && count * 2 > members.size())
            kinds.emplace_back(path, words_for(kind));
    }
    const std::vector<Text> homes = in_parallel(leftovers, slots, [&](FileRow row) -> Text {
        const Words own = words_for(row->category);
        std::vector<Text> found;
        for (const auto &[path, words] : kinds)
            if (all_in(words, own))
                found.push_back(path);
        // Its own category is the one most of that folder's files have: the same judgment
        // that put them there, so nothing more is asked.
        if (found.size() == 1)
            return found[0];
        Text path;
        try {
            path = resolve(model.place_file(listing, file_text(row)), false);
        } catch (const ModelFailure &failure) {
            failed("Placement proposal failed; the file stays: " + row->rel_path, failure);
            return "";
        }
        if (!existing.count(path) && !planned.count(path))
            return "";
        // Belonging "without naming it" needs contents to judge from; a file known only by its
        // name, or a move into an existing folder, gets the strict check.
        const bool strict = existing.count(path) || row->basis == "filename";
        return check(path, members_of(planned, path), row, strict) ? narrow(path, row) : "";
    });
    for (size_t index = 0; index < leftovers.size(); ++index)
        if (!homes[index].empty())
            placed[leftovers[index]->id] = {homes[index], "Fits the folder " + homes[index]};
}

// A folder named after one kind of file may have gained other kinds since (two cover letters,
// then a resume and a tracker): it gets a name that fits all of its files.
void Grouping::name_mixed(const FileRows &rows) {
    Planned planned = planned_folders(rows);
    std::vector<Text> mixed;
    for (const Text &path : categories) {
        const FileRows &members = members_of(planned, path);
        Counter<Text> kinds;
        for (const FileRow row : members)
            kinds.add(label_key(row->category));
        // No single category covers most of the files, so the name of one of them misleads.
        if (!members.empty() && most_common(kinds).second * 2 <= members.size())
            mixed.push_back(path);
    }
    const std::vector<Text> names = in_parallel(mixed, slots, [&](const Text &path) -> Text {
        const FileRows &members = members_of(planned, path);
        try {
            return resolve(spaced(model.name_folder("Folder \"" + path + "\" (" + std::to_string(members.size()) + " files):\n"
                                                    + file_lines(members, 8, "- "))));
        } catch (const ModelFailure &failure) {
            failed("Folder naming failed: " + path, failure);
            return "";
        }
    });
    for (size_t index = 0; index < mixed.size(); ++index) {
        const Text &path = mixed[index], &name = names[index];
        // Only a name that is new here: not another folder's, planned or existing.
        if (name.empty() || planned.count(name) || existing.count(name) || label_key(name) == label_key(path))
            continue;
        log(Level::Info, LOG, "Folder renamed: " + path + " -> " + name);
        const FileRows members = members_of(planned, path);
        for (const FileRow row : members)
            placed[row->id].folder = name;
        planned[name] = members;
    }
}

// The names of the existing subfolders of every existing folder that keeps some, as inner() gives them.
std::map<Text, std::vector<Text>> Grouping::subfolders() const {
    std::map<Text, std::vector<Text>> kept;
    for (const auto &[path, folder] : existing)
        if (existing.count(folder_part(path)))
            kept[folder_part(path)].push_back(name_part(path));
    return kept;
}

// "Valorant (4 .mp4); Apex Legends (3 .mp4)": the subfolders with the kinds of file each holds.
Text Grouping::subfolder_line(const Text &parent, const std::vector<Text> &names, size_t limit) const {
    std::vector<Text> parts;
    for (const Text &name : names) {
        const Text kinds = file_kinds(existing.find(parent + "/" + name)->names);
        parts.push_back(name + " (" + (kinds.empty() ? "only folders" : kinds) + ")");
    }
    return join(parts, "; ", limit);
}

Text Grouping::parent_text(const Text &parent, const std::vector<Text> &names) const {
    const ExistingFolder &folder = *existing.find(parent);
    return "Folder \"" + parent + "\" keeps these subfolders"
           + (folder.names.empty() ? "" : " and " + std::to_string(folder.names.size()) + " files of its own") + ": "
           + subfolder_line(parent, names, 12) + (folder.about.empty() ? "" : "\nAbout: " + folder.about);
}

// Every file planned for one new folder goes to another instead.
void Grouping::rename_folder(const Text &old_path, const Text &new_path, const FileRows &rows) {
    for (const FileRow row : rows)
        if (folder_of(row) == old_path)
            placed[row->id].folder = new_path;
    redirect(new_folders, old_path, new_path);
    new_folders[label_key(new_path)] = new_path;
    if (categories.erase(old_path))
        categories.insert(new_path);
    redirect(things, old_path, new_path);
}

// Files bound directly for an existing folder that keeps subfolders: when they are one more thing
// of the subfolders' kind (the next unit, year, client) they get a new subfolder named like those,
// instead of lying loose beside them.
void Grouping::into_subfolders(const FileRows &rows) {
    const std::map<Text, std::vector<Text>> kept = subfolders();
    std::map<Text, FileRows> direct;
    for (const FileRow row : rows)
        if (kept.count(folder_of(row)))
            direct[folder_of(row)].push_back(row);
    for (const auto &bound : direct) {
        const Text &parent = bound.first;
        const FileRows &members = bound.second;
        if (members.size() < 2)
            continue;
        const std::vector<Text> &siblings = kept.at(parent);
        Text name;
        try {
            name = folder_name(model.name_subfolder(parent_text(parent, siblings), file_lines(members, 12, "- ")));
        } catch (const ModelFailure &failure) {
            failed("Subfolder proposal failed: " + parent, failure);
            continue;
        }
        const Text path = parent + "/" + name;
        const bool used = std::any_of(siblings.begin(), siblings.end(), [&](const Text &other) { return label_key(other) == label_key(name); });
        if (name.empty() || existing.count(path) || used)
            continue;
        // Each file must fit the new subfolder formed by the others, judged on its own.
        const FileRows chosen = fitting(members, in_parallel(members, slots, [&](FileRow row) {
            return check(path, without(members, row), row, false);
        }));
        if (chosen.size() < 2)
            continue;
        new_folders[label_key(path)] = path;
        for (const FileRow row : chosen)
            placed[row->id].folder = path;
        log(Level::Info, LOG, "New subfolder: " + path + " (" + std::to_string(chosen.size()) + " of " + std::to_string(members.size()) + " files)");
    }
}

// A new top-level folder that is one more of an existing folder's subfolders goes inside it, named
// the way they are.
void Grouping::beside_siblings(const FileRows &rows) {
    const std::map<Text, std::vector<Text>> kept = subfolders();
    const Planned planned = planned_folders(rows);
    // Only a folder for a named thing can be one more client, course or game; a folder for a
    // kind of file, a purpose or a series is not one of a folder's named subfolders.
    std::vector<Text> top;
    for (const auto &[path, members] : planned)
        if (path.find('/') == NONE && for_a_thing(path))
            top.push_back(path);
    sort_by(top, casefold);
    if (kept.empty() || top.empty())
        return;
    std::vector<Text> parents;
    for (const auto &[parent, names] : kept)
        parents.push_back(parent);
    const std::vector<Text> judged = in_parallel(parents, slots, [&](const Text &parent) -> Text {
        // One folder may keep the parts of one thing (a shop's orders and its product photos);
        // only a folder whose subfolders are each one of a kind can take one more of that kind.
        if (kept.at(parent).size() < 2)
            return "";
        try {
            const auto [alike, kind] = model.subfolder_kind(parent_text(parent, kept.at(parent)));
            return alike ? kind : "";
        } catch (const ModelFailure &failure) {
            failed("Subfolder kind judgment failed: " + parent, failure);
            return "";
        }
    });
    std::map<Text, Text> kinds;  // folder -> what each of its subfolders is
    std::vector<Text> found;
    Text listing = "Folders that keep subfolders:";
    for (size_t index = 0; index < parents.size(); ++index) {
        const Text &parent = parents[index], &kind = judged[index];
        if (kind.empty())
            continue;
        kinds[parent] = kind;
        found.push_back(parent + " (" + kind + ")");
        listing += "\n- " + parent + " (each subfolder is a " + kind + "): " + subfolder_line(parent, kept.at(parent), 8);
    }
    if (kinds.empty())
        return;
    log(Level::Info, LOG, "Folders that keep one kind of subfolder: " + join(found, "; "));
    const std::vector<Text> moves = in_parallel(top, slots, [&](const Text &path) -> Text {
        const FileRows &members = members_of(planned, path);
        const Text text = folder_text(path, members, true);
        Text parent, name;
        bool sibling = false;
        try {
            parent = resolve(model.propose_parent(listing, text), false);
            if (!kinds.count(parent))
                return "";
            // A fact: the new folder must hold a kind of file its would-be siblings hold.
            std::set<Text> beside;
            for (const auto &[folder, facts] : existing)
                if (starts_with(folder, parent + "/"))
                    for (const Text &file : facts.names)
                        beside.insert(lower(split_extension(file).second));
            if (!beside.empty() && std::none_of(members.begin(), members.end(), [&](FileRow row) {
                    return beside.count(lower(split_extension(row->name).second)) > 0;
                }))
                return "";
            std::tie(sibling, name) = model.check_sibling(parent_text(parent, kept.at(parent)) + "\nEach subfolder is a: " + kinds.at(parent), text);
        } catch (const ModelFailure &failure) {
            failed("Folder arrangement failed: " + path, failure);
            return "";
        }
        // The name in the siblings' style must still be this folder's own: one that shares no word
        // with it (a sibling's name copied by mistake) is not used.
        name = folder_name(name);
        if (shared(words_of(name), words_of(path)).empty())
            name = path;
        return sibling ? parent + "/" + name : "";
    });
    bool left = false;
    for (size_t index = 0; index < top.size(); ++index) {
        const Text &path = top[index], &inside = moves[index];
        if (inside.empty() || existing.count(inside) || planned_folders(rows).count(inside))
            continue;
        const FileRows &members = members_of(planned, path);
        const Text kind = only_media(folder_part(inside));
        FileRows others;
        for (const FileRow row : members)
            if (!kind.empty() && media_kind(row->name) != kind)
                others.push_back(row);
        if (others.size() == members.size())
            continue;
        log(Level::Info, LOG, "Folder goes beside its kind: " + path + " -> " + inside + " (" + std::to_string(members.size() - others.size())
                                  + " of " + std::to_string(members.size()) + " files)");
        if (others.size() == 1) {
            // One file of another kind cannot keep the old folder by itself.
            placed.erase(others[0]->id);
            left = true;
        }
        std::vector<std::pair<int, Placement>> keep;
        for (const FileRow row : others)
            if (is_placed(row))
                keep.emplace_back(row->id, *placed.find(row->id));
        rename_folder(path, inside, rows);
        for (const auto &[id, placement] : keep)
            placed[id] = placement;
        if (!keep.empty())
            new_folders[label_key(path)] = path;
    }
    if (left)
        place_leftovers(rows);
}

// Series folders of one kind of media whose names share a word for what they hold (the photos of
// two cameras or two years) go inside one parent named with that word, each keeping its name.
// Batches that share no such word (photos and screenshots) stay apart.
void Grouping::batch_parents(const FileRows &rows) {
    const Planned planned = planned_folders(rows);
    std::map<std::pair<Text, Text>, std::vector<Text>> by_word;  // kind of media, word -> the folders named with it
    for (const Text &path : series_folders) {
        const FileRows &members = members_of(planned, path);
        if (members.empty() || path.find('/') != NONE)
            continue;
        const Text kind = media_kind(members.front()->name);
        if (kind.empty() || !std::all_of(members.begin(), members.end(), [&](FileRow row) { return media_kind(row->name) == kind; }))
            continue;
        for (const Text &word : kind_words(path)) {
            const Characters letters = characters(word);
            if (!std::all_of(letters.begin(), letters.end(), is_digit))
                by_word[{kind, word}].push_back(path);
        }
    }
    // The word most folders share first; the longest of those that as many share.
    std::vector<std::pair<Text, std::vector<Text>>> shared_words;
    for (const auto &[named, folders] : by_word)
        shared_words.emplace_back(named.second, folders);
    sort_by(shared_words, [](const auto &word) {
        return std::pair(-static_cast<long long>(word.second.size()), -static_cast<long long>(length(word.first)));
    });
    std::set<Text> used;
    for (const auto &[word, all] : shared_words) {
        std::vector<Text> folders;
        for (const Text &path : all)
            if (!used.count(path))
                folders.push_back(path);
        const Text parent = resolve(capitalized(word) + "s");
        if (folders.size() < 2 || parent.empty() || parent.find('/') != NONE || std::find(folders.begin(), folders.end(), parent) != folders.end())
            continue;
        log(Level::Info, LOG, "Batches under one parent: " + parent + " for " + join(folders, ", "));
        for (const Text &path : folders) {
            used.insert(path);
            rename_folder(path, parent + "/" + path, rows);
        }
    }
}
