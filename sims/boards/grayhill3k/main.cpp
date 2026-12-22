// grayhill3k_sim: a Grayhill 3K CANopen keypad, emulated, running the firmware read off one.
//
//   grayhill3k_sim serve [--flash BIN] [--eeprom BIN] [-c CONFIG] [--stepped]    its CAN on zenoh (can0 by default)
//   grayhill3k_sim run FLASH [--eeprom BIN] [--seconds S] [--candump-in FILE]    every frame on stdout (candump)
#include "verbs.h"

#include <array>

#include "cli/program.h"

namespace {

constexpr std::array<cli::Verb, 2> kVerbs{{
    {"serve", "Run the keypad on the bus, its CAN on zenoh, for agents and nodes", grayhill3k::cli::addServeOptions,
     grayhill3k::cli::runServe},
    {"run", "Run the keypad for a while and print its CAN frames", grayhill3k::cli::addRunOptions,
     grayhill3k::cli::runRun},
}};

}  // namespace

int main(int argc, char** argv) {
    const cli::Program program("grayhill3k_sim", "An emulated Grayhill 3K keypad running a real one's firmware", kVerbs);
    return program.run(argc, argv);
}
