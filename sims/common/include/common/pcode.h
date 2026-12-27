// P-code: Ghidra's description of what an instruction does, as values. A core's lifter makes it, sims/decompile hands it
// to the decompiler, and Evaluator runs it, so that a static_assert can hold a lifted instruction against the core
// itself. Nothing here needs Ghidra; sims/decompile asserts that the numbers are its numbers.
#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>

namespace sim::pcode {

// Of Ghidra's operations, those a lifter here emits.
enum class OpCode : uint8_t {
    Copy = 1,
    Load = 2,   // in: the address
    Store = 3,  // in: the address, the value
    Branch = 4,
    CBranch = 5,    // in: where to, the condition
    BranchInd = 6,  // in: the address, a value
    Call = 7,
    CallInd = 8,
    CallOther = 9,  // in: which user operation (a constant), its operands
    Return = 10,
    IntEqual = 11,
    IntLess = 15,
    IntSLess = 13,
    IntZext = 17,
    IntSext = 18,
    IntAdd = 19,
    IntSub = 20,
    IntCarry = 21,
    IntSCarry = 22,
    IntSBorrow = 23,
    IntNegate = 25,
    IntXor = 26,
    IntAnd = 27,
    IntOr = 28,
    IntLeft = 29,
    IntRight = 30,
    IntSRight = 31,
    IntMult = 32,
    IntDiv = 33,
    IntSDiv = 34,
    IntRem = 35,
    IntSRem = 36,
    BoolNegate = 37,
    BoolXor = 38,
    BoolAnd = 39,
    BoolOr = 40,
    Piece = 62,     // in: the high part, the low
    SubPiece = 63,  // in: the whole, the bytes to leave out below
    LzCount = 73,
};

enum class Space : uint8_t { Const, Ram, Register, Unique };

struct Varnode {
    Space space = Space::Const;
    uint8_t size = 0;
    uint32_t offset = 0;  // Const: the value

    constexpr bool is_const() const { return space == Space::Const; }
    bool operator==(const Varnode&) const = default;
};

constexpr uint32_t mask_of(unsigned size) {
    return size >= 4 ? ~0u : (1u << (8 * size)) - 1;
}
constexpr Varnode constant(uint32_t value, uint8_t size) {
    return {Space::Const, size, value & mask_of(size)};
}

struct Op {
    OpCode code = OpCode::Copy;
    uint8_t inputs = 0;
    Varnode out;  // size 0: none
    std::array<Varnode, 3> in{};
};

// What one instruction becomes.
class Block {
   public:
    static constexpr size_t kCapacity = 64;

    constexpr void add(OpCode code, Varnode out, std::initializer_list<Varnode> in) {
        Op& op = ops_.at(count_++);  // (past the end: not a constant expression, or a throw)
        op.code = code;
        op.out = out;
        for (const Varnode& v : in) {
            op.in.at(op.inputs++) = v;
        }
    }
    constexpr Varnode temporary(uint8_t size) {
        const uint32_t at = unique_;
        unique_ += 4;
        return {Space::Unique, size, at};
    }
    constexpr Varnode make(OpCode code, uint8_t size, std::initializer_list<Varnode> in) {
        const Varnode out = temporary(size);
        add(code, out, in);
        return out;
    }
    constexpr std::span<const Op> ops() const { return {ops_.data(), count_}; }
    constexpr uint32_t unique_bytes() const { return unique_; }

   private:
    std::array<Op, kCapacity> ops_{};
    size_t count_ = 0;
    uint32_t unique_ = 0;
};

// Runs a Block, its bytes in the core's order. Environment has read8 and write8 at an address in Ram, and
// user(which, a, b) for a CallOther.
template <class Environment, std::endian kOrder = std::endian::little>
class Evaluator {
   public:
    enum class Flow : uint8_t { Next, Branch, Call, Return };

    std::array<uint8_t, 0x80> registers{};
    Flow flow = Flow::Next;
    uint32_t target = 0;

    explicit constexpr Evaluator(Environment& environment) : env_(environment) {}

    constexpr uint32_t get(const Varnode& v) const {
        if (v.is_const()) {
            return v.offset;
        }
        uint32_t value = 0;
        for (unsigned k = 0; k < v.size; k++) {
            const uint32_t at = v.offset + k;
            const uint8_t byte = v.space == Space::Ram        ? env_.read8(at)
                                 : v.space == Space::Register ? registers.at(at)
                                                              : uniques_.at(at);
            // (one expression: a call or a statement more, and a static_assert of the C166's is over clang's limit)
            value |= uint32_t(byte) << (8 * (kOrder == std::endian::little ? k : v.size - 1 - k));
        }
        return value;
    }
    constexpr void set(const Varnode& v, uint32_t value) {
        for (unsigned k = 0; k < v.size; k++) {
            const uint32_t at = v.offset + k;
            const auto byte = uint8_t(value >> (8 * (kOrder == std::endian::little ? k : v.size - 1 - k)));
            switch (v.space) {
                case Space::Const: break;
                case Space::Ram: env_.write8(at, byte); break;
                case Space::Register: registers.at(at) = byte; break;
                case Space::Unique: uniques_.at(at) = byte; break;
            }
        }
    }

    constexpr void run(const Block& block) {
        for (const Op& op : block.ops()) {
            step(op);
            if (flow != Flow::Next) {
                return;
            }
        }
    }

   private:
    static constexpr int32_t extend(uint32_t v, unsigned size) {
        const unsigned shift = 32 - 8 * size;
        return int32_t(v << shift) >> shift;
    }
    constexpr void step(const Op& op) {
        const uint32_t a = op.inputs > 0 ? get(op.in[0]) : 0;
        const uint32_t b = op.inputs > 1 ? get(op.in[1]) : 0;
        const unsigned size = op.in[0].size;
        const uint32_t mask = mask_of(size);
        const uint32_t top = (mask >> 1) + 1;
        switch (op.code) {
            case OpCode::Copy: case OpCode::IntZext: set(op.out, a); return;
            case OpCode::Load: set(op.out, get({Space::Ram, op.out.size, a})); return;
            case OpCode::Store: set({Space::Ram, op.in[1].size, a}, b); return;
            case OpCode::Branch: go(Flow::Branch, op.in[0].offset); return;
            case OpCode::CBranch:
                if (b != 0) {
                    go(Flow::Branch, op.in[0].offset);
                }
                return;
            case OpCode::BranchInd: go(Flow::Branch, a); return;
            case OpCode::Call: go(Flow::Call, op.in[0].offset); return;
            case OpCode::CallInd: go(Flow::Call, a); return;
            case OpCode::Return: go(Flow::Return, 0); return;
            case OpCode::CallOther: set(op.out, env_.user(a, b, get(op.in[2]))); return;
            case OpCode::IntEqual: set(op.out, a == b); return;
            case OpCode::IntLess: set(op.out, a < b); return;
            case OpCode::IntSLess: set(op.out, extend(a, size) < extend(b, size)); return;
            case OpCode::IntSext: set(op.out, uint32_t(extend(a, size))); return;
            case OpCode::IntAdd: set(op.out, a + b); return;
            case OpCode::IntSub: set(op.out, a - b); return;
            case OpCode::IntCarry: set(op.out, ((a + b) & mask) < a); return;
            case OpCode::IntSCarry: set(op.out, (~(a ^ b) & (a ^ (a + b)) & top) != 0); return;
            case OpCode::IntSBorrow: set(op.out, ((a ^ b) & (a ^ (a - b)) & top) != 0); return;
            case OpCode::IntNegate: set(op.out, ~a); return;
            case OpCode::IntXor: case OpCode::BoolXor: set(op.out, a ^ b); return;
            case OpCode::IntAnd: case OpCode::BoolAnd: set(op.out, a & b); return;
            case OpCode::IntOr: case OpCode::BoolOr: set(op.out, a | b); return;
            case OpCode::IntLeft: set(op.out, b < 32 ? a << b : 0); return;
            case OpCode::IntRight: set(op.out, b < 32 ? a >> b : 0); return;
            case OpCode::IntSRight: set(op.out, uint32_t(extend(a, size) >> (b < 31 ? b : 31))); return;
            case OpCode::IntMult: set(op.out, a * b); return;
            case OpCode::IntDiv: set(op.out, b == 0 ? 0 : a / b); return;
            case OpCode::IntRem: set(op.out, b == 0 ? 0 : a % b); return;
            case OpCode::IntSDiv: set(op.out, b == 0 ? 0 : uint32_t(int64_t{extend(a, size)} / extend(b, size))); return;
            case OpCode::IntSRem: set(op.out, b == 0 ? 0 : uint32_t(int64_t{extend(a, size)} % extend(b, size))); return;
            case OpCode::BoolNegate: set(op.out, a ^ 1); return;
            case OpCode::Piece: set(op.out, (a << (8 * op.in[1].size)) | b); return;
            case OpCode::SubPiece: set(op.out, a >> (8 * b)); return;
            case OpCode::LzCount: set(op.out, uint32_t(std::countl_zero(a)) - (32 - 8 * size)); return;
        }
    }
    constexpr void go(Flow how, uint32_t where) {
        flow = how;
        target = where;
    }

    Environment& env_;
    std::array<uint8_t, 4 * Block::kCapacity> uniques_{};
};

}  // namespace sim::pcode
