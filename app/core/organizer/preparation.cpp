#include "organizer/preparation.h"

#include "checks/checks.h"
#include "constants.h"
#include "filesystem/file_kinds.h"
#include "filesystem/files.h"
#include "text.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr const char *LOG = "app.core.preparation";

// Results that stay true while a file and the available readers are unchanged. A scanned PDF can
// take seconds to show that it has no text, so that answer is kept too; failed reads are not.
bool kept_in_cache(const Text &status) {
    return status == "content" || status == "archive_listing" || status == "no_text";
}

// os.stat(path).st_mtime
double modified_seconds(const Info &info) {
    return static_cast<double>(info.modified / 1000000000) + 1e-9 * static_cast<double>(info.modified % 1000000000);
}

}  // namespace

Preparation::Preparation(Status progress, Cancelled cancelled, const Text &cache_path, bool shortcuts_movable,
                         bool executables_movable, RecordingFacts recording_facts)
    : progress(std::move(progress)), cancelled(std::move(cancelled)), cache(cache_path), shortcuts_movable(shortcuts_movable),
      executables_movable(executables_movable), recording_facts(std::move(recording_facts)), readers(pdf_tool_installed()) {}

void Preparation::check() const {
    if (cancelled && cancelled())
        throw Interrupted("Content preparation stopped");
}

std::pair<ContentEvidence, Json> Preparation::read(const Text &root, const FileEntry &entry) {
    check();
    const Text path = checked_path(root, relative(entry.rel_path));
    const Info before = info_of(path);
    const bool unchanged = is_file(path) && comparable(resolve(entry.abs_path)) == comparable(path) && before.size == entry.size_bytes
                           && std::abs(modified_seconds(before) - entry.modified_ts) <= .001;
    if (!unchanged)
        throw Failure::value("File changed since inventory; scan again");
    const Json identity_before = identity(before);
    const Text key = cache_key(Json::array({"content-evidence-v5", root, entry.rel_path, identity_before, readers}));
    const Json stored = cache.get(key);
    const Json *status = stored.get("status"), *text = stored.get("text");
    const bool cached = stored.members.size() == 2 && status && text && status->type == Json::String && text->type == Json::String
                        && kept_in_cache(status->text);
    if (cached)
        ++cache_hits;
    const ContentEvidence evidence = cached ? ContentEvidence{status->text, text->text} : extract_evidence(entry, cancelled);
    check();
    checked_path(root, relative(entry.rel_path));
    if (identity(info_of(path)) != identity_before)
        throw Failure::value("File changed during reading; scan again");
    if (!cached && kept_in_cache(evidence.status))
        cache.put(key, Json::object({{"status", evidence.status}, {"text", evidence.text}}));
    return {evidence, identity_before};
}

std::vector<PreparedFile> Preparation::prepare(const ScanInventory &inventory, const std::unordered_set<Text> *only_files) {
    const Text root = clean(inventory.root);
    const std::unordered_set<Text> dumps(inventory.dumps.begin(), inventory.dumps.end());
    std::vector<const FileEntry *> entries;
    for (const FileEntry &entry : inventory.entries)
        entries.push_back(&entry);
    std::stable_sort(entries.begin(), entries.end(), [](const FileEntry *one, const FileEntry *other) { return one->rel_path < other->rel_path; });
    std::vector<PreparedFile> files;
    size_t held = 0;
    for (const FileEntry *listed : entries) {
        const FileEntry &entry = *listed;
        check();
        // The loose files, and the files put aside in a dump; a kept folder's files stay.
        const bool stays = entry.depth && !dumps.count(folder_part(entry.rel_path));
        if (stays || (only_files && !only_files->count(entry.rel_path)))
            continue;
        try {
            const Text path = checked_path(root, relative(entry.rel_path));
            const Info state = info_of(path);
            const bool permitted = (shortcuts_movable && SHORTCUT_EXTENSIONS.count(entry.extension))
                                   || (executables_movable && EXECUTABLE_EXTENSIONS.count(entry.extension));
            const bool runnable = !WINDOWS && (state.mode & 0111) && !executables_movable;
            if (!state.size || entry.extension == ".desktop" || (entry.is_conservative && !permitted) || runnable) {
                ++held;
                continue;
            }
            // A file that cannot be opened cannot be compared, verified or safely moved.
            try {
                Reader opened(path);
            } catch (const Failure &) {
                ++held;
                continue;
            }
            if (progress)
                progress("Reading files… " + grouped(std::to_string(files.size() + 1)));
            PreparedFile file;
            const auto [evidence, identity_before] = read(root, entry);
            const bool readable = evidence.status == "content" || evidence.status == "archive_listing";
            file.basis = readable ? evidence.status : "filename";
            // A file without text that can be looked at is shown to the model as a picture.
            if (!readable && extensions_of("image").count(entry.extension))
                file.basis = "image";
            else if (!readable && extensions_of("video").count(entry.extension))
                file.basis = "video";
            else if (entry.extension == ".pdf" && evidence.status == "no_text")
                file.basis = "scan";
            file.id = static_cast<int>(files.size()) + 1;
            file.name = name_part(entry.rel_path);
            file.rel_path = entry.rel_path;
            file.size = state.size;
            file.modified = modified_seconds(state);
            file.facts = media_facts(path, entry.extension, recording_facts);
            file.evidence = readable ? evidence.text : "";
            file.source_identity = identity_before;
            files.push_back(std::move(file));
        } catch (const Failure &error) {
            if (error.kind != Failure::Os && error.kind != Failure::Value)
                throw;
            log(Level::Warning, LOG, "File could not be prepared: " + entry.rel_path + ": " + describe(error));
            ++held;
        }
    }
    log(Level::Info, LOG, "Prepared files: eligible=" + std::to_string(files.size()) + " held=" + std::to_string(held)
                              + " evidence_cache_hits=" + std::to_string(cache_hits));
    return files;
}
