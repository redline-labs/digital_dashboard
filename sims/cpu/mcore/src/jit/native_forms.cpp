#include "jit/native_forms.h"

#include <optional>
#include <utility>

#include "jit/expressions.h"
#include "mcore/semantics.h"

namespace sim::mcore::jit {

namespace {

using Kind = Node::Kind;
using Emit = std::function<void(BlockAssembler&)>;

class Matcher {
   public:
    explicit Matcher(const Effect& effect) : e_(effect) {}

    NativeForm form(uint32_t pc) const {
        const std::optional<uint32_t> written = only_register();
        if (e_.access_count != 0) {
            return access();
        }
        if (e_.exit != Effect::Exit::None) {
            return exit(pc);
        }
        if (e_.control != Node::kNone) {
            return write_control();
        }
        if (!written && registers_written() != 0) {
            return {};
        }
        if (written && e_[e_.registers[*written]].kind == Kind::Literal) {
            return {.kind = NativeForm::Kind::Literal, .target = e_[e_.registers[*written]].number, .rx = *written};
        }
        if (written && e_[e_.registers[*written]].kind == Kind::Control) {
            return {.kind = NativeForm::Kind::ReadControl, .rx = *written,
                    .control = e_[e_.registers[*written]].number};
        }
        Emit emit;
        if (!written && e_.condition == Node::kNone) {
            emit = [](BlockAssembler&) {};
        } else if (!written) {
            emit = condition(e_[e_.condition]);
        } else if (e_.condition == Node::kNone) {
            emit = value(*written, e_[e_.registers[*written]]);
        } else {
            emit = both(*written, e_.registers[*written], e_[e_.condition]);
        }
        if (!emit) {
            return {};
        }
        return {.kind = NativeForm::Kind::Values, .emit = std::move(emit)};
    }

   private:
    // ---------------------------------------------------------------------------------- nodes
    std::optional<uint32_t> number_of(uint8_t n, Kind kind) const {
        return n != Node::kNone && e_[n].kind == kind ? std::optional(e_[n].number) : std::nullopt;
    }
    std::optional<uint32_t> reg(uint8_t n) const { return number_of(n, Kind::Register); }
    std::optional<uint32_t> constant(uint8_t n) const { return number_of(n, Kind::Constant); }
    bool is(uint8_t n, uint32_t rx) const { return reg(n) == rx; }
    // The register of which it is the low six bits: a shift's amount.
    std::optional<uint32_t> amount(uint8_t n) const {
        return e_[n].kind == Kind::And && constant(e_[n].b) == 63u ? reg(e_[n].a) : std::nullopt;
    }
    // Of the condition bit, or of its opposite.
    std::optional<bool> condition_is(uint8_t n) const {
        const bool flipped = e_[n].kind == Kind::Flip;
        return e_[flipped ? e_[n].a : n].kind == Kind::Condition ? std::optional(!flipped) : std::nullopt;
    }
    std::optional<bool> from_condition(uint8_t n) const {
        return e_[n].kind == Kind::FromFlag ? condition_is(e_[n].a) : std::nullopt;
    }

    unsigned registers_written() const {
        unsigned count = 0;
        for (const uint8_t n : e_.registers) {
            count += n != Node::kNone ? 1 : 0;
        }
        return count;
    }
    std::optional<uint32_t> only_register() const {
        if (registers_written() != 1) {
            return std::nullopt;
        }
        uint32_t n = 0;
        while (e_.registers[n] == Node::kNone) {
            n++;
        }
        return n;
    }

    // ---------------------------------------------------------------------------------- values
    static Emit alu(AluOperation op, uint32_t rx, uint32_t ry) {
        return [=](BlockAssembler& a) { a.alu_register(op, rx, ry); };
    }
    static Emit alu_immediate(AluOperation op, uint32_t rx, uint32_t immediate) {
        return [=](BlockAssembler& a) { a.alu_immediate(op, rx, immediate); };
    }
    static Emit update(ConditionalUpdate what, uint32_t rx, uint32_t ry) {
        return [=](BlockAssembler& a) { a.conditional_update(what, rx, ry); };
    }
    static Emit unary(UnaryOperation op, uint32_t rx) {
        return [=](BlockAssembler& a) { a.unary(op, rx); };
    }
    // rx op a register or a number
    Emit by_either(AluOperation op, uint32_t rx, uint8_t other) const {
        if (const auto ry = reg(other)) {
            return alu(op, rx, *ry);
        }
        if (const auto immediate = constant(other)) {
            return alu_immediate(op, rx, *immediate);
        }
        return {};
    }

    Emit sum(uint32_t rx, const Node& n) const {
        if (!is(n.a, rx)) {
            return {};
        }
        if (const auto set = from_condition(n.b)) {
            return update(*set ? ConditionalUpdate::IncrementIfSet : ConditionalUpdate::IncrementIfClear, rx, rx);
        }
        const Node& index = e_[n.b];
        if (index.kind == Kind::ShiftLeft && reg(index.a)) {
            if (constant(index.b) == 1u) {
                return alu(AluOperation::AddHalfwordIndex, rx, *reg(index.a));
            }
            return constant(index.b) == 2u ? alu(AluOperation::AddWordIndex, rx, *reg(index.a)) : Emit{};
        }
        return by_either(AluOperation::Add, rx, n.b);
    }
    Emit difference(uint32_t rx, const Node& n) const {
        if (!is(n.a, rx)) {
            return is(n.b, rx) ? by_either(AluOperation::ReverseSubtract, rx, n.a) : Emit{};
        }
        if (const auto set = from_condition(n.b)) {
            return update(*set ? ConditionalUpdate::DecrementIfSet : ConditionalUpdate::DecrementIfClear, rx, rx);
        }
        return by_either(AluOperation::Subtract, rx, n.b);
    }
    Emit product(uint32_t rx, const Node& n) const {
        if (is(n.a, rx) && reg(n.b)) {
            return alu(AluOperation::Multiply, rx, *reg(n.b));
        }
        const auto halfword = [&](const Node& of) {
            return of.kind == Kind::Extended && of.number == 2 ? reg(of.a) : std::nullopt;
        };
        return halfword(e_[n.a]) == rx && halfword(e_[n.b])
                   ? alu(AluOperation::MultiplySignedHalfwords, rx, *halfword(e_[n.b]))
                   : Emit{};
    }
    Emit selected(uint32_t rx, const Node& n) const {
        const Node& flag = e_[n.c];
        const Node& negated = e_[n.a];
        if (flag.kind == Kind::SignedLess && is(flag.a, rx) && constant(flag.b) == 0u && is(n.b, rx) &&
            negated.kind == Kind::Subtract && constant(negated.a) == 0u && is(negated.b, rx)) {
            return unary(UnaryOperation::AbsoluteValue, rx);
        }
        if (flag.kind != Kind::Condition) {
            return {};
        }
        const bool if_set = is(n.b, rx);
        if (!if_set && !is(n.a, rx)) {
            return {};
        }
        const uint8_t other = if_set ? n.a : n.b;
        if (constant(other) == 0u) {
            return update(if_set ? ConditionalUpdate::ClearIfSet : ConditionalUpdate::ClearIfClear, rx, rx);
        }
        const auto ry = reg(other);
        return ry ? update(if_set ? ConditionalUpdate::MoveIfSet : ConditionalUpdate::MoveIfClear, rx, *ry) : Emit{};
    }
    Emit shifted(ShiftOperation op, uint32_t rx, const Node& n) const {
        const auto by = amount(n.b);
        if (op == ShiftOperation::Left && constant(n.a) == 1u && by) {
            return [=](BlockAssembler& a) { a.generate_bit_from_register(rx, *by); };
        }
        if (!is(n.a, rx)) {
            return {};
        }
        if (by) {
            return [=](BlockAssembler& a) { a.shift_by_register(op, rx, *by); };
        }
        const auto count = constant(n.b);
        if (!count || *count < 1 || *count > 31) {
            return {};
        }
        return [=](BlockAssembler& a) { a.shift_immediate(op, rx, *count); };
    }

    Emit value(uint32_t rx, const Node& n) const {
        switch (n.kind) {
            case Kind::Constant: return [rx, v = n.number](BlockAssembler& a) { a.move_constant(rx, v); };
            case Kind::Register: return [rx, ry = n.number](BlockAssembler& a) { a.move_register(rx, ry); };
            case Kind::FromFlag:
                if (const auto set = condition_is(n.a)) {
                    return [rx, inverted = !*set](BlockAssembler& a) { a.move_condition(rx, inverted); };
                }
                return {};
            case Kind::Add: return sum(rx, n);
            case Kind::Subtract: return difference(rx, n);
            case Kind::Multiply: return product(rx, n);
            case Kind::And:
                if (!is(n.a, rx)) {
                    return {};
                }
                if (e_[n.b].kind == Kind::Not) {
                    return reg(e_[n.b].a) ? alu(AluOperation::AndNot, rx, *reg(e_[n.b].a)) : Emit{};
                }
                return by_either(AluOperation::And, rx, n.b);
            case Kind::Or: return is(n.a, rx) ? by_either(AluOperation::Or, rx, n.b) : Emit{};
            case Kind::Xor: return is(n.a, rx) && reg(n.b) ? alu(AluOperation::Xor, rx, *reg(n.b)) : Emit{};
            case Kind::Not: return is(n.a, rx) ? unary(UnaryOperation::Complement, rx) : Emit{};
            case Kind::LeadingZeros: return is(n.a, rx) ? unary(UnaryOperation::LeadingZeros, rx) : Emit{};
            case Kind::LowBytes:
                return !is(n.a, rx) ? Emit{}
                                    : unary(n.number == 1 ? UnaryOperation::ZeroExtendByte
                                                          : UnaryOperation::ZeroExtendHalfword, rx);
            case Kind::Extended:
                return !is(n.a, rx) ? Emit{}
                                    : unary(n.number == 1 ? UnaryOperation::SignExtendByte
                                                          : UnaryOperation::SignExtendHalfword, rx);
            case Kind::Select: return selected(rx, n);
            case Kind::ShiftLeft: return shifted(ShiftOperation::Left, rx, n);
            case Kind::ShiftRight: return shifted(ShiftOperation::RightLogical, rx, n);
            case Kind::ShiftAlgebraic: return shifted(ShiftOperation::RightArithmetic, rx, n);
            case Kind::RotateLeft:
                if (!is(n.a, rx)) {
                    return {};
                }
                return [rx, by = n.number](BlockAssembler& a) {
                    a.shift_immediate(ShiftOperation::RotateLeft, rx, by);
                };
            case Kind::Condition: case Kind::Loaded: case Kind::Literal: case Kind::Control: case Kind::Divide:
            case Kind::AddWithCarry: case Kind::SubtractWithCarry: case Kind::ReversedBits: case Kind::CodeAddress:
            case Kind::CarryOf: case Kind::Flip: case Kind::Both: case Kind::Less: case Kind::SignedLess:
            case Kind::Equal: case Kind::Zero: case Kind::Bit:
                return {};
        }
        return {};
    }

    // ---------------------------------------------------------------------------------- the condition bit
    Emit compared(Comparison how, uint8_t left, uint8_t right) const {
        const auto rx = reg(left);
        if (!rx) {
            return {};
        }
        if (const auto ry = reg(right)) {
            return [=](BlockAssembler& a) { a.compare_registers(how, *rx, *ry); };
        }
        if (const auto immediate = constant(right)) {
            return [=](BlockAssembler& a) { a.compare_immediate(how, *rx, *immediate); };
        }
        return {};
    }
    // The register whose bits in `mask` are not all 0.
    std::optional<uint32_t> any_of(uint8_t n, uint32_t mask) const {
        if (e_[n].kind != Kind::Flip || e_[e_[n].a].kind != Kind::Zero) {
            return std::nullopt;
        }
        const Node& bits = e_[e_[e_[n].a].a];
        return bits.kind == Kind::And && constant(bits.b) == mask ? reg(bits.a) : std::nullopt;
    }
    Emit condition(const Node& n) const {
        if (n.kind == Kind::SignedLess) {
            return compared(Comparison::LessSigned, n.a, n.b);
        }
        if (n.kind == Kind::Bit) {
            const auto rx = reg(n.a);
            return !rx ? Emit{} : [rx, bit = n.number](BlockAssembler& a) {
                a.compare_immediate(Comparison::BitSet, *rx, bit);
            };
        }
        if (n.kind == Kind::Both && e_[n.a].kind == Kind::Both && e_[n.b].kind == Kind::Both) {
            const auto rx = any_of(e_[n.a].a, 0x000000FF);
            const bool all = rx && any_of(e_[n.a].b, 0x0000FF00) == rx && any_of(e_[n.b].a, 0x00FF0000) == rx &&
                             any_of(e_[n.b].b, 0xFF000000) == rx;
            return !all ? Emit{} : [rx](BlockAssembler& a) { a.test_no_zero_byte(*rx); };
        }
        if (n.kind != Kind::Flip) {
            return {};
        }
        const Node& of = e_[n.a];
        if (of.kind == Kind::Less && reg(of.b)) {
            return compared(Comparison::HigherOrSame, of.a, of.b);
        }
        if (of.kind == Kind::Equal) {
            return compared(Comparison::NotEqual, of.a, of.b);
        }
        if (of.kind == Kind::Zero && e_[of.a].kind == Kind::And && reg(e_[of.a].b)) {
            return compared(Comparison::SharesSetBit, e_[of.a].a, e_[of.a].b);
        }
        return {};
    }

    // ---------------------------------------------------------------------------------- a register and the condition
    Emit both(uint32_t rx, uint8_t result, const Node& flag) const {
        const Node& n = e_[result];
        const bool not_zero = flag.kind == Kind::Flip && e_[flag.a].kind == Kind::Zero && e_[flag.a].a == result;
        if (n.kind == Kind::AddWithCarry || n.kind == Kind::SubtractWithCarry) {
            const auto ry = reg(n.b);
            if (!is(n.a, rx) || !ry || condition_is(n.c) != true || flag.kind != Kind::CarryOf || flag.a != result) {
                return {};
            }
            const auto op =
                n.kind == Kind::AddWithCarry ? CarryArithmetic::AddWithCarry : CarryArithmetic::SubtractWithBorrow;
            return [=](BlockAssembler& a) { a.carry_arithmetic(op, rx, *ry); };
        }
        if (n.kind == Kind::Subtract && is(n.a, rx) && constant(n.b) == 1u) {
            std::optional<DecrementTest> test;
            if (not_zero) {
                test = DecrementTest::NotZero;
            } else if (flag.kind == Kind::SignedLess && constant(flag.a) == 0u && flag.b == result) {
                test = DecrementTest::Positive;
            } else if (flag.kind == Kind::SignedLess && flag.a == result && constant(flag.b) == 0u) {
                test = DecrementTest::Negative;
            }
            return !test ? Emit{} : [=](BlockAssembler& a) { a.decrement_and_test(*test, rx); };
        }
        if (n.kind == Kind::LowBytes && n.number == 1 && rx == kExtractedByte && not_zero) {
            const Node& from = e_[n.a];
            const bool shifted = from.kind == Kind::ShiftRight && constant(from.b);
            const auto ry = reg(shifted ? from.a : n.a);
            const uint32_t down = shifted ? *constant(from.b) : 0;
            return !ry ? Emit{} : [=](BlockAssembler& a) { a.extract_byte(*ry, 3 - down / 8); };
        }
        return shifted_through(rx, n, flag);
    }
    Emit shifted_through(uint32_t rx, const Node& n, const Node& lost) const {
        if (lost.kind != Kind::Bit || !is(lost.a, rx)) {
            return {};
        }
        const auto by_one = [&](const Node& of, Kind kind) {
            return of.kind == kind && is(of.a, rx) && constant(of.b) == 1u;
        };
        std::optional<CarryShiftOperation> op;
        if (by_one(n, Kind::ShiftLeft) && lost.number == 31) {
            op = CarryShiftOperation::LeftIntoCarry;
        } else if (lost.number != 0) {
            return {};
        } else if (by_one(n, Kind::ShiftRight)) {
            op = CarryShiftOperation::RightLogicalIntoCarry;
        } else if (by_one(n, Kind::ShiftAlgebraic)) {
            op = CarryShiftOperation::RightArithmeticIntoCarry;
        } else if (n.kind == Kind::Or && by_one(e_[n.b], Kind::ShiftRight)) {
            const Node& high = e_[n.a];
            if (high.kind == Kind::ShiftLeft && constant(high.b) == 31u && from_condition(high.a) == true) {
                op = CarryShiftOperation::RotateRightThroughCarry;
            }
        }
        return !op ? Emit{} : [=](BlockAssembler& a) { a.shift_through_carry(*op, rx); };
    }

    // ---------------------------------------------------------------------------------- memory
    struct Place {
        uint32_t base = 0;
        uint32_t displacement = 0;
    };
    std::optional<Place> place(uint8_t n) const {
        if (const auto base = reg(n)) {
            return Place{.base = *base};
        }
        const Node& sum = e_[n];
        if (sum.kind == Kind::Add && reg(sum.a) && constant(sum.b)) {
            return Place{.base = *reg(sum.a), .displacement = *constant(sum.b)};
        }
        return std::nullopt;
    }
    // The register that access `k` stores or loads.
    std::optional<uint32_t> moved(size_t k) const {
        if (e_.stores) {
            return reg(e_.accesses[k].value);
        }
        for (uint32_t n = 0; n < kRegisters; n++) {
            if (number_of(e_.registers[n], Kind::Loaded) == k) {
                return n;
            }
        }
        return std::nullopt;
    }
    // One access, or the list from a register up to r15 at r0.
    NativeForm access() const {
        const auto at = place(e_.accesses[0].at);
        const auto first = moved(0);
        const bool exits = e_.exit != Effect::Exit::None || e_.condition != Node::kNone;
        if (!at || !first || exits || registers_written() != (e_.stores ? 0 : e_.access_count)) {
            return {};
        }
        NativeForm form{.kind = NativeForm::Kind::Access};
        form.access = {.store = e_.stores, .size = e_.accesses[0].bytes, .data_register = *first,
                       .base_register = at->base, .displacement = at->displacement};
        if (e_.access_count == 1) {
            return form;
        }
        // (a list that loads r0 loses its base)
        if (*first == 0 || at->base != kStackPointer || *first + e_.access_count != kRegisters) {
            return {};
        }
        for (uint32_t k = 0; k < e_.access_count; k++) {
            const auto word = place(e_.accesses[k].at);
            if (!word || word->base != at->base || word->displacement != 4 * k || moved(k) != *first + k) {
                return {};
            }
        }
        form.access.word_count = uint32_t(e_.access_count);
        return form;
    }

    // ---------------------------------------------------------------------------------- control
    NativeForm write_control() const {
        const auto rx = reg(e_.control);
        // (the others keep only a part of what is written, or change the machine)
        const bool plain = e_.control_number != control::kPsr && e_.control_number != control::kVbr &&
                           e_.control_number != control::kGsr;
        if (!rx || !plain || registers_written() != 0) {
            return {};
        }
        return {.kind = NativeForm::Kind::WriteControl, .rx = *rx, .control = e_.control_number};
    }
    NativeForm exit(uint32_t pc) const {
        if (e_.exit == Effect::Exit::JumpIf) {
            const auto set = condition_is(e_.to);
            if (!set || registers_written() != 0) {
                return {};
            }
            return {.kind = NativeForm::Kind::Branch, .target = e_.target, .if_set = *set};
        }
        const bool links = e_.exit == Effect::Exit::Call;
        const bool linked = registers_written() == 1 && constant(e_.registers[kLinkRegister]) == pc + kInstructionSize;
        if (links ? !linked : registers_written() != 0) {
            return {};
        }
        const Node& to = e_[e_.to];
        if (to.kind == Kind::Constant) {
            // (a jump to itself is the program's end, and the machine's)
            return to.number == pc && !links
                       ? NativeForm{}
                       : NativeForm{.kind = NativeForm::Kind::Jump, .target = to.number, .links = links};
        }
        if (to.kind == Kind::Literal) {
            return {.kind = NativeForm::Kind::JumpLiteral, .target = to.number, .links = links};
        }
        if (to.kind == Kind::CodeAddress && reg(to.a)) {
            return {.kind = NativeForm::Kind::JumpTo, .rx = *reg(to.a), .links = links};
        }
        return {};
    }

    const Effect& e_;
};

}  // namespace

NativeForm native_form(const Insn& insn, uint32_t pc) {
    if (!has_shared_semantics(insn.op)) {
        return {};
    }
    Effect effect;
    Expressions d{effect, pc};
    if (!perform(d, insn) || !effect.supported) {
        return {};
    }
    return Matcher{effect}.form(pc);
}

}  // namespace sim::mcore::jit
