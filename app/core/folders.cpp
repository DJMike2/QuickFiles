// Proof at apply time that the folders a plan was made for have not changed.
#include "checks.h"

#include <algorithm>
#include <limits>

namespace {

void push(State &state, unsigned long long low, unsigned long long high = 0) {
    state.push_back(low);
    state.push_back(high);
}

void push_signed(State &state, long long value) {
    push(state, static_cast<unsigned long long>(value), value < 0 ? ~0ULL : 0);
}

// What is compared of an entry: a folder is its identity (its contents have their own record, and
// moves change its times), a file also its size and times.
State entry_state(const Info &info) {
    State state;
    push(state, info.mode);
    push(state, info.device);
    push(state, info.inode, info.inode_high);
    if (!info.directory()) {
        push_signed(state, info.size);
        push_signed(state, info.modified);
        push_signed(state, info.changed);
    }
    return state;
}

py::int_ inode(const Info &info) {
    if (!info.inode_high)
        return py::int_(info.inode);
    return py::int_((py::int_(info.inode_high) << py::int_(64)) | py::int_(info.inode));
}

// entry_state as the list Python code and the journal hold.
py::list state_list(const Info &info) {
    py::list values;
    values.append(py::int_(info.mode));
    if (info.directory()) {
        values.append(py::int_(info.device));
        values.append(inode(info));
    } else {
        for (const py::handle value : identity_list(info))
            values.append(value);
    }
    return values;
}

// A recorded state: a list of integers, or nothing a fresh state can equal.
std::optional<State> parse_state(py::handle value) {
    if (!value || !PyList_Check(value.ptr()))
        return std::nullopt;
    State state;
    for (Py_ssize_t index = 0; index < PyList_GET_SIZE(value.ptr()); ++index) {
        unsigned long long low, high;
        if (!halves(PyList_GET_ITEM(value.ptr(), index), low, high))
            return std::nullopt;
        push(state, low, high);
    }
    return state;
}

FolderRecord record_of(py::handle value) {
    FolderRecord record;
    if (!PyDict_Check(value.ptr()))
        return record;
    const py::dict fields = py::reinterpret_borrow<py::dict>(value);
    if (fields.contains("identity")) {
        record.identity = fields["identity"];
        record.state = parse_state(record.identity);
    }
    const py::object entries = fields.contains("entries") ? py::object(fields["entries"]) : py::object();
    const bool listed = entries && PyDict_Check(entries.ptr());
    if (listed)
        for (const auto &item : py::reinterpret_borrow<py::dict>(entries))
            record.entries[fs(item.first)] = parse_state(item.second);
    record.complete = listed && record.identity && fields.size() == 2;
    return record;
}

struct Listing {
    Info info;
    std::vector<std::pair<Text, Info>> entries;
};

// The folder and every entry directly inside it.
Listing read_directory(const Text &path) {
    if (is_link(path))
        throw Failure::value("Folder became a link");
    Listing listing;
    listing.info = info_of(path);
    if (!listing.info.directory())
        throw Failure::value("Folder is no longer a directory");
    listing.entries = list_entries(path);
    return listing;
}

// directory_state(path) == record
bool same_listing(const Listing &listing, const FolderRecord &record) {
    if (!record.complete || !record.state || entry_state(listing.info) != *record.state
        || listing.entries.size() != record.entries.size())
        return false;
    return std::all_of(listing.entries.begin(), listing.entries.end(), [&](const auto &entry) {
        const auto known = record.entries.find(entry.first);
        return known != record.entries.end() && known->second && entry_state(entry.second) == *known->second;
    });
}

// same_listing as far as it shows without reading every entry: the folder is the same directory
// and holds exactly the recorded names.
bool names_match(const Text &path, const FolderRecord &record) {
    if (is_link(path))
        throw Failure::value("Folder became a link");
    const Info info = info_of(path);
    if (!info.directory() || !record.state || entry_state(info) != *record.state)
        return false;
    const std::vector<Text> names = list_names(path);
    return names.size() == record.entries.size()
           && std::all_of(names.begin(), names.end(), [&](const Text &name) { return record.entries.count(name) > 0; });
}

// How long a folder's names stand in for reading every entry again while moves are applied.
double complete_check_seconds() {
    return py::module_::import("app.core.checks").attr("COMPLETE_CHECK_SECONDS").cast<double>();
}

}  // namespace

// file_state.identity
py::list identity_list(const Info &info) {
    py::list values;
    values.append(py::int_(info.device));
    values.append(inode(info));
    values.append(py::int_(info.size));
    values.append(py::int_(info.modified));
    values.append(py::int_(info.changed));
    return values;
}

py::dict directory_state(const Text &path) {
    const Listing listing = read_directory(path);
    py::dict entries;
    for (const auto &[name, info] : listing.entries)
        entries[text(name)] = state_list(info);
    py::dict state;
    state["identity"] = state_list(listing.info);
    state["entries"] = entries;
    return state;
}

bool Checked::has(const Text &key) const {
    return own ? own->count(key) > 0 : given && given.contains(text(key));
}

void Checked::add(const Text &key) {
    if (own)
        own->insert(key);
    else if (given)
        given.attr("add")(text(key));
}

FolderAuthorization::FolderAuthorization(Text resolved_root, py::handle records) : root(std::move(resolved_root)) {
    if (PyDict_Check(records.ptr()))
        for (const auto &item : py::reinterpret_borrow<py::dict>(records))
            put(fs(item.first), record_of(item.second));
}

// What undo needs from the records: which folders exist and that each is still the same
// directory. None while the journal already holds it (see journal_saved).
py::object FolderAuthorization::journal_state() const {
    if (journal_current)
        return py::none();
    py::dict state;
    for (const auto &[record_key, record] : order) {
        py::dict item;
        item["identity"] = record.identity ? record.identity : py::object(py::none());
        state[text(record_key)] = item;
    }
    return state;
}

// The paths checked are built from the selected folder's own path, so they begin with its text.
Text FolderAuthorization::key(const Text &path) const {
    if (path == root)
        return ".";
    if (!within(path, root))
        throw Failure::value(fs(py::str("{!r} is not in the subpath of {!r}").format(text(path), text(root))));
    return item_key(path.substr(root.back() == SEPARATOR ? root.size() : root.size() + 1));
}

void FolderAuthorization::check(const Text &path, bool fresh, Checked &checked) {
    for (const auto &[folder, folder_key] : folders_above(path)) {
        Info info;
        if (!find(folder, info) || checked.has(folder_key))
            continue;
        const auto found = index.find(folder_key);
        if (found == index.end())
            throw Failure::value("Folder was not authorized; scan again");
        const FolderRecord &record = found->second->second;
        // fresh=false trusts the folder's record and only confirms it is the same directory.
        const bool valid = fresh ? unchanged(folder, folder_key, record)
                                 : record.state && entry_state(info) == *record.state;
        if (!valid)
            throw Failure::value("Folder changed since preview; scan again");
        checked.add(folder_key);
    }
}

void FolderAuthorization::created(const Text &path) {
    const Listing listing = read_directory(path);
    if (!listing.entries.empty())
        throw Failure::value("New folder changed while applying");
    FolderRecord record;
    record.identity = state_list(listing.info);
    record.state = entry_state(listing.info);
    record.complete = true;
    const std::optional<State> state = record.state;
    put(key(path), std::move(record));
    at(key(parent_of(path))).entries[name_of(path)] = state;
    journal_current = false;
    Checked none;
    check(joined(path, "__check__"), true, none);
}

// An item left the selected folder (a duplicate sent to the Trash).
void FolderAuthorization::removed(const Text &source) {
    forget(source);
    const Text own = key(source), inside = own + "/";
    for (auto item = order.begin(); item != order.end();) {
        if (item->first == own || item->first.compare(0, inside.size(), inside) == 0) {
            index.erase(item->first);
            item = order.erase(item);
        } else {
            ++item;
        }
    }
    journal_current = false;
    Checked none;
    check(source, true, none);
}

void FolderAuthorization::moved(const Text &source, const Text &destination) {
    forget(source);
    at(key(parent_of(destination))).entries[name_of(destination)] = entry_state(info_of(destination));
    std::unordered_set<Text> confirmed;
    Checked checked{&confirmed, {}};
    check(source, true, checked);
    check(destination, true, checked);
}

void FolderAuthorization::put(const Text &record_key, FolderRecord record) {
    const auto found = index.find(record_key);
    if (found != index.end()) {
        found->second->second = std::move(record);
        return;
    }
    order.emplace_back(record_key, std::move(record));
    index[record_key] = std::prev(order.end());
}

FolderRecord &FolderAuthorization::at(const Text &record_key) {
    const auto found = index.find(record_key);
    if (found == index.end())
        throw Failure::key(record_key);
    return found->second->second;
}

void FolderAuthorization::forget(const Text &path) {
    if (!at(key(parent_of(path))).entries.erase(name_of(path)))
        throw Failure::key(name_of(path));
}

// [(folder, key)] from the item's folder up to the selected folder, remembered per folder.
const std::vector<std::pair<Text, Text>> &FolderAuthorization::folders_above(const Text &path) {
    const Text parent = parent_of(path);
    const auto known = chains.find(parent);
    if (known != chains.end())
        return known->second;
    if (!within(path, root))
        throw Failure::value("Path leaves the selected folder");
    std::vector<std::pair<Text, Text>> chain;
    for (Text current = parent; path != root && within(current, root); current = parent_of(current)) {
        chain.emplace_back(current, key(current));
        if (current == root)
            break;
    }
    return chains.emplace(parent, std::move(chain)).first->second;
}

// While moves are applied, every entry of a folder is read again at least every
// COMPLETE_CHECK_SECONDS. In between, a move confirms the folder's names: reading every entry
// around every move made applying slower with each file the folder holds.
bool FolderAuthorization::unchanged(const Text &folder, const Text &folder_key, const FolderRecord &record) {
    const double now = monotonic();
    const auto read = read_at.find(folder_key);
    const double last = read == read_at.end() ? -std::numeric_limits<double>::infinity() : read->second;
    bool same;
    if (moving && now - last < complete_check_seconds()) {
        same = names_match(folder, record);
    } else {
        same = same_listing(read_directory(folder), record);
        read_at[folder_key] = now;
    }
    if (!same)
        moving = false;  // read completely from here on, so every later move reports the change as well
    return same;
}
