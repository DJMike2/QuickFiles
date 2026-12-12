#include "search/search_scope.h"

#include "checks/checks.h"
#include "collections.h"
#include "filesystem/file_kinds.h"
#include "parallel.h"
#include "text.h"

#include <cerrno>

namespace {

constexpr const char *LOG = "app.core.search_scope";

// How much of one folder the scope prompt sees.
constexpr size_t ENTRY_LIMIT = 32, CHILD_LIMIT = 8, PREVIEWS = 3;
// The folders of one request, and the requests of one search.
constexpr size_t BATCH_SIZE = 4;
constexpr int MAX_CALLS = 8;

struct Evidence {
    Text text;       // the folder's layout as the model reads it
    Text signature;  // another one whenever the folder changes
};

// os.lstat(path)
Info own_info(const Text &path) {
    Info info;
    if (!find(path, info, false))
        throw Failure::os(ENOENT, path);
    return info;
}

// The names of the first entries the system lists in a folder, sorted.
std::vector<Text> first_names(const Text &folder, size_t limit) {
    std::vector<Text> names;
    for (const auto &entry : list_entries(folder, limit))
        names.push_back(entry.first);
    sort_by(names, normcase);
    return names;
}

// [name, device, inode, size, modified, changed]: what the signature holds of an entry.
Json identified(const Text &name, const Info &info) {
    Json facts = Json::array({name});
    const Json own = identity(info);
    facts.items.insert(facts.items.end(), own.items.begin(), own.items.end());
    return facts;
}

// The first bytes of a small text file, when they are text a person can read.
Text preview(const Text &path) {
    const Text bytes = Reader(path).read(512);
    const Characters text = characters(bytes);
    const bool readable = std::all_of(text.begin(), text.end(), [](char32_t character) {
        // A lone surrogate stands for a byte that is not UTF-8.
        return !(character >= 0xD800 && character <= 0xDFFF) && (is_printable(character) || is_space(character));
    });
    return readable ? bytes : "";
}

// The bounded layout of one folder for the search-scope prompt, with the first bytes of a few
// small text files, and a signature that changes when the folder does.
Evidence evidence_of(const Text &path, const Cancelled &cancelled, const Included &include) {
    if (is_link(path))
        throw Failure::value("Folder became a link");
    std::vector<Text> names = first_names(path, ENTRY_LIMIT + 1);
    const bool truncated = names.size() > ENTRY_LIMIT;
    if (truncated)
        names.pop_back();
    Json metadata = Json::array({identified("folder", info_of(path))});
    std::vector<Text> lines = {"Folder: " + name_of(path),
                               "Direct entries: " + std::to_string(names.size()) + (truncated ? " or more (sampled)" : "")};
    size_t previews = 0;
    for (const Text &name : names) {
        if (cancelled && cancelled())
            throw Interrupted("Folder inspection stopped");
        const Text entry = joined(path, name);
        const Info info = own_info(entry);
        metadata.items.push_back(identified(name, info));
        metadata.items.back().items.push_back(info.mode);
        if (info.symlink() || (include && !include(entry)))
            continue;
        try {
            checked_read_path(path, name);
        } catch (const Failure &failure) {
            if (failure.kind != Failure::Value)
                throw;
            continue;
        }
        if (info.directory()) {
            std::vector<Text> children;
            Json facts = Json::array();
            for (const Text &child : first_names(entry, CHILD_LIMIT + 1)) {
                const Text inside = joined(entry, child);
                if (include && !include(inside))
                    continue;
                facts.items.push_back(identified(child, own_info(inside)));
                if (children.size() < CHILD_LIMIT)
                    children.push_back(child + (is_folder(inside) ? "/" : ""));
            }
            const size_t count = facts.items.size();
            metadata.items.push_back(Json::array({name, std::move(facts)}));
            lines.push_back("Directory " + name + "/ (" + std::to_string(count) + (count > CHILD_LIMIT ? " or more (sampled)" : "")
                            + " children): " + join(children, ", "));
        } else if (info.regular()) {
            lines.push_back("File " + name + " (" + std::to_string(info.size) + " bytes); kind: "
                            + kind_of(lower(stem_and_suffix(name).second)));
            if (previews < PREVIEWS && info.size > 0 && info.size <= 4096) {
                const Text text = preview(entry);
                if (!text.empty()) {
                    lines.push_back("Preview: " + text);
                    ++previews;
                }
            }
        }
    }
    const Text evidence = first(join(lines, "\n"), 3500);
    return {evidence, cache_key(Json::array({evidence, std::move(metadata)}))};
}

}  // namespace

struct SearchScope::Pending {
    size_t index;  // of the folder among those given
    Text path, evidence, signature, key;
};

SearchScope::SearchScope(Model &model, const Text &cache_path, Status status, Cancelled cancelled)
    : model(model), cache(cache_path), status(std::move(status)), cancelled(std::move(cancelled)),
      version(cache_key(Json::array({"search-scope-v1", model.scope_prompt, model.cache_key()}))) {}

void SearchScope::check() const {
    if (cancelled && cancelled())
        throw Interrupted("Search stopped");
}

std::vector<Text> SearchScope::allowed(const std::vector<Text> &paths, const Included &include) {
    // The selected root is entered by the caller; only its descendants are classified.
    std::vector<char> keep(paths.size(), true);
    std::vector<Pending> pending;
    for (size_t index = 0; index < paths.size(); ++index) {
        check();
        const Text &path = paths[index];
        try {
            const Evidence evidence = evidence_of(path, cancelled, include);
            const Text key = cache_key(Json::array({version, path, evidence.signature}));
            const Json role = cache.get(key);
            const std::vector<Text> &roles = model.scope_roles;
            if (role.type != Json::String || std::find(roles.begin(), roles.end(), role.text) == roles.end()) {
                pending.push_back({index, path, evidence.text, evidence.signature, key});
                continue;
            }
            ++cached;
            if (role.text == "generated" && evidence_of(path, cancelled, include).signature == evidence.signature)
                keep[index] = false;
        } catch (const Failure &failure) {
            log(Level::Warning, LOG, "Search scope could not inspect " + path + "; retaining folder: " + failure.text());
        }
    }
    // Do not queue model work beyond the remaining request budget.
    const size_t available = static_cast<size_t>(MAX_CALLS - calls) * BATCH_SIZE;
    if (pending.size() > available) {
        deferred += static_cast<int>(pending.size() - available);
        pending.resize(available);
    }
    each_in_parallel((pending.size() + BATCH_SIZE - 1) / BATCH_SIZE, std::min(model.slots(), 4), [&](size_t batch) {
        const size_t begin = batch * BATCH_SIZE;
        classify(pending.data() + begin, std::min(BATCH_SIZE, pending.size() - begin), keep, include);
    });
    std::vector<Text> entered;
    for (size_t index = 0; index < paths.size(); ++index)
        if (keep[index])
            entered.push_back(paths[index]);
    return entered;
}

void SearchScope::classify(const Pending *batch, size_t count, std::vector<char> &keep, const Included &include) {
    check();
    {
        const std::lock_guard<std::mutex> guard(budget);
        if (calls >= MAX_CALLS) {
            deferred += static_cast<int>(count);
            return;  // An unclassified folder remains searchable.
        }
        ++calls;
    }
    if (status)
        status("Checking folder contents for search…");
    std::vector<Text> evidence, roles;
    for (size_t index = 0; index < count; ++index)
        evidence.push_back(batch[index].evidence);
    bool too_large = false;
    try {
        roles = model.describe_search_folders(evidence);
    } catch (const ContextTooLarge &) {
        too_large = true;
    } catch (const Failure &failure) {
        if (failure.kind != Failure::Value && failure.kind != Failure::Runtime)
            throw;
        log(Level::Warning, LOG, "Search scope classification failed; retaining folders: " + failure.text());
        return;
    }
    if (too_large && count > 1) {
        classify(batch, count / 2, keep, include);
        classify(batch + count / 2, count - count / 2, keep, include);
        return;
    }
    if (too_large) {
        log(Level::Warning, LOG, "Folder evidence exceeded search context; retaining " + batch->path);
        return;
    }
    check();
    for (size_t index = 0; index < std::min(count, roles.size()); ++index) {
        const Pending &folder = batch[index];
        try {
            if (evidence_of(folder.path, cancelled, include).signature != folder.signature)
                continue;
            cache.put(folder.key, roles[index]);
            keep[folder.index] = roles[index] != "generated";
        } catch (const Failure &failure) {
            log(Level::Warning, LOG, "Search folder changed during classification: " + folder.path + ": " + failure.text());
        }
    }
}
