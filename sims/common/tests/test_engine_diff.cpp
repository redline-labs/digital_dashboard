// The frame of the engine_diff tools: what it exits with, and that every case is run once from its own seed.
#include <array>
#include <set>
#include <stdexcept>

#include "common/engine_diff.h"
#include "mctest/test.h"

using namespace sim::common;

namespace {

constexpr std::array<std::string_view, 3> kEngines{"block", "jit", "broken"};
using Run = decltype(EngineDiffTool::run);

int run(Run run_case, std::vector<const char*> arguments, bool has_jit = true) {
    const EngineDiffTool tool{
        .name = "x_engine_diff", .engines = kEngines, .host_has_jit = has_jit, .slices = 7, .run = std::move(run_case)};
    return run_engine_diff(tool, arguments);
}
const Run kAgree = [](const EngineDiffCase&, EngineDiffTotals&) { return std::nullopt; };

}  // namespace

TEST(every_case_runs_once_from_its_own_seed) {
    std::mutex mutex;
    std::multiset<uint64_t> seeds;
    const Run note = [&](const EngineDiffCase& c, EngineDiffTotals&) -> std::optional<std::string> {
        const std::scoped_lock lock(mutex);
        seeds.insert(c.seed);
        return c.slices == 7 && c.engine == "block" ? std::nullopt : std::optional<std::string>("wrong case");
    };
    CHECK_EQ(run(note, {"--engine", "block", "--cases", "100", "--seed", "40", "--threads", "5"}), 0);
    CHECK_EQ(seeds.size(), 100u);
    CHECK_EQ(std::set<uint64_t>(seeds.begin(), seeds.end()).size(), 100u);
    CHECK(*seeds.begin() == 40 && *seeds.rbegin() == 139);
}

TEST(one_difference_fails_and_so_does_a_case_that_throws) {
    const Run one = [](const EngineDiffCase& c, EngineDiffTotals&) {
        return c.seed == 57 ? std::optional<std::string>("r1") : std::nullopt;
    };
    CHECK_EQ(run(one, {"--engine", "jit", "--cases", "100"}), 1);
    CHECK_EQ(run(one, {"--engine", "jit", "--cases", "50"}), 0);
    const Run throws = [](const EngineDiffCase&, EngineDiffTotals&) -> std::optional<std::string> {
        throw std::runtime_error("no");
    };
    CHECK_EQ(run(throws, {"--engine", "block", "--cases", "3"}), 1);
}

TEST(a_broken_engine_must_be_caught) {
    CHECK_EQ(run(kAgree, {"--engine", "broken"}), 1);
    const Run some = [](const EngineDiffCase& c, EngineDiffTotals&) {
        return c.seed % 10 == 0 ? std::optional<std::string>("r1") : std::nullopt;
    };
    CHECK_EQ(run(some, {"--engine", "broken"}), 0);
}

TEST(a_host_without_a_jit_skips_only_the_jit) {
    CHECK_EQ(run(kAgree, {"--engine", "jit"}, false), PROJECT_TEST_SKIP_CODE);
    CHECK_EQ(run(kAgree, {"--engine", "block"}, false), 0);
}

TEST(what_makes_no_sense_is_usage_and_never_agreement) {
    for (const std::vector<const char*>& arguments : std::vector<std::vector<const char*>>{
             {},
             {"--cases", "5"},
             {"--engine"},
             {"--engine", ""},
             {"--engine", "interpreter"},
             {"--engine", "block", "--cases"},
             {"--engine", "block", "--cases", "0"},
             {"--engine", "block", "--cases", "-1"},
             {"--engine", "block", "--cases", "5x"},
             {"--engine", "block", "--cases", ""},
             {"--engine", "block", "--seed", "99999999999999999999999"},
             {"--engine", "block", "--slices", "0"},
             {"--engine", "block", "--threads", "0"},
             {"--engine", "block", "--threads", "99999999"},
             {"--engine", "block", "--engine-diff"},
             {"--engine", "block", "--fast", "1"},
         }) {
        CHECK_EQ(run(kAgree, arguments), 2);
    }
}

TEST(totals_add_up_by_name) {
    EngineDiffTotals totals;
    CHECK_EQ(totals.text(), "");
    totals.add("cycles", 5);
    totals.add("traces", 1);
    totals.add("cycles", 7);
    CHECK_EQ(totals.text(), ", 12 cycles, 1 traces");
}
