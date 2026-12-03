// bd992_sim: a Trimble BD992, emulated, running the firmware from a .timg kept outside the tree.
//
//   bd992_sim serve [--timg TIMG] [-c CONFIG] [--stepped]       its CAN ports on zenoh, the debugger for agents
//   bd992_sim run TIMG [--seconds S] [--engine interp|block|jit]   every serial port's bytes on stdout
#include "verbs.h"

#include <array>

#include "cli/program.h"

namespace {

constexpr std::array<cli::Verb, 2> kVerbs{{
    {"serve", "Run the BD992 on the bus, its CAN on zenoh, for agents and nodes", bd992_sim::cli::addServeOptions,
     bd992_sim::cli::runServe},
    {"run", "Boot a .timg for a while and print what its serial ports send", bd992_sim::cli::addRunOptions,
     bd992_sim::cli::runRun},
}};

}  // namespace

int main(int argc, char** argv) {
    const cli::Program program("bd992_sim", "An emulated Trimble BD992 running a .timg kept outside the tree", kVerbs);
    return program.run(argc, argv);
}
