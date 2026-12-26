// Proof at apply time that the folders a plan was made for have not changed.
#include "checks/checks.h"
#include "text.h"

#include <algorithm>
#include <limits>

namespace {

// While moves are applied, a folder's names stand in for reading every entry again for this long.
constexpr double COMPLETE_CHECK_SECONDS = 2.0;

void push(State &state, unsigned long long low, unsigned long long high = 0) {
    state.push_back(low);
    state.push_back(high);
}

void push_signed(State &state, long long value) {
    push(state, static_cast<unsigned long long>(value), value < 0 ? ~0ULL : 0);
}

// The file's identifier in digits; on Windows it can take more than 64 bits.
Json inode(const Info &info) {
    if (!info.inode_high)
        return info.inode;
    Text digits;
    for (unsigned long long high = info.inode_high, low = info.inode; high || low;) {
        // One long division by ten over the four 32-bit quarters of the number.
        unsigned long long remainder = 0;
        const auto divide = [&](unsigned long long quarter) {
            const unsigned long long value = remainder << 32 | quarter;
            remainder = value % 10;
            return value / 10;
        };
        const unsigned long long first = divide(high >> 32), second = divide(high & 0xFFFFFFFF);
        const unsigned long long third = divide(low >> 32), fourth = divide(low & 0xFFFFFFFF);
        high = first << 32 | second;
        low = third << 32 | fourth;
        digits.insert(digits.begin(), static_cast<char>('0' + remainder));
    }
    return Json::integer(digits);
}

// A whole number of up to 128 bits from its digits, as two halves; false when it is no such number.
bool halves(const Text &digits, unsigned long long &low, unsigned long long &high) {
    const bool negative = !digits.empty() && digits[0] == '-';
    low = high = 0;
    for (size_t index = negative; index < digits.size(); ++index) {
        // Times ten plus the digit, over the 32-bit quarters of the low half.
        const unsigned long long first = (low & 0xFFFFFFFF) * 10 + static_cast<unsigned>(digits[index] - '0');
        const unsigned long long second = (low >> 32) * 10 + (first >> 32);
        const unsigned long long carry = second >> 32;
        if (high > (~0ULL - carry) / 10)
            return false;
        high = high * 10 + carry;
        low = second << 32 | (first & 0xFFFFFFFF);
    }
    if (!negative)
        return true;
    // Only what a signed 64-bit number holds is ever negative: a size or a time.
    if (high || low > 1ULL << 63)
        return false;
    low = 0 - low;
    high = low ? ~0ULL : 0;
    return true;
}

// A recorded state: a list of integers, or nothing a fresh state can equal.
std::optional<State> state_of(const Json *value) {
    if (!value || value->type != Json::Array)
        return std::nullopt;
    State state;
    for (const Json &item : value->items) {
        unsigned long long low, high;
        if (item.type != Json::Int || !halves(item.text, low, high))
            return std::nullopt;
        push(state, low, high);
    }
    return state;
}

struct Listing {
    Info info;
    std::vector<std::pair<Text, Info>> entries;
};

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

Json recorded_state(const Info &info) {
    Json values = Json::array({info.mode});
    const Json rest = info.directory() ? Json::array({info.device, inode(info)}) : identity(info);
    values.items.insert(values.items.end(), rest.items.begin(), rest.items.end());
    return values;
}

// Directory timestamps change as we move files. Check identity and each child instead.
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
    std::vector<Text> names = list_names(path);
#ifdef __APPLE__
    const auto metadata = std::find(names.begin(), names.end(), ".DS_Store");
    if (metadata != names.end() && entry_info(joined(path, *metadata)).regular())
        names.erase(metadata);
#endif
    return names.size() == record.entries.size()
           && std::all_of(names.begin(), names.end(), [&](const Text &name) { return record.entries.count(name) > 0; });
}

Listing read_directory(const Text &path) {
    if (is_link(path))
        throw Failure::value("Folder became a link");
    Listing listing;
    listing.info = info_of(path);
    if (!listing.info.directory())
        throw Failure::value("Folder is no longer a directory");
    listing.entries = list_entries(path);
#ifdef __APPLE__
    // Opening a folder in Finder can create or rewrite this file while a preview is open.
    auto &entries = listing.entries;
    entries.erase(std::remove_if(entries.begin(), entries.end(), [](const auto &entry) {
                      return entry.first == ".DS_Store" && entry.second.regular();
                  }), entries.end());
#endif
    return listing;
}

Json listing_json(const Listing &listing) {
    Json entries = Json::object();
    for (const auto &[name, info] : listing.entries)
        entries.members.emplace_back(name, recorded_state(info));
    return Json::object({{"identity", recorded_state(listing.info)}, {"entries", std::move(entries)}});
}

FolderRecord record_of(const Listing &listing) {
    FolderRecord record;
    record.identity = recorded_state(listing.info);
    record.state = entry_state(listing.info);
    for (const auto &[name, info] : listing.entries)
        record.entries[name] = entry_state(info);
    record.complete = true;
    return record;
}

// Accept file churn in an already surveyed directory, never a new or replaced directory.
// A link replacing a file stays visible in the snapshot but cannot participate in a move.
bool changed_files(const FolderRecord &before, const Listing &now, std::vector<Text> &changed) {
    if (!before.complete || !before.state || *before.state != entry_state(now.info))
        return false;
    std::unordered_set<Text> present;
    const auto regular = [](const std::optional<State> &state) {
        return state && !state->empty() && Info{state->front()}.regular();
    };
    for (const auto &[name, info] : now.entries) {
        present.insert(name);
        const auto old = before.entries.find(name);
        if (old != before.entries.end()) {
            if (old->second == entry_state(info))
                continue;
            if (!regular(old->second))
                return false;
        }
        if (!info.regular() && !(info.symlink() && old != before.entries.end()))
            return false;
        changed.push_back(name);
    }
    for (const auto &[name, state] : before.entries) {
        if (present.count(name))
            continue;
        if (!regular(state))
            return false;
        changed.push_back(name);
    }
    return true;
}

}  // namespace

Json identity(const Info &info) {
    return Json::array({info.device, inode(info), info.size, info.modified, info.changed});
}

Json directory_state(const Text &path) {
    return listing_json(read_directory(path));
}

FolderRecords folder_records(const Json &authorization) {
    FolderRecords records;
    for (const auto &[record_key, fields] : authorization.members) {
        FolderRecord record;
        const Json *identity = fields.get("identity"), *entries = fields.get("entries");
        if (identity) {
            record.identity = *identity;
            record.state = state_of(identity);
        }
        const bool listed = entries && entries->type == Json::Object;
        if (listed)
            for (const auto &[name, state] : entries->members)
                record.entries[name] = state_of(&state);
        record.complete = listed && identity && fields.members.size() == 2;
        records.emplace_back(record_key, std::move(record));
    }
    return records;
}

void refresh_preview(OrganizationPlan &plan, Json &authorization) {
    if (plan.actions.empty())
        return;
    std::unordered_set<Text> used{"."}, changed;
    for (const PlanAction &action : plan.actions) {
        for (const Text *path : {&action.src_rel, &action.dst_rel})
            for (Text folder = folder_part(*path); !folder.empty(); folder = folder_part(folder))
                used.insert(item_key(folder));
    }
    for (size_t i = 0; i < plan.authorization.size(); ++i) {
        auto &[key, before] = plan.authorization[i];
        if (!used.count(key))
            continue;
        try {
            const Text path = key == "." ? plan.root : checked_path(plan.root, relative(key));
            const Listing now = read_directory(path);
            if (same_listing(now, before))
                continue;
            std::vector<Text> names;
            if (!changed_files(before, now, names))
                continue;
            for (const Text &name : names)
                changed.insert(key == "." ? item_key(name) : key + "/" + item_key(name));
            before = record_of(now);
            authorization.members[i].second = listing_json(now);
        } catch (const Failure &) {
            // Leave the original record for the validator to reject.
        }
    }
    if (changed.empty())
        return;
    const auto affected = [&](const PlanAction &action) {
        return changed.count(item_key(action.src_rel)) || changed.count(item_key(action.dst_rel));
    };
    plan.actions.erase(std::remove_if(plan.actions.begin(), plan.actions.end(), affected), plan.actions.end());
    plan.warnings.push_back("Files changed during the scan. Scan again to include them.");
}

FolderAuthorization::FolderAuthorization(Text resolved_root, const FolderRecords &given) : root(std::move(resolved_root)) {
    for (const auto &[record_key, record] : given)
        records[record_key] = record;
}

// Which folders exist, and for each what shows that it is still the same directory.
Json FolderAuthorization::journal_state() const {
    if (journal_current)
        return {};
    Json state = Json::object();
    for (const auto &[record_key, record] : records)
        state.members.emplace_back(record_key, Json::object({{"identity", record.identity}}));
    return state;
}

// The paths checked are built from the selected folder's own path, so they begin with its text.
Text FolderAuthorization::key(const Text &path) const {
    return item_key(relative_to(path, root));
}

void FolderAuthorization::check(const Text &path, bool fresh, std::unordered_set<Text> *checked) {
    for (const auto &[folder, folder_key] : folders_above(path)) {
        Info info;
        if (!find(folder, info) || (checked && checked->count(folder_key)))
            continue;
        const FolderRecord *record = records.find(folder_key);
        if (!record)
            throw Failure::value("Folder was not authorized; scan again");
        // fresh=false trusts the folder's record and only confirms it is the same directory.
        const bool valid = fresh ? unchanged(folder, folder_key, *record)
                                 : record->state && entry_state(info) == *record->state;
        if (!valid)
            throw Failure::value("Folder changed since preview; scan again");
        if (checked)
            checked->insert(folder_key);
    }
}

void FolderAuthorization::created(const Text &path) {
    const Listing listing = read_directory(path);
    if (!listing.entries.empty())
        throw Failure::value("New folder changed while applying");
    records[key(path)] = record_of(listing);
    // The folder above holds the new entry as its next listing will tell it.
    at(key(parent_of(path))).entries[name_of(path)] = entry_state(entry_info(path));
    journal_current = false;
    check(joined(path, "__check__"));
}

// An item left the selected folder (a duplicate sent to the Trash).
void FolderAuthorization::removed(const Text &source) {
    forget(source);
    const Text own = key(source), inside = own + "/";
    std::vector<Text> gone;
    for (const auto &[record_key, record] : records)
        if (record_key == own || starts_with(record_key, inside))
            gone.push_back(record_key);
    for (const Text &record_key : gone)
        records.erase(record_key);
    journal_current = false;
    check(source);
}

void FolderAuthorization::moved(const Text &source, const Text &destination) {
    forget(source);
    at(key(parent_of(destination))).entries[name_of(destination)] = entry_state(entry_info(destination));
    std::unordered_set<Text> checked;
    check(source, true, &checked);
    check(destination, true, &checked);
}

FolderRecord &FolderAuthorization::at(const Text &record_key) {
    FolderRecord *record = records.find(record_key);
    if (!record)
        throw Failure::key(record_key);
    return *record;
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

// Recheck names between full listings. Reading every entry around every move would
// make a batch of moves in the same folder quadratic.
bool FolderAuthorization::unchanged(const Text &folder, const Text &folder_key, const FolderRecord &record) {
    const double now = monotonic();
    const auto read = read_at.find(folder_key);
    const double last = read == read_at.end() ? -std::numeric_limits<double>::infinity() : read->second;
    bool same;
    if (moving && now - last < COMPLETE_CHECK_SECONDS) {
        same = names_match(folder, record);
    } else {
        same = same_listing(read_directory(folder), record);
        read_at[folder_key] = now;
    }
    if (!same)
        moving = false;  // read completely from here on, so every later move reports the change as well
    return same;
}
