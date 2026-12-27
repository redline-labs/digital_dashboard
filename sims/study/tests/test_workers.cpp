// What the study asks of its workers, without a program behind it: each question once, and none before those it is to
// wait for.
#include <atomic>
#include <cstddef>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "../src/workers.h"
#include "mctest/test.h"

using namespace sim;
using study::Worker;
using study::Workers;

namespace {

struct Nothing final : decompile::Program {
    const decompile::Language& language() const override {
        static constexpr decompile::Language kNone{};
        return kNone;
    }
    bool read(uint32_t, std::span<uint8_t>) const override { return false; }
    Instruction instruction(uint32_t) override { return {}; }
    std::unique_ptr<Program> clone() const override { return std::make_unique<Nothing>(); }
};
const Nothing kNothing;

Workers workers(unsigned threads) {
    return {kNothing, [](decompile::Program&) { return nullptr; }, threads};
}

}  // namespace

TEST(each_is_asked_once) {
    for (const unsigned threads : {1u, 7u, 0u}) {
        for (const size_t count : {size_t(0), size_t(1), size_t(500)}) {
            std::vector<std::atomic<int>> asked(count);
            workers(threads).each(count, [&](Worker&, size_t k) { asked.at(k)++; });
            for (const auto& times : asked) {
                CHECK_EQ(times.load(), 1);
            }
        }
    }
}

TEST(none_before_those_it_waits_for) {
    constexpr size_t kCount = 600;
    std::vector<std::vector<size_t>> after(kCount);
    for (size_t k = 1; k < kCount; k++) {
        after[k] = k % 3 == 0 ? std::vector<size_t>{k - 1, k / 2} : std::vector<size_t>{k / 7};
    }
    after[3] = {2, 1};
    std::vector<std::atomic<bool>> done(kCount);
    std::atomic<int> early = 0;
    workers(16).in_order(after, [&](Worker&, size_t k) {
        for (const size_t needed : after[k]) {
            early += done[needed] ? 0 : 1;
        }
        std::this_thread::yield();
        done[k] = true;
    });
    CHECK_EQ(early.load(), 0);
}

TEST(what_one_throws_ends_all) {
    for (const unsigned threads : {1u, 8u}) {
        std::atomic<int> asked = 0;
        std::string said;
        try {
            workers(threads).each(10'000, [&](Worker&, size_t k) {
                asked++;
                if (k == 3) {
                    throw std::runtime_error("the third");
                }
            });
        } catch (const std::runtime_error& e) {
            said = e.what();
        }
        CHECK_EQ(said, std::string("the third"));
        CHECK(asked.load() < 10'000);
    }
}

TEST(a_thread_keeps_its_program) {
    Workers w = workers(4);
    std::mutex mutex;
    std::set<const decompile::Program*> programs;
    for (int again = 0; again < 2; again++) {
        w.each(300, [&](Worker& worker, size_t) {
            const std::scoped_lock lock(mutex);
            programs.insert(worker.program.get());
        });
    }
    CHECK(!programs.contains(nullptr) && !programs.contains(&kNothing) && programs.size() <= 4);
}
