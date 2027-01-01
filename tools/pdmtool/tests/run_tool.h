// Runs a pdmtool command line in this process.
#pragma once

#include <unistd.h>

#include <filesystem>
#include <string>
#include <vector>

#include "pdmtool/program.h"

namespace pdmtool::test {

inline int run_tool(std::vector<std::string> args) {
    args.insert(args.begin(), "pdmtool");
    std::vector<char*> argv;
    for (std::string& a : args) {
        argv.push_back(a.data());
    }
    argv.push_back(nullptr);
    return pdmtool::run(static_cast<int>(args.size()), argv.data());
}

// A directory of this process's own, gone afterwards.
class Scratch {
   public:
    Scratch() {
        static int count = 0;
        path_ = std::filesystem::temp_directory_path() /
                ("pdmtool_" + std::to_string(::getpid()) + "_" + std::to_string(count++));
        std::filesystem::create_directories(path_);
    }
    ~Scratch() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }
    Scratch(const Scratch&) = delete;
    Scratch& operator=(const Scratch&) = delete;
    std::filesystem::path operator/(const std::string& name) const {
        return path_ / name;
    }

   private:
    std::filesystem::path path_;
};

}  // namespace pdmtool::test
