// `sim study bd992` as the command line runs it, on a .timg whose application is three functions written here: one that
// starts at the entry, one that it calls, and one, of Thumb instructions, that only a pointer leads to.
#include <unistd.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "bd992/board/bd992.h"
#include "bd992/verbs.h"
#include "cli/program.h"
#include "mctest/test.h"
#include "timg/synthetic.h"

using namespace sim;
using json = nlohmann::json;
namespace fs = std::filesystem;
namespace synthetic = sim::firmware::timg::synthetic;

namespace {

struct Scratch {
    fs::path dir = fs::temp_directory_path() / ("bd992_study_" + std::to_string(::getpid()));
    Scratch() {
        fs::create_directories(dir);
    }
    ~Scratch() {
        std::error_code ignored;
        fs::remove_all(dir, ignored);
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
};

std::vector<uint8_t> timg() {
    synthetic::Parts parts;
    parts.app.resize(0x1000);
    const auto put = [&parts](size_t at, uint32_t word) { synthetic::le32(parts.app, at, word); };
    put(0x840, 0xE92D4010);  // push {r4, lr}
    put(0x844, 0xEB00000D);  // bl 100880h
    put(0x848, 0xE8BD8010);  // pop {r4, pc}
    put(0x880, 0xE0800001);  // add r0, r0, r1
    put(0x884, 0xE12FFF1E);  // bx lr
    put(0x8C0, 0x00100901);
    put(0x900, 0x2005B510);  // push {r4, lr}; movs r0, #5
    put(0x904, 0x0000BD10);  // pop {r4, pc}
    parts.stream = synthetic::deflate_bytes(parts.app);
    return synthetic::build(parts);
}

struct Ran {
    int code;
    std::string out;
};

// With stdout kept in a file meanwhile
Ran run(const Scratch& s, std::vector<std::string> arguments) {
    arguments.insert(arguments.begin(), "sim");
    std::vector<char*> argv;
    for (std::string& a : arguments) {
        argv.push_back(a.data());
    }
    const std::string path = (s.dir / "out").string();
    std::fflush(stdout);
    const int kept = ::dup(STDOUT_FILENO);
    std::FILE* const out = std::fopen(path.c_str(), "wb");
    CHECK(kept >= 0 && out != nullptr);
    ::dup2(::fileno(out), STDOUT_FILENO);
    const ::cli::Program program("sim", "", bd992::cli::kVerbs);
    const int code = program.run(int(argv.size()), argv.data());
    std::fflush(stdout);
    ::dup2(kept, STDOUT_FILENO);
    ::close(kept);
    std::fclose(out);
    std::ifstream in(path, std::ios::binary);
    return {code, {std::istreambuf_iterator<char>(in), {}}};
}

std::string write(const Scratch& s, const char* name, const std::vector<uint8_t>& bytes) {
    const std::string path = (s.dir / name).string();
    std::ofstream(path, std::ios::binary)
        .write(reinterpret_cast<const char*>(bytes.data()), std::streamsize(bytes.size()));
    return path;
}

}  // namespace

TEST(bd992_study_of_an_application) {
    const Scratch s;
    const std::vector<uint8_t> file = timg();
    const auto study = [&, path = write(s, "a.timg", file), store = (s.dir / "a.db").string()](
                           const std::string& method, const std::string& params) {
        return run(s, {"study bd992", "--timg", path, "--store", store, method, params});
    };
    const Ran status = study("status", "{}");
    CHECK_EQ(status.code, 0);
    const json said = json::parse(status.out);
    CHECK_EQ(said["functions"]["found"].get<int>(), 3);
    CHECK_EQ(said["functions"]["with_problems"].get<int>(), 0);
    bd992::Board board({});
    board.install(file);
    CHECK_EQ(said["firmware"].get<std::string>(), board.application_hash());  // what a debugger is told of the board

    CHECK(study("function", "100880").out.find("return param_1 + param_2;") != std::string::npos);
    CHECK(study("function", "100900").out.find("return 5;") != std::string::npos);
    CHECK(study("function", "100840").out.find("func_0x00100880(") != std::string::npos);
}

TEST(bd992_study_refuses_what_is_not_a_timg) {
    const Scratch s;
    const std::string store = (s.dir / "a.db").string();
    CHECK(run(s, {"study bd992", "--store", store, "status"}).code != 0);
    CHECK(run(s, {"study bd992", "--store", store, "--timg", "/nonexistent.timg", "status"}).code != 0);
    std::vector<uint8_t> cut = timg();
    cut.pop_back();
    CHECK(run(s, {"study bd992", "--store", store, "--timg", write(s, "cut.timg", cut), "status"}).code != 0);
    // every checksum right, and not a stream
    synthetic::Parts garbage = synthetic::default_parts();
    garbage.stream.assign(5000, 0x55);
    CHECK(run(s, {"study bd992", "--store", store, "--timg", write(s, "g.timg", synthetic::build(garbage)), "status"})
              .code != 0);
    CHECK(!fs::exists(store));
}
