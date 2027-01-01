// pdmtool's verbs, apart from main() so that the tests can run them.
#pragma once

#include <span>

#include "cli/program.h"

namespace pdmtool {

// check, format, compile, unpack, cal-header: files in, files out.
std::span<const cli::Verb> file_verbs();
// scan, status, pull, verify, dump, flash: a unit on a CAN channel.
std::span<const cli::Verb> unit_verbs();

int run(int argc, char** argv);

}  // namespace pdmtool
