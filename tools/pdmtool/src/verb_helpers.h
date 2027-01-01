// What the verbs share.
#pragma once

#include <cstdint>
#include <span>
#include <string>

#include <spdlog/spdlog.h>

#include "cli/program.h"
#include "pdmtool/files.h"

namespace pdmtool {

// Says what is wrong with a configuration. False if it should not be used.
bool acceptable(const Loaded& loaded, const std::string& file);

// The .pdm file stored behind an image. Throws if there is none.
std::string stored_file(std::span<const uint8_t> data);

int guarded(const auto& body) {
    try {
        return body();
    } catch (const std::exception& e) {
        SPDLOG_ERROR("{}", e.what());
        return ::cli::kFailure;
    }
}

}  // namespace pdmtool
