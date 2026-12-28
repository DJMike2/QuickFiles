#include "organizer/duplicates.h"

#include "checks/checks.h"
#include "constants.h"
#include "filesystem/hash.h"
#include "text.h"

#include <QFile>

#ifdef __linux__
#include "program.h"
#include <fcntl.h>
#include <unistd.h>
#endif

#ifdef __APPLE__
#include <cerrno>
#include <sys/xattr.h>
#endif

#include <algorithm>
#include <numeric>
#include <string_view>
#include <unordered_map>

namespace {

constexpr const char *LOG = "app.core.duplicates";
// A folder with more entries than this is not compared: the first phase of a scan stays bounded
// however large a software tree or dataset is.
constexpr size_t FOLDER_ENTRIES = 20000;
constexpr long long FOLDER = -1;
// The bytes read of an item at a time. Reads of this size keep a file that is not in memory yet
// coming at the speed of the disk; larger ones are slower.
constexpr size_t CHUNK = 256 * 1024;
// Below this size a sequential comparison is cheaper than seeking to the tail and back.
constexpr long long CHECK_TAIL = 8 * 1024 * 1024;
// The most items read side by side, each with one open file and one chunk in memory. A larger
// group is compared by hash, one item at a time.
constexpr size_t SIDE_BY_SIDE = 64;

#ifdef __APPLE__
// Undo reconstructs a trashed copy from the item kept. Equal data bytes alone cannot
// recreate the original's tags, Finder comment or resource fork.
bool has_mac_metadata(const Text &path) {
    char names[1024];
    const ssize_t count = ::listxattr(path.c_str(), names, sizeof names, XATTR_NOFOLLOW);
    if (count < 0)
        return errno != ENOTSUP;
    for (const char *at = names; at < names + count;) {
        const std::string_view name(at);
        if (name == "com.apple.ResourceFork" || name == "com.apple.metadata:_kMDItemUserTags"
            || name == "com.apple.metadata:kMDItemFinderComment")
            return true;
        at += name.size() + 1;
    }
    return false;
}
#endif

struct Entry {
    Text relative;   // below the folder, with forward slashes
    long long size;  // FOLDER for a folder
};

bool finished(const Text &path) {
    return !PARTIAL_DOWNLOAD_EXTENSIONS.count(lower(stem_and_suffix(name_of(path)).second));
}

// The entries below a folder sorted by path, or nothing when it cannot be compared: too many
// entries, a link, a special file or an unreadable folder.
std::optional<std::vector<Entry>> walk(const Text &folder, const Included &include = nullptr) {
    std::vector<Entry> entries;
#ifdef __APPLE__
    if (protected_mac_path(folder) || has_mac_metadata(folder))
        return std::nullopt;
#endif
    std::vector<std::pair<Text, Text>> pending = {{folder, ""}};  // each folder with the path its entries begin with
    while (!pending.empty()) {
        const auto [current, prefix] = pending.back();
        pending.pop_back();
        std::vector<std::pair<Text, Info>> listing;
        try {
            listing = list_entries(current);
        } catch (const Failure &) {
            return std::nullopt;
        }
        for (const auto &[name, info] : listing) {
#ifdef __APPLE__
            if (protected_mac_name(casefold(name), info.directory()) || has_mac_metadata(joined(current, name)))
                return std::nullopt;
#endif
            if (info.symlink() || info.junction || entries.size() >= FOLDER_ENTRIES)
                return std::nullopt;
            if (include && !include(joined(current, name)))
                return std::nullopt;
            if (info.directory()) {
                entries.push_back({prefix + name, FOLDER});
                pending.emplace_back(joined(current, name), prefix + name + "/");
            } else if (info.regular()) {
                entries.push_back({prefix + name, info.size});
            } else {
                return std::nullopt;
            }
        }
    }
    std::sort(entries.begin(), entries.end(),
              [](const Entry &first, const Entry &second) { return first.relative < second.relative; });
    return entries;
}

// A folder's layout: the relative path and size of every entry below it.
Text layout_of(const std::vector<Entry> &entries) {
    Text layout = "folder";
    for (const Entry &entry : entries) {
        layout += '\0';
        layout += entry.relative;
        layout += '\0';
        layout += std::to_string(entry.size);
    }
    return layout;
}

// What must match before contents are read: a file's size, a folder's layout. Empty for an item
// that is never a duplicate (empty, a link, not comparable).
Text shape(const Text &path, const Included &include) {
    if (!include(path) || is_link(path))
        return "";
    const Info info = info_of(path);
#ifdef __APPLE__
    if (!info.directory() && (!info.regular() || protected_mac_name(casefold(name_of(path)), false) || has_mac_metadata(path)))
        return "";
#endif
    if (!info.directory())
        return info.size ? "file " + std::to_string(info.size) : "";
    const auto entries = walk(path, include);
    if (!entries || entries->empty())
        return "";
    return layout_of(*entries);
}

// Paths in groups of those added under the same key; groups and paths in the order first added.
struct Groups {
    void add(const Text &key, const Text &path) {
        const auto [known, added] = index.try_emplace(key, groups.size());
        if (added)
            groups.emplace_back();
        groups[known->second].push_back(path);
    }

    std::vector<std::vector<Text>> groups;
    std::unordered_map<Text, size_t> index;
};

// What an item is compared by, a chunk at a time: a file's bytes; a folder's layout and then the
// bytes of its files in path order. Two items are equal when all their chunks are.
class Content {
public:
    explicit Content(const Text &path) {
        const Info info = info_of(path);
        if (!info.directory()) {
            files.emplace_back(path, info.size);
            return;
        }
        const auto entries = walk(path);
        if (!entries)
            throw Failure::value("Folder cannot be compared: " + name_of(path));
        chunk = layout_of(*entries);
        for (const Entry &entry : *entries)
            if (entry.size != FOLDER)
                files.emplace_back(item_path(path, entry.relative), entry.size);
    }

    // The next chunk; empty at the end.
    std::string_view next() {
        if (!started) {
            started = true;
            if (!chunk.empty())
                return chunk;  // a folder's layout
        }
        chunk.resize(CHUNK);
        size_t filled = 0;
        while (filled < CHUNK && current < files.size()) {
            const auto &[path, size] = files[current];
            if (!file) {
                file.emplace(path, true);
                taken = 0;
            }
            const size_t count = file->read(chunk.data() + filled, CHUNK - filled);
            filled += count, taken += count;
            if (count)
                continue;
            // A file ends where its listed size says, so the files of equal items stay in step.
            if (taken != size)
                throw Failure::value("File changed while it was compared: " + path);
            file.reset();
            ++current;
        }
        return std::string_view(chunk.data(), filled);
    }

private:
    std::vector<std::pair<Text, long long>> files;  // each file to read, with its listed size
    size_t current = 0;                             // the file being read
    std::optional<Reader> file;
    long long taken = 0;                            // bytes read of it
    Text chunk;
    bool started = false;
};

#ifdef __linux__
// For large pairs the scanner can compare the cached pages directly. Pass only the two
// descriptors, never filenames. Older scanners and filesystems without mapping support
// fall back to the same buffered comparison, at the same offsets.
std::optional<bool> compare_open(const Text &scanner, const Reader &left, const Reader &right, const Info &a, const Info &b,
                                 const Cancelled &cancelled, const IdleWork &idle) {
    const int x = left.descriptor(), y = right.descriptor();
    if (x < 3 || y < 3)
        return std::nullopt;
    Program worker;
    worker.setStandardErrorFile(QProcess::nullDevice());
    worker.setChildProcessModifier([x, y] {
        if (::fcntl(x, F_SETFD, 0) < 0 || ::fcntl(y, F_SETFD, 0) < 0)
            ::_exit(1);
    });
    worker.start(QString::fromStdString(scanner),
                 {QStringLiteral("--compare-open"), QString::number(x), QString::number(y), QString::number(a.size),
                  QString::number(a.device), QString::number(a.inode), QString::number(b.device), QString::number(b.inode)});
    if (!worker.waitForStarted())
        return std::nullopt;
    bool pending = idle && a.size >= 1024LL * 1024 * 1024;
    while (!worker.waitForFinished(pending ? 1 : 10)) {
        if (cancelled && cancelled())
            throw Interrupted("File verification stopped");
        if (worker.state() == QProcess::NotRunning || worker.error() != QProcess::Timedout)
            return std::nullopt;
        if (pending)
            pending = idle();
    }
    if (cancelled && cancelled())
        throw Interrupted("File verification stopped");
    if (worker.exitStatus() != QProcess::NormalExit || worker.exitCode())
        return std::nullopt;
    const QByteArray reply = worker.readAllStandardOutput();
    if (reply == "equal\n" || reply == "different\n")
        return reply == "equal\n";
    return std::nullopt;
}
#endif

// Compare a pair of files with two reusable buffers. Folder pairs use Content instead.
std::optional<bool> equal_files(const Text &first, const Text &second, const Cancelled &cancelled,
                                [[maybe_unused]] const Text &scanner, [[maybe_unused]] const IdleWork &idle) {
    Info a, b;
    if (!find(first, a, false) || !find(second, b, false))
        return false;
    if (a.directory() && b.directory())
        return std::nullopt;
    if (!a.regular() || !b.regular() || a.size <= 0 || a.size != b.size)
        return false;

    Reader left(first, true), right(second, true);
    const size_t capacity = static_cast<size_t>(std::min<long long>(a.size, CHUNK));
    Text one(capacity, '\0'), two(capacity, '\0');
    const auto same_chunk = [&](size_t size) {
        if (cancelled && cancelled())
            throw Interrupted("File verification stopped");
        if (left.read_fully(one.data(), size) != size || right.read_fully(two.data(), size) != size)
            throw Failure::io("Short read during file comparison");
        return one.compare(0, size, two, 0, size) == 0;
    };
    if (!same_chunk(capacity))
        return false;
    const auto unchanged = [&] {
        Info current;
        return find(first, current, false) && identity(current) == identity(a) &&
               find(second, current, false) && identity(current) == identity(b);
    };
    long long remaining = a.size - capacity;
    // Large files often share a header. Check the tail early, then every byte in between.
    if (a.size >= CHECK_TAIL) {
        left.seek(a.size - CHUNK);
        right.seek(b.size - CHUNK);
        if (!same_chunk(CHUNK))
            return false;
        remaining -= CHUNK;
#ifdef __linux__
        // Starting a separate process only pays off on large files that match at both ends.
        if (!scanner.empty() && a.size >= 128LL * 1024 * 1024) {
            const auto compared = compare_open(scanner, left, right, a, b, cancelled, idle);
            if (!unchanged())
                return false;
            if (compared)
                return *compared;
        }
#endif
        left.seek(CHUNK);
        right.seek(CHUNK);
    }
    while (remaining > 0) {
        const size_t size = static_cast<size_t>(std::min<long long>(remaining, CHUNK));
        if (!same_chunk(size))
            return false;
        remaining -= size;
    }
    return unchanged();
}

// equal_items by hash: each item is read on its own, so any number of them can be compared.
std::vector<std::vector<Text>> equal_by_hash(const std::vector<Text> &alike, const Cancelled &cancelled) {
    Groups by_hash;
    for (const Text &path : alike) {
        try {
            by_hash.add(content_hash(path, cancelled), path);
        } catch (const Failure &failure) {
            log(Level::Debug, LOG, "Item could not be compared: " + path + ": " + failure.text());
        }
    }
    std::vector<std::vector<Text>> equal;
    for (std::vector<Text> &same : by_hash.groups)
        if (same.size() > 1)
            equal.push_back(std::move(same));
    return equal;
}

// Restore a duplicate folder, copying each directory's metadata after its children.
void copy_tree(const Text &source, const Text &destination) {
    make_folder(destination);
    for (const auto &[name, info] : list_entries(source)) {
        if (info.directory())
            copy_tree(joined(source, name), joined(destination, name));
        else
            copy_file(joined(source, name), joined(destination, name));
    }
    copy_facts(source, destination);
}

}  // namespace

Text content_hash(const Text &path, const Cancelled &cancelled, bool for_trash) {
    if (!is_folder(path))
        return file_hash(path, cancelled);
    const auto entries = walk(path, for_trash ? finished : nullptr);
    if (!entries)
        throw Failure::value("Folder cannot be compared: " + name_of(path));
    Sha256 digest;
    const auto add = [&](const Text &part) {
        digest.update(part);
        digest.update("\0", 1);
    };
    for (const Entry &entry : *entries) {
        add(entry.relative);
        add(entry.size == FOLDER ? "folder" : file_hash(item_path(path, entry.relative), cancelled));
    }
    return digest.hexdigest();
}

std::vector<std::vector<Text>> equal_items(const std::vector<Text> &alike, const Cancelled &cancelled, const Text &scanner,
                                          const IdleWork &idle) {
    if (alike.size() == 2) {
        if (const auto same = equal_files(alike[0], alike[1], cancelled, scanner, idle)) {
            if (*same)
                return {alike};
            return {};
        }
    }
    if (alike.size() > SIDE_BY_SIDE)
        return equal_by_hash(alike, cancelled);
    std::vector<std::optional<Content>> contents(alike.size());
    // An item's next chunk, or nothing once the item cannot be read.
    const auto next_chunk = [&](size_t item) -> std::optional<std::string_view> {
        try {
            if (!contents[item])
                contents[item].emplace(alike[item]);
            return contents[item]->next();
        } catch (const Failure &failure) {
            log(Level::Debug, LOG, "Item could not be compared: " + alike[item] + ": " + failure.text());
            return std::nullopt;
        }
    };
    // Items, by their place in alike, in groups: those equal as far as they are read, and those
    // equal to their end.
    std::vector<std::vector<size_t>> reading(1, std::vector<size_t>(alike.size())), equal;
    std::iota(reading.front().begin(), reading.front().end(), size_t(0));
    while (!reading.empty()) {
        if (cancelled && cancelled())
            throw Interrupted("File verification stopped");
        std::vector<std::vector<size_t>> still_equal;
        for (const std::vector<size_t> &group : reading) {
            // The items of the group by their next chunk.
            std::vector<std::pair<std::string_view, std::vector<size_t>>> parts;
            for (const size_t item : group) {
                const std::optional<std::string_view> chunk = next_chunk(item);
                if (!chunk)
                    continue;
                const auto same = std::find_if(parts.begin(), parts.end(), [&](const auto &part) { return part.first == *chunk; });
                if (same == parts.end())
                    parts.push_back({*chunk, {item}});
                else
                    same->second.push_back(item);
            }
            // An item that differs from every other is read no further; items that end together
            // are equal.
            for (auto &[chunk, items] : parts)
                if (items.size() > 1)
                    (chunk.empty() ? equal : still_equal).push_back(std::move(items));
        }
        reading = std::move(still_equal);
    }
    std::sort(equal.begin(), equal.end());  // by the first item of each group
    std::vector<std::vector<Text>> groups;
    for (const std::vector<size_t> &items : equal) {
        groups.emplace_back();
        for (const size_t item : items)
            groups.back().push_back(alike[item]);
    }
    return groups;
}

std::vector<std::pair<Text, Text>> find_duplicates(const std::vector<Text> &paths, const Cancelled &cancelled,
                                                   const EqualItems &equal, const Included &include) {
    const Included eligible = [&](const Text &path) { return finished(path) && (!include || include(path)); };
    Groups by_shape;
    for (const Text &path : paths) {
        try {
            const Text found = shape(path, eligible);
            if (!found.empty())
                by_shape.add(found, path);
        } catch (const Failure &) {
            // An item that cannot be read is not compared.
        }
    }
    std::vector<std::pair<Text, Text>> duplicates;
    for (const std::vector<Text> &alike : by_shape.groups) {
        if (alike.size() < 2)
            continue;
        std::vector<std::vector<Text>> groups;
        try {
            groups = equal ? equal(alike, cancelled) : equal_items(alike, cancelled);
        } catch (const Failure &failure) {
            log(Level::Debug, LOG, "Items could not be compared: " + failure.text());
        }
        for (const std::vector<Text> &same : groups) {
            const Text &kept = *std::min_element(same.begin(), same.end(), [](const Text &first, const Text &second) {
                const Text one = name_of(first), other = name_of(second);
                return std::pair(length(one), one) < std::pair(length(other), other);
            });
            for (const Text &path : same)
                if (path != kept)
                    duplicates.emplace_back(path, kept);
        }
    }
    return duplicates;
}

void move_to_trash(const Text &path) {
#ifdef __APPLE__
    if (has_mac_metadata(path))
        throw Failure::value("The duplicate has Mac metadata that cannot be restored from the other copy.");
#endif
    if (!QFile::moveToTrash(QString::fromStdString(path)) || exists(path))
        throw Failure::io("Could not move to the Trash: " + name_of(path));
}

void restore_copy(const Text &kept, const Text &original) {
    if (is_folder(kept))
        copy_tree(kept, original);
    else
        copy_file(kept, original);
}
