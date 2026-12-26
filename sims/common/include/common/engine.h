// The ways every core can run its instructions, with the same state, stops and bus accesses at every one of them. What
// each does, and which is the default, is the core's (hc08/engines.h, e200/machine.h, ...).
#pragma once

#include <cstdint>
#include <optional>
#include <string_view>

namespace sim::common {

enum class Engine : uint8_t { Interpreter, Block, Jit };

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
static_assert(parse_engine(engine_name(Engine::Interpreter)) == Engine::Interpreter &&
              parse_engine(engine_name(Engine::Block)) == Engine::Block &&
              parse_engine(engine_name(Engine::Jit)) == Engine::Jit && !parse_engine(""));

}  // namespace sim::common
