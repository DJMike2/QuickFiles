// Work on several items at once.
#pragma once

#include "core.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <system_error>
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

// Each thread makes its own worker and calls it with successive indices. Results arrive in
// input order. Dropping the queue stops work that has not begun.
template <typename Result> class InOrder {
public:
    template <typename Factory> InOrder(size_t count, int threads, Factory make_worker) : slots(count) {
        const size_t workers = std::min<size_t>(std::max(threads, 1), count);
        pool.reserve(workers);
        for (size_t thread = 0; thread < workers; ++thread) {
            try {
                pool.emplace_back([this, work = make_worker()]() mutable {
                    for (size_t index; (index = claim()) < slots.size();) {
                        Slot &slot = slots[index];
                        try {
                            slot.result = work(index);
                        } catch (...) {
                            slot.error = std::current_exception();
                        }
                        const std::lock_guard<std::mutex> guard(lock);
                        slot.done = true;
                        ready.notify_all();
                    }
                });
            } catch (const std::system_error &) {
                if (pool.empty())
                    throw;
                break;  // The running threads can finish the queue.
            }
        }
    }
    ~InOrder() {
        {
            const std::lock_guard<std::mutex> guard(lock);
            begun = slots.size();
        }
        for (std::thread &thread : pool)
            thread.join();
    }
    InOrder(const InOrder &) = delete;
    InOrder &operator=(const InOrder &) = delete;

    // The next result, or the error its work ended with.
    Result next() {
        Slot &slot = slots[taken++];
        {
            std::unique_lock<std::mutex> guard(lock);
            ready.wait(guard, [&] { return slot.done; });
        }
        if (slot.error)
            std::rethrow_exception(slot.error);
        return std::move(*slot.result);
    }

private:
    struct Slot {
        std::optional<Result> result;
        std::exception_ptr error;
        bool done = false;
    };

    // The next index no thread has begun; the count when none is left.
    size_t claim() {
        const std::lock_guard<std::mutex> guard(lock);
        return begun < slots.size() ? begun++ : slots.size();
    }

    std::vector<Slot> slots;
    std::mutex lock;
    std::condition_variable ready;
    size_t begun = 0, taken = 0;
    std::vector<std::thread> pool;
};
