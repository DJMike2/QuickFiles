// Work on several items at once.
#pragma once

#include "core.h"

#include <algorithm>
#include <atomic>
#include <thread>

// work(index) for every index below a count, on that many threads. When one fails, those not yet
// started are left, and the error of the first that failed is thrown.
template <typename Work> void each_in_parallel(size_t count, int threads, Work work) {
    std::vector<std::exception_ptr> errors(count);
    std::atomic<size_t> next{0};
    std::atomic<bool> failed{false};
    const auto run = [&] {
        for (size_t index; !failed && (index = next++) < count;) {
            try {
                work(index);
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
        for (size_t extra = 1; extra < std::min<size_t>(std::max(threads, 1), count); ++extra)
            pool.threads.emplace_back(run);
        run();
    }
    for (const std::exception_ptr &error : errors)
        if (error)
            std::rethrow_exception(error);
}

// work(item) for every item, as a thread pool's map: the results in the order of the items.
template <typename Item, typename Work> auto in_parallel(const std::vector<Item> &items, int threads, Work work) {
    using Result = decltype(work(items.front()));
    std::vector<std::optional<Result>> results(items.size());
    each_in_parallel(items.size(), threads, [&](size_t index) { results[index] = work(items[index]); });
    std::vector<Result> ordered;
    for (std::optional<Result> &result : results)
        ordered.push_back(std::move(*result));
    return ordered;
}
