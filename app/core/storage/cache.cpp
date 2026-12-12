#include "storage/cache.h"

#include "filesystem/files.h"
#include "filesystem/hash.h"
#include "storage/database.h"

#include <map>
#include <mutex>

namespace {

constexpr const char *LOG = "app.core.cache";

// One open connection per cache file, shared by every thread. Opening and closing one for each
// entry made SQLite flush the file to disk every time.
struct Opened {
    explicit Opened(const Text &path) : database(path) {}
    Database database;
    std::mutex lock;
};
std::map<Text, std::shared_ptr<Opened>> open_caches;
std::mutex open_lock;

std::shared_ptr<Opened> connect(const Text &path) {
    const std::lock_guard<std::mutex> lock(open_lock);
    const auto known = open_caches.find(path);
    if (known != open_caches.end())
        return known->second;
    make_folders(parent_of(path));
    const auto opened = std::make_shared<Opened>(path);
    // A lost cache entry is only asked again, so a write does not wait for the disk.
    opened->database.script("PRAGMA journal_mode=WAL; PRAGMA synchronous=NORMAL;"
                            "CREATE TABLE IF NOT EXISTS evidence (key TEXT PRIMARY KEY, value TEXT NOT NULL)");
    return open_caches[path] = opened;
}

// Drop a connection that failed, so the next request opens a new one.
void forget(const Text &path, const std::shared_ptr<Opened> &opened) {
    {
        const std::lock_guard<std::mutex> lock(open_lock);
        const auto known = open_caches.find(path);
        if (known != open_caches.end() && known->second == opened)
            open_caches.erase(known);
    }
    const std::lock_guard<std::mutex> lock(opened->lock);
    opened->database.close();
}

std::vector<Row> run(const Text &path, const char *statement, const std::vector<Value> &parameters) {
    for (bool last = false;; last = true) {
        const std::shared_ptr<Opened> opened = connect(path);
        try {
            const std::lock_guard<std::mutex> lock(opened->lock);
            return opened->database.run(statement, parameters);
        } catch (const DatabaseError &) {
            // close_caches may close a connection between finding it and using it.
            forget(path, opened);
            if (last)
                throw;
        }
    }
}

}  // namespace

Json LocalCache::get(const Text &key) const {
    if (path.empty())
        return {};
    std::vector<Row> rows;
    const auto unreadable = [&](const Text &error) {
        log(Level::Warning, LOG, "Organizer cache could not be read: " + path + ": " + error);
        return Json();
    };
    try {
        rows = run(path, "SELECT value FROM evidence WHERE key=?", {key});
    } catch (const DatabaseError &error) {
        return unreadable(error.message);
    } catch (const Failure &failure) {
        return unreadable(failure.text());
    }
    const Text *value = rows.empty() ? nullptr : std::get_if<Text>(&rows[0][0]);
    try {
        return value ? Json::parse(*value) : Json();
    } catch (const Failure &) {
        return {};
    }
}

void LocalCache::put(const Text &key, const Json &value) const {
    if (path.empty())
        return;
    const auto unwritable = [&](const Text &error) {
        log(Level::Warning, LOG, "Organizer cache could not be written: " + path + ": " + error);
    };
    try {
        run(path, "INSERT OR REPLACE INTO evidence VALUES (?,?)", {key, value.dump(false)});
    } catch (const DatabaseError &error) {
        unwritable(error.message);
    } catch (const Failure &failure) {
        unwritable(failure.text());
    }
}

void close_caches() {
    std::map<Text, std::shared_ptr<Opened>> opened;
    {
        const std::lock_guard<std::mutex> lock(open_lock);
        opened.swap(open_caches);
    }
    for (const auto &[path, cache] : opened) {
        const std::lock_guard<std::mutex> lock(cache->lock);
        cache->database.close();
    }
}

Text cache_key(const Json &values) {
    return sha256(values.dump(false, true));
}
