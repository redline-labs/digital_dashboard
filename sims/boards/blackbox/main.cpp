// blackbox_sim: a Turbosmart Black Box electronic wastegate controller, emulated, running the firmware read off one.
//
//   blackbox_sim serve [--dump DIR] [--eeprom BIN] [-c CONFIG] [--stepped]    its CAN on zenoh (can0 by default)
//   blackbox_sim run DIR [--eeprom BIN] [--seconds S] [--candump-in FILE]     every frame on stdout (candump)
#include "verbs.h"

#include <array>

#include "cli/program.h"

namespace {

constexpr std::array<cli::Verb, 2> kVerbs{{
    {"serve", "Run the box on the bus, its CAN on zenoh, for agents and nodes", blackbox::cli::addServeOptions,
     blackbox::cli::runServe},
    {"run", "Run the box for a while and print its CAN frames", blackbox::cli::addRunOptions, blackbox::cli::runRun},
}};

}  // namespace

int main(int argc, char** argv) {
    const cli::Program program("blackbox_sim", "An emulated Turbosmart Black Box running a real one's firmware", kVerbs);
    return program.run(argc, argv);
}
