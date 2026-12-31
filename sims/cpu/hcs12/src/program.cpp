#include "hcs12/program.h"

#include <algorithm>
#include <set>
#include <stdexcept>

#include "hcs12/disasm.h"
#include "hcs12/fuse.h"
#include "hcs12/isa.h"
#include "hcs12/language.h"
#include "hcs12/lift.h"

namespace sim::hcs12 {

Program::Program(const decompile::Language& language, uint16_t base, std::span<const uint8_t> image,
                 std::optional<PageWindow> window)
    : language_(language), window_(window) {
    if (image.size() > kSize - base) {
        throw std::invalid_argument("the image goes past $FFFF");
    }
    std::ranges::copy(image, bytes_.begin() + base);
    for (size_t k = 0; k < image.size(); k++) {
        known_.set(base + k);
    }
}

bool Program::is_known(uint32_t address, uint32_t size) const {
    for (uint32_t k = 0; k < size; k++) {
        if (address + k >= kSize || !known_[address + k]) {
            return false;
        }
    }
    return true;
}

bool Program::read(uint32_t address, std::span<uint8_t> out) const {
    if (out.size() > kSize || !is_known(address, uint32_t(out.size()))) {
        return false;
    }
    std::copy_n(bytes_.begin() + address, out.size(), out.begin());
    return true;
}

std::optional<Insn> Program::insn_at(uint32_t address) const {
    if (address >= kSize) {
        return std::nullopt;
    }
    const Insn in = decode(uint16_t(address), [this](uint16_t a) { return bytes_.at(a); });
    return is_known(address, in.length) ? std::optional(in) : std::nullopt;
}

const Program::Known& Program::known_at(uint16_t function) {
    const auto [found, is_new] = routines_.try_emplace(function);
    if (is_new && is_known(function, 1)) {
        const auto read = [this](uint16_t a) { return bytes_.at(a); };
        found->second = {.routine = routine_at(function, read), .switches = switches_by_bytes(function, read)};
    }
    return found->second;
}

bool Program::shows(const Insn& call) const {
    const uint16_t to = call.src.value;
    return window_ && (to < window_->first || to > window_->last || call.mask == window_->page);
}

Program::Leaves Program::leaves(uint16_t function) {
    std::set<uint32_t> seen;
    std::vector<uint32_t> pending{function};
    bool by_rts = false;
    bool by_rtc = false;
    while (!pending.empty()) {
        const uint32_t at = pending.back();
        pending.pop_back();
        const auto in = seen.insert(at).second ? insn_at(at) : std::nullopt;
        if (!in) {
            continue;
        }
        by_rts |= in->op == Op::Rts;
        by_rtc |= in->op == Op::Rtc;
        const Instruction what = described(at);
        bool goes_on = true;
        if (what.meaning) {
            for (const pcode::Op& op : what.meaning->ops()) {
                using pcode::OpCode;
                const bool leaves_it = op.in[0].space == pcode::Space::Ram;  // or only skips some of its own operations
                if (leaves_it && (op.code == OpCode::Branch || op.code == OpCode::CBranch)) {
                    pending.push_back(op.in[0].offset);
                }
                goes_on &= (op.code != OpCode::Branch || !leaves_it) && op.code != OpCode::BranchInd && op.code != OpCode::Return;
            }
        }
        if (goes_on) {
            pending.push_back(at + what.length);
        }
    }
    return by_rts == by_rtc ? Leaves::Unknown : by_rtc ? Leaves::ByRtc : Leaves::ByRts;
}

bool Program::has_call_to(uint16_t function) const {
    for (uint32_t at = 0; at < kSize; at++) {
        if (known_[at] && bytes_.at(at) == 0x4A) {
            const auto in = insn_at(at);
            if (in && in->src.value == function && shows(*in)) {
                return true;
            }
        }
    }
    return false;
}

size_t Program::convention_of(uint32_t function) {
    const auto [found, is_new] = conventions_.try_emplace(uint16_t(function), language::kNear);
    if (is_new && window_) {
        // One that does not come back shows only by its callers which it is.
        const Leaves how = leaves(uint16_t(function));
        if (how == Leaves::ByRtc || (how == Leaves::Unknown && has_call_to(uint16_t(function)))) {
            found->second = language::kFar;
        }
    }
    return found->second;
}

decompile::Program::Instruction Program::instruction(uint32_t address) {
    Instruction out = described(address);
    const auto in = insn_at(address);
    if (!in || !out.meaning || out.length != in->length || out.meaning->ops().empty()) {
        return out;
    }
    const pcode::Op& last = out.meaning->ops().back();
    if (last.code == pcode::OpCode::Call &&
        convention_of(last.in[0].offset) != (in->op == Op::Call ? language::kFar : language::kNear)) {
        out.meaning.reset();
    }
    return out;
}

decompile::Program::Instruction Program::described(uint32_t address) {
    const auto first = insn_at(address);
    if (!first) {
        return {};
    }
    if (const auto second = insn_at(address + first->length)) {
        if (const auto fused = lift_fused(*first, *second)) {
            return {.length = uint32_t{first->length} + second->length,
                    .text = disassemble(*first) + "; " + disassemble(*second),
                    .meaning = fused};
        }
    }
    Instruction out{.length = first->length, .text = disassemble(*first), .meaning = lift(*first)};
    if (first->op == Op::Call && !shows(*first)) {
        out.meaning.reset();
    }
    const bool calls_known = first->op == Op::Bsr || (first->op == Op::Jsr && first->src.mode == Mode::Extended);
    if (!calls_known) {
        return out;
    }
    const Known& callee = known_at(first->op == Op::Bsr ? first->target : first->src.value);
    const auto read = [this](uint16_t a) { return bytes_.at(a); };
    if (callee.switches && is_known(first->next, 2u + bytes_.at(first->next))) {
        out.meaning = lift_switch(first->next, read);
    } else if (callee.routine != nullptr) {
        pcode::Block block;
        PcodeDomain d{block};
        callee.routine->does(d);
        out.meaning = block;
    }
    return out;
}

std::vector<uint32_t> vector_targets(const Program& program, uint16_t first) {
    std::vector<uint32_t> out;
    for (uint32_t at = first; at < 0xFFFF; at += 2) {
        std::array<uint8_t, 2> word{};
        if (!program.read(at, word)) {
            continue;
        }
        const uint32_t to = (uint32_t{word[0]} << 8) | word[1];
        if (std::array<uint8_t, 1> there{}; program.read(to, there)) {
            out.push_back(to);
        }
    }
    std::ranges::sort(out);
    const auto repeated = std::ranges::unique(out);
    out.erase(repeated.begin(), repeated.end());
    return out;
}

}  // namespace sim::hcs12
