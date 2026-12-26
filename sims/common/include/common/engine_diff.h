// The frame of every core's engine_diff: random programs on the interpreter and on another engine, which must agree. A
// core brings what a case is; the options, the threads, the seeds, the report and the exit code are here.
//
//   CORE_engine_diff --engine ENGINE [--cases N] [--seed S] [--slices K] [--threads T]
//
// Case n is made from seed S + n alone, so `--seed` with the number a difference is reported with and `--cases 1` is that
// case again, whichever engine it is.
//
// `broken` is an engine a core has wrong on purpose: it must be caught, or a check that cannot fail would prove nothing.
#pragma once

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace sim::common {

// What the cases did, added up by name: a run that compared nothing should look like one.
class EngineDiffTotals {
   public:
    void add(std::string_view what, uint64_t count) {
        const std::scoped_lock lock(mutex_);
        const auto it = std::ranges::find(counts_, what, &Count::first);
        if (it == counts_.end()) {
            counts_.emplace_back(what, count);
        } else {
            it->second += count;
        }
    }
    std::string text() const {
        const std::scoped_lock lock(mutex_);
        std::string out;
        for (const auto& [what, count] : counts_) {
            out += ", " + std::to_string(count) + " " + what;
        }
        return out;
    }

   private:
    using Count = std::pair<std::string, uint64_t>;
    mutable std::mutex mutex_;
    std::vector<Count> counts_;
};

struct EngineDiffCase {
    uint64_t seed = 0;
    std::string_view engine;  // one of the tool's
    uint64_t slices = 0;      // how many times to compare
};

struct EngineDiffTool {
    std::string_view name;                      // "avr_engine_diff"
    std::span<const std::string_view> engines;  // "block", "jit", "broken"
    bool host_has_jit = true;
    uint64_t slices = 60;
    // Runs one case, on any thread: what differs, or nothing.
    std::function<std::optional<std::string>(const EngineDiffCase&, EngineDiffTotals&)> run;
};

// The exit code: 0 agreed (or `broken` was caught), 1 not, 2 usage.
inline int run_engine_diff(const EngineDiffTool& tool, std::span<const char* const> arguments) {
    const auto usage = [&tool](const std::string& problem) {
        std::string engines;
        for (const std::string_view e : tool.engines) {
            engines += (engines.empty() ? "" : "|") + std::string(e);
        }
        const std::string name(tool.name);
        std::fprintf(stderr, "%s: %s\nusage: %s --engine %s [--cases N] [--seed S] [--slices K] [--threads T]\n",
                     name.c_str(), problem.c_str(), name.c_str(), engines.c_str());
        return 2;
    };

    std::string_view engine;
    uint64_t cases = 1000;
    uint64_t seed = 1;
    uint64_t slices = tool.slices;
    uint64_t threads = std::clamp(std::thread::hardware_concurrency(), 1u, 8u);
    for (size_t k = 0; k < arguments.size(); k += 2) {
        const std::string option = arguments[k];
        if (k + 1 == arguments.size()) {
            return usage(option + " needs a value");
        }
        const std::string_view value = arguments[k + 1];
        if (option == "--engine") {
            engine = value;
            continue;
        }
        uint64_t* const number = option == "--cases"     ? &cases
                                 : option == "--seed"    ? &seed
                                 : option == "--slices"  ? &slices
                                 : option == "--threads" ? &threads
                                                         : nullptr;
        if (number == nullptr) {
            return usage("there is no " + option);
        }
        const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), *number);
        if (error != std::errc{} || end != value.data() + value.size()) {
            return usage(option + ": not a number: " + std::string(value));
        }
    }
    if (std::ranges::find(tool.engines, engine) == tool.engines.end()) {
        return usage(engine.empty() ? "which engine?" : "there is no engine " + std::string(engine));
    }
    if (cases == 0 || slices == 0 || threads == 0 || threads > 1024) {
        return usage("nothing to compare, or no sensible number of threads");
    }
    const std::string engine_name(engine);
    if (engine == "jit" && !tool.host_has_jit) {
        std::printf("engine-diff jit: not on this host, skipped\n");
        return PROJECT_TEST_SKIP_CODE;
    }

    EngineDiffTotals totals;
    std::atomic<uint64_t> next{0};
    std::atomic<uint64_t> different{0};
    std::mutex mutex;
    std::optional<std::pair<uint64_t, std::string>> first;  // the lowest seed that differs, and how
    const auto work = [&] {
        for (uint64_t c = next++; c < cases; c = next++) {
            std::optional<std::string> difference;
            try {
                difference = tool.run({.seed = seed + c, .engine = engine, .slices = slices}, totals);
            } catch (const std::exception& e) {
                difference = std::string("it threw: ") + e.what();
            }
            if (difference) {
                different++;
                const std::scoped_lock lock(mutex);
                if (!first || c < first->first - seed) {
                    first = {seed + c, std::move(*difference)};
                }
            }
        }
    };
    {
        std::vector<std::jthread> workers;
        for (uint64_t t = 0; t < std::min(threads, cases); t++) {
            workers.emplace_back(work);
        }
    }

    const auto number = [](uint64_t n) { return static_cast<unsigned long long>(n); };
    if (engine == "broken") {
        std::printf("engine-diff broken: caught in %llu of %llu cases\n", number(different), number(cases));
        return different != 0 ? 0 : 1;
    }
    if (first) {
        std::fprintf(stderr, "engine-diff %s: %llu of %llu cases differ, the first with --seed %llu --cases 1:\n%s\n",
                     engine_name.c_str(), number(different), number(cases), number(first->first), first->second.c_str());
        return 1;
    }
    std::printf("engine-diff %s: %llu cases%s: no difference\n", engine_name.c_str(), number(cases), totals.text().c_str());
    return 0;
}
inline int run_engine_diff(const EngineDiffTool& tool, int argc, char** argv) {
    return run_engine_diff(tool, std::span<const char* const>(argv, size_t(argc)).subspan(1));
}

}  // namespace sim::common
