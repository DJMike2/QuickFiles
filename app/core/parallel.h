// Work on several items at once.
#pragma once

#include "core.h"

#include <algorithm>
#include <atomic>
#include <thread>

// work(item) for every item on that many threads, as a thread pool's map: the results in the order
// of the items. When one fails, the items not yet started are left, and its error is thrown.
template <typename Item, typename Work> auto in_parallel(const std::vector<Item> &items, int threads, Work work) {
    using Result = decltype(work(items.front()));
    std::vector<std::optional<Result>> results(items.size());
    std::vector<std::exception_ptr> errors(items.size());
    std::atomic<size_t> next{0};
    std::atomic<bool> failed{false};
    const auto run = [&] {
        for (size_t index; !failed && (index = next++) < items.size();) {
            try {
                results[index] = work(items[index]);
            } catch (...) {
                errors[index] = std::current_exception();
                failed = true;
            }
        }
    };
    {
        // The calling thread works too; the others are joined before anything is read.
        struct Pool {
            std::vector<std::thread> threads;
            ~Pool() {
                for (std::thread &thread : threads)
                    thread.join();
            }
        } pool;
        for (size_t extra = 1; extra < std::min<size_t>(std::max(threads, 1), items.size()); ++extra)
            pool.threads.emplace_back(run);
        run();
    }
    for (const std::exception_ptr &error : errors)
        if (error)
            std::rethrow_exception(error);
    std::vector<Result> ordered;
    for (std::optional<Result> &result : results)
        ordered.push_back(std::move(*result));
    return ordered;
}
