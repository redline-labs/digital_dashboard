#include "bd992/top/target.h"

#include <cstdint>
#include <utility>
#include <vector>

#include "bd992/board/signals.h"

namespace sim::bd992 {

namespace {

struct Saved {
    std::any cores;
    std::vector<uint8_t> flash_bytes;
    std::vector<uint8_t> flash_state;
    std::vector<uint8_t> parts;
};

}  // namespace

Bd992Target::Bd992Target(Board& board, common::Symbols symbols)
    : Target(board.soc.machine, std::move(symbols)), b_(board) {
    set_signals(common::Signals(b_, kSignals));
}

void Bd992Target::reset() {
    b_.power_on();
}

std::any Bd992Target::snapshot() {
    Saved saved{Target::snapshot(), b_.flash_bytes, {}, {}};
    b_.flash.save(saved.flash_state);
    b_.save_parts(saved.parts);
    return saved;
}

void Bd992Target::restore(const std::any& snapshot) {
    const auto& saved = std::any_cast<const Saved&>(snapshot);
    Target::restore(saved.cores);
    b_.flash_bytes = saved.flash_bytes;
    const uint8_t* in = saved.flash_state.data();
    b_.flash.load(in);
    b_.flash_replaced();
    const uint8_t* parts = saved.parts.data();
    b_.load_parts(parts);
}

}  // namespace sim::bd992
