// What run() makes of a test that throws.
#include <array>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "mctest/test.h"

namespace {
// run() over these tests alone, within a test; the failures they count are taken back.
int run_alone(std::vector<mctest::Case> tests) {
    const int failures = std::exchange(mctest::failures(), 0);
    std::swap(mctest::cases(), tests);
    std::string program = "run_alone";
    std::array<char*, 2> arguments{program.data(), nullptr};
    const int status = mctest::run(1, arguments.data());
    std::swap(mctest::cases(), tests);
    mctest::failures() = failures;
    return status;
}
}  // namespace

TEST(an_exception_fails_its_own_test_and_the_next_one_runs) {
    bool next_ran = false;
    const auto next = [&next_ran] { next_ran = true; };

    CHECK_EQ(run_alone({{"throws_an_exception", [] { throw std::runtime_error("no such file"); }}, {"next", next}}), 1);
    CHECK(next_ran);

    next_ran = false;
    CHECK_EQ(run_alone({{"throws_a_number", [] { throw 1; }}, {"next", next}}), 1);
    CHECK(next_ran);

    CHECK_EQ(run_alone({{"next", next}}), 0);
}
