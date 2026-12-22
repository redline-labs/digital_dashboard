#include "jit/trace.h"

#include <algorithm>

namespace sim::avr::jit {

namespace {

// Long: enough for a main loop's straight run through its calls. Short: what is left before a limit is on average half
// of one, interpreted.
constexpr size_t max_steps(Tier tier) {
    return tier == Tier::Long ? 64 : 8;
}

// An address the translator has a rule for: the SRAM, or a register that is storage or a device's.
bool translatable_address(const Core& core, uint16_t address) {
    return core.sram(address) || (address >= 0x20 && address < 0x100);
}

bool sets_interrupt_flag(const Insn& in) {
    return (in.op == Op::Bset && in.bit == 7) || ((in.op == Op::Out || in.op == Op::Sts) && in.k == kSreg);
}

}  // namespace

bool interpreter_only(const Core& core, const Insn& in) {
    switch (in.op) {
        case Op::Illegal: case Op::Spm: case Op::Sleep: case Op::Reti:
            return true;
        case Op::Lds: case Op::Sts:
            return !translatable_address(core, in.k);
        case Op::Sbi: case Op::Cbi:
        case Op::Nop: case Op::Movw: case Op::Muls: case Op::Mulsu: case Op::Fmul: case Op::Fmuls: case Op::Fmulsu:
        case Op::Mul: case Op::Cpc: case Op::Sbc: case Op::Add: case Op::Cpse: case Op::Cp: case Op::Sub: case Op::Adc:
        case Op::And: case Op::Eor: case Op::Or: case Op::Mov: case Op::Cpi: case Op::Sbci: case Op::Subi:
        case Op::Ori: case Op::Andi: case Op::Ldi: case Op::Adiw: case Op::Sbiw: case Op::Com: case Op::Neg:
        case Op::Swap: case Op::Inc: case Op::Asr: case Op::Lsr: case Op::Ror: case Op::Dec: case Op::Bld:
        case Op::Bst: case Op::Ldd: case Op::Std: case Op::LdX: case Op::LdInc: case Op::LdDec: case Op::StX:
        case Op::StInc: case Op::StDec: case Op::Push: case Op::Pop: case Op::Lpm: case Op::LpmInc: case Op::In:
        case Op::Out: case Op::Sbic: case Op::Sbis: case Op::Rjmp: case Op::Rcall: case Op::Jmp: case Op::Call:
        case Op::Ijmp: case Op::Icall: case Op::Ret: case Op::Brbs: case Op::Brbc: case Op::Sbrc: case Op::Sbrs:
        case Op::Bset: case Op::Bclr: case Op::Break: case Op::Wdr:
            return false;
    }
    return true;
}

Path select_path(const Core& core, DecodeCache& cache, const std::array<uint8_t, kFlashWords>& bias, uint32_t head,
                 Tier tier) {
    const size_t max = max_steps(tier);
    Path path;
    struct Frame {
        uint16_t return_to;
        size_t caller_start;
    };
    std::vector<Frame> calls;  // the path is inside these
    size_t frame_start = 0;    // the step the current function's part of the path began at
    uint32_t pc = head;

    for (;;) {
        const Insn in = cache.get(core, pc);
        // A path that ended right after an instruction that may set I would leave the engine to know that interrupts
        // are held off for one more: end it in front of that instruction instead.
        const bool full = path.steps.size() >= max;
        if (interpreter_only(core, in) || (full && !(path.steps.size() < max + 8 &&
                                                     sets_interrupt_flag(path.steps.back().insn)))) {
            break;
        }
        Step step{.pc = uint16_t(pc), .insn = in};
        const uint32_t next = (pc + in.words) & kPcMask;
        uint32_t to = next;
        bool jumped = false;

        switch (in.op) {
            case Op::Rjmp:
                to = (next + in.k) & kPcMask;
                jumped = true;
                break;
            case Op::Jmp:
                to = in.k & kPcMask;
                jumped = true;
                break;
            case Op::Rcall:
                to = (next + in.k) & kPcMask;
                if (to == next) {
                    break;  // `rcall .+0`: two bytes of stack in one word, as compilers make room; nothing returns there
                }
                calls.push_back({uint16_t(next), frame_start});
                frame_start = path.steps.size() + 1;
                break;
            case Op::Call:
                to = in.k & kPcMask;
                calls.push_back({uint16_t(next), frame_start});
                frame_start = path.steps.size() + 1;
                break;
            case Op::Ret:
                if (calls.empty()) {
                    step.flow = Flow::Dynamic;
                } else {
                    step.flow = Flow::Return;
                    step.return_to = calls.back().return_to;
                    to = step.return_to;
                    frame_start = calls.back().caller_start;
                    calls.pop_back();
                }
                break;
            case Op::Ijmp: case Op::Icall:
                step.flow = Flow::Dynamic;
                break;
            case Op::Brbs: case Op::Brbc:
                step.flow = bias[pc] >= 0x80 ? Flow::Taken : Flow::NotTaken;
                if (step.flow == Flow::Taken) {
                    to = (next + in.k) & kPcMask;
                    jumped = true;
                }
                break;
            case Op::Sbrc: case Op::Sbrs: case Op::Sbic: case Op::Sbis: case Op::Cpse:
                step.flow = bias[pc] >= 0x80 ? Flow::Taken : Flow::NotTaken;
                step.skip_words = two_words(core.flash[next]) ? 2 : 1;
                if (step.flow == Flow::Taken) {
                    to = (next + step.skip_words) & kPcMask;
                }
                break;
            case Op::Illegal: case Op::Spm: case Op::Sleep: case Op::Reti:
            case Op::Nop: case Op::Movw: case Op::Muls: case Op::Mulsu: case Op::Fmul: case Op::Fmuls:
            case Op::Fmulsu: case Op::Mul: case Op::Cpc: case Op::Sbc: case Op::Add: case Op::Cp: case Op::Sub:
            case Op::Adc: case Op::And: case Op::Eor: case Op::Or: case Op::Mov: case Op::Cpi: case Op::Sbci:
            case Op::Subi: case Op::Ori: case Op::Andi: case Op::Ldi: case Op::Adiw: case Op::Sbiw: case Op::Com:
            case Op::Neg: case Op::Swap: case Op::Inc: case Op::Asr: case Op::Lsr: case Op::Ror: case Op::Dec:
            case Op::Bld: case Op::Bst: case Op::Ldd: case Op::Std: case Op::LdX: case Op::LdInc: case Op::LdDec:
            case Op::Lds: case Op::Sts: case Op::StX: case Op::StInc: case Op::StDec: case Op::Push: case Op::Pop:
            case Op::Lpm: case Op::LpmInc: case Op::In: case Op::Out: case Op::Sbi: case Op::Cbi: case Op::Bset:
            case Op::Bclr: case Op::Break: case Op::Wdr:
                break;
        }

        path.steps.push_back(step);
        if (step.flow == Flow::Dynamic) {
            path.ends_dynamic = true;
            return path;
        }
        pc = to;
        // back at the start, or around a loop inside the path: that loop gets a trace of its own. A function called
        // twice is on the path twice, so only the steps since its call count.
        const auto in_loop = [&] {
            const auto from = path.steps.begin() + std::ptrdiff_t(std::min(frame_start, path.steps.size()));
            return std::any_of(from, path.steps.end(), [pc](const Step& s) { return s.pc == pc; });
        };
        if (pc == head || (jumped && in_loop())) {
            break;
        }
    }

    while (!path.steps.empty() && sets_interrupt_flag(path.steps.back().insn)) {
        pc = path.steps.back().pc;
        path.steps.pop_back();
    }
    path.next = uint16_t(pc);
    return path;
}

}  // namespace sim::avr::jit
