#include "workers.h"

#include <algorithm>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <queue>
#include <thread>
#include <utility>

namespace sim::study {

namespace {
// A thread with a decompiler to set up first is not worth it for fewer.
constexpr size_t kForEach = 16;
// The decompiler is all pointers to follow: more threads wait for the memory, and take more of it.
constexpr unsigned kMostThreads = 32;
}  // namespace

Workers::Workers(const decompile::Program& program, Declare declare, unsigned most)
    : program_(program), declare_(std::move(declare)),
      workers_(std::clamp(most != 0 ? most : std::thread::hardware_concurrency(), 1u, kMostThreads)) {}

void Workers::in_order(const std::vector<std::vector<size_t>>& after, const Ask& ask) {
    const size_t count = after.size();
    std::vector<std::vector<size_t>> before(count);
    std::vector<size_t> waits(count);
    std::priority_queue<size_t, std::vector<size_t>, std::greater<>> ready;
    for (size_t k = 0; k < count; k++) {
        waits[k] = after[k].size();
        for (const size_t needed : after[k]) {
            before.at(needed).push_back(k);
        }
        if (waits[k] == 0) {
            ready.push(k);
        }
    }
    std::mutex mutex;
    std::condition_variable changed;
    size_t done = 0;
    std::exception_ptr failure;
    const auto work = [&](Worker& worker) {
        std::unique_lock lock(mutex);
        while (true) {
            changed.wait(lock, [&] { return !ready.empty() || done == count || failure; });
            if (done == count || failure) {
                return;
            }
            const size_t k = ready.top();
            ready.pop();
            lock.unlock();
            std::exception_ptr thrown;
            try {
                if (!worker.program) {
                    worker.program = program_.clone();
                    worker.decompiler = declare_(*worker.program);
                }
                ask(worker, k);
            } catch (...) {
                thrown = std::current_exception();
            }
            lock.lock();
            if (thrown) {
                failure = thrown;
            }
            done++;
            for (const size_t next : before[k]) {
                if (--waits[next] == 0) {
                    ready.push(next);
                }
            }
            changed.notify_all();
        }
    };
    {
        const size_t threads = std::min(workers_.size(), 1 + count / kForEach);
        std::vector<std::jthread> others;
        for (size_t k = 1; k < threads; k++) {
            others.emplace_back([&work, &worker = workers_[k]] { work(worker); });
        }
        work(workers_.front());
    }
    if (failure) {
        std::rethrow_exception(failure);
    }
}

}  // namespace sim::study
