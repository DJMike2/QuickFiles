// A dict and a Counter as Python keeps them, in the order their keys were first given, and a sort
// by a key as Python does it.
#pragma once

#include "core.h"

#include <algorithm>
#include <list>
#include <map>

// sorted(items, key=key): each key is made once, and items with equal keys keep their order.
template <typename Item, typename Key> void sort_by(std::vector<Item> &items, Key key) {
    std::vector<std::pair<decltype(key(items.front())), Item>> keyed;
    for (Item &item : items)
        keyed.emplace_back(key(item), std::move(item));
    std::stable_sort(keyed.begin(), keyed.end(), [](const auto &one, const auto &other) { return one.first < other.first; });
    for (size_t index = 0; index < items.size(); ++index)
        items[index] = std::move(keyed[index].second);
}

template <typename Key, typename Value> class Ordered {
public:
    using Items = std::list<std::pair<Key, Value>>;

    Ordered() = default;
    Ordered(Ordered &&) = default;
    Ordered &operator=(Ordered &&) = default;

    // dict[key], made empty at the end when the key is new.
    Value &operator[](const Key &key) {
        const auto known = index.find(key);
        if (known != index.end())
            return known->second->second;
        items.emplace_back(key, Value());
        index.emplace(key, std::prev(items.end()));
        return items.back().second;
    }
    // The value of a key, or nothing.
    Value *find(const Key &key) {
        const auto known = index.find(key);
        return known == index.end() ? nullptr : &known->second->second;
    }
    const Value *find(const Key &key) const {
        const auto known = index.find(key);
        return known == index.end() ? nullptr : &known->second->second;
    }
    bool count(const Key &key) const { return index.count(key) > 0; }
    void erase(const Key &key) {
        const auto known = index.find(key);
        if (known == index.end())
            return;
        items.erase(known->second);
        index.erase(known);
    }
    size_t size() const { return items.size(); }
    bool empty() const { return items.empty(); }
    typename Items::iterator begin() { return items.begin(); }
    typename Items::iterator end() { return items.end(); }
    typename Items::const_iterator begin() const { return items.begin(); }
    typename Items::const_iterator end() const { return items.end(); }

private:
    Items items;
    std::map<Key, typename Items::iterator> index;
};

template <typename Value> class Counter {
public:
    void add(const Value &value, long long count = 1) { counts[value] += count; }
    long long of(const Value &value) const {
        const long long *count = counts.find(value);
        return count ? *count : 0;
    }
    long long total() const {
        long long sum = 0;
        for (const auto &[value, count] : counts)
            sum += count;
        return sum;
    }
    bool empty() const { return counts.empty(); }
    // most_common(limit): the highest counts first, equal counts in the order first counted.
    std::vector<std::pair<Value, long long>> most_common(size_t limit = NONE) const {
        std::vector<std::pair<Value, long long>> sorted(counts.begin(), counts.end());
        std::stable_sort(sorted.begin(), sorted.end(), [](const auto &one, const auto &other) { return one.second > other.second; });
        if (sorted.size() > limit)
            sorted.resize(limit);
        return sorted;
    }
    auto begin() const { return counts.begin(); }
    auto end() const { return counts.end(); }

private:
    Ordered<Value, long long> counts;
};
