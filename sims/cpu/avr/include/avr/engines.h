// The engines and their contract: each runs the core to its cycle limit or a stop, with identical state, stops and bus
// accesses at every instruction. They differ in where the instruction comes from:
//
//   Interpreter  decodes each instruction as it runs it (avr/cpu.h)
//   Block        runs instructions decoded once
//   Jit          runs translated host code (avr/jit.h); x86-64 only. While a watch is set, and on other hosts, the
//                machine runs the Block engine instead
//
// tools/engine_diff.cpp runs random programs on two of them and compares.
#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace sim::avr {

enum class Engine : uint8_t { Interpreter, Block, Jit };

#if defined(__x86_64__)
inline constexpr bool kHostHasJit = true;
#else
inline constexpr bool kHostHasJit = false;
#endif
inline constexpr Engine kDefaultEngine = kHostHasJit ? Engine::Jit : Engine::Block;

constexpr std::string_view engine_name(Engine engine) {
    switch (engine) {
        case Engine::Interpreter: return "interpreter";
        case Engine::Block: return "block";
        case Engine::Jit: return "jit";
    }
    return "?";
}

constexpr std::optional<Engine> parse_engine(std::string_view text) {
    if (text == "interp" || text == "interpreter") {
        return Engine::Interpreter;
    }
    if (text == "block") {
        return Engine::Block;
    }
    if (text == "jit") {
        return Engine::Jit;
    }
    return std::nullopt;
}

}  // namespace sim::avr
