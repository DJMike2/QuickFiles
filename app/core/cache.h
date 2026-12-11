// A small local key-value cache for what was already read from files or asked of the model.
#pragma once

#include "json.h"

class LocalCache {
public:
    // Without a path nothing is kept.
    explicit LocalCache(Text path = "") : path(std::move(path)) {}
    // The value kept under the key; null when there is none.
    Json get(const Text &key) const;
    void put(const Text &key, const Json &value) const;

private:
    Text path;
};

// Close every cache file once an operation ends, so nothing stays open between operations.
void close_caches();
// The key for what was made from these values, an array.
Text cache_key(const Json &values);
