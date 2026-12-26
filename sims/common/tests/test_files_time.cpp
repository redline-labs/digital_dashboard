#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include "common/files.h"
#include "common/time.h"
#include "mctest/test.h"

namespace {

using namespace sim::common;

constexpr uint64_t kLast = std::numeric_limits<uint64_t>::max();

static_assert(to_seconds(80'000'000, 80'000'000) == 1.0);
static_assert(to_ticks(1.0, 80'000'000) == 80'000'000);
static_assert(to_ticks(0.4, 1) == 0 && to_ticks(0.5, 1) == 1 && to_ticks(1.5, 1) == 2);  // the nearest
static_assert(to_ticks(to_seconds(123'456'789, 666'666'666), 666'666'666) == 123'456'789);
static_assert(to_ticks(-1.0, 1000) == 0);
static_assert(later(5, 7) == 12 && later(5, kLast) == kLast && later(kLast, 1) == kLast && later(0, kLast) == kLast);
static_assert(to_ticks(1e300, 1000) == kLast);
static_assert(to_ticks(std::numeric_limits<double>::infinity(), 1000) == kLast);

struct Dir {
    std::filesystem::path path = std::filesystem::temp_directory_path() / "sim_common_test_files_time";
    Dir() {
        std::filesystem::remove_all(path);
        std::filesystem::create_directories(path);
    }
    ~Dir() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

bool refused(const std::filesystem::path& path) {
    try {
        static_cast<void>(read_file(path));
    } catch (const std::runtime_error& e) {
        return std::string(e.what()).find(path.string()) != std::string::npos;
    }
    return false;
}

}  // namespace

TEST(files_every_byte_comes_back) {
    const Dir dir;
    std::string bytes;
    for (size_t i = 0; i < 150'001; i++) {  // more than two of the reader's chunks, and a part
        bytes.push_back(char(i * 7 + i / 256));
    }
    std::ofstream(dir.path / "a.bin", std::ios::binary) << bytes;
    CHECK(read_text_file(dir.path / "a.bin") == bytes);
    CHECK(read_file(dir.path / "a.bin") == std::vector<uint8_t>(bytes.begin(), bytes.end()));
}

TEST(files_an_empty_file_is_empty) {
    const Dir dir;
    std::ofstream(dir.path / "empty");
    CHECK(read_file(dir.path / "empty").empty());
}

TEST(files_what_cannot_be_read_is_refused_by_name) {
    const Dir dir;
    CHECK(refused(dir.path / "none"));
    CHECK(refused(dir.path));
}

TEST(time_that_is_not_a_number_is_the_start) {
    CHECK_EQ(to_ticks(std::numeric_limits<double>::quiet_NaN(), 1000), uint64_t{0});
}
