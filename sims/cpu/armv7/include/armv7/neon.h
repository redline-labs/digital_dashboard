// Advanced SIMD data processing (ARMv7-A A7.4). What each operation is called and what its operands are is a table
// here, for the disassembler and lift.h; what it does with the elements is execute(). Integer saturation sets FPSCR.QC;
// floating point runs with the standard FPSCR value (fp::neon_env) and accumulates its flags in the real FPSCR.
//
// What only moves things is in semantics.h, and so are most loads and stores.
#pragma once

#include <array>
#include <cstdint>
#include <string_view>

#include "armv7/cpu_state.h"
#include "armv7/isa.h"

namespace sim::armv7::neon {

// Executes `in` (one of the NeonThreeSame .. NeonTbl families). False: the encoding is UNDEFINED after all, or not
// here.
bool execute(CpuState& s, const Insn& in);

// What the elements are taken for, as the type behind an instruction's name says it.
enum class Kind : uint8_t {
    Bits,     // .32
    Integer,  // .i32: the same with a sign and without
    Either,   // .s32, or .u32 with flag::kUnsigned
    Signed, Float, Polynomial,
    Named,  // the name has it
};
// What the operands are. D and Q are registers of 64 and of 128 bits; without a word on it, all are of one length.
enum class Form : uint8_t {
    Same,         // d, n, m
    Reversed,     // d, m, n
    Long,         // Q, D, D
    Wide,         // Q, Q, D
    Narrow,       // D, Q, Q
    Scalar,       // d, n, element of m
    LongScalar,   // Q, D, element of m
    Shift,        // d, m, #n
    LongShift,    // Q, D, #n
    NarrowShift,  // D, Q, #n
    Unary,        // d, m
    LongUnary,    // Q, D
    NarrowUnary,  // D, Q
    WithZero,     // d, m, #0
    Exchange,     // d, m: both are written
    Extract,      // d, n, m, #bytes
    Table,        // D, one to four D, D
    Immediate, Repeat, Structure,
};
struct Operation {
    std::string_view name;
    Kind kind = Kind::Bits;
    Form form = Form::Same;
    bool keeps = false;  // the destination is an operand, too
};

constexpr Operation operation(NeonOp op) {
    using enum Kind;
    using enum Form;
    constexpr bool kKeeps = true;
    switch (op) {
        case NeonOp::Vhadd: return {"vhadd", Either};
        case NeonOp::Vqadd: return {"vqadd", Either};
        case NeonOp::Vrhadd: return {"vrhadd", Either};
        case NeonOp::Vand: return {"vand"};
        case NeonOp::Vbic: return {"vbic"};
        case NeonOp::Vorr: return {"vorr"};
        case NeonOp::Vorn: return {"vorn"};
        case NeonOp::Veor: return {"veor"};
        case NeonOp::Vbsl: return {"vbsl", Bits, Same, kKeeps};
        case NeonOp::Vbit: return {"vbit", Bits, Same, kKeeps};
        case NeonOp::Vbif: return {"vbif", Bits, Same, kKeeps};
        case NeonOp::Vhsub: return {"vhsub", Either};
        case NeonOp::Vqsub: return {"vqsub", Either};
        case NeonOp::Vcgt: return {"vcgt", Either};
        case NeonOp::Vcge: return {"vcge", Either};
        case NeonOp::Vshl: return {"vshl", Either, Reversed};
        case NeonOp::Vqshl: return {"vqshl", Either, Reversed};
        case NeonOp::Vrshl: return {"vrshl", Either, Reversed};
        case NeonOp::Vqrshl: return {"vqrshl", Either, Reversed};
        case NeonOp::Vmax: return {"vmax", Either};
        case NeonOp::Vmin: return {"vmin", Either};
        case NeonOp::Vabd: return {"vabd", Either};
        case NeonOp::Vaba: return {"vaba", Either, Same, kKeeps};
        case NeonOp::Vadd: return {"vadd", Integer};
        case NeonOp::Vsub: return {"vsub", Integer};
        case NeonOp::Vtst: return {"vtst"};
        case NeonOp::Vceq: return {"vceq", Integer};
        case NeonOp::Vmla: return {"vmla", Integer, Same, kKeeps};
        case NeonOp::Vmls: return {"vmls", Integer, Same, kKeeps};
        case NeonOp::Vmul: return {"vmul", Integer};
        case NeonOp::Vmulp: return {"vmul", Polynomial};
        case NeonOp::Vpmax: return {"vpmax", Either};
        case NeonOp::Vpmin: return {"vpmin", Either};
        case NeonOp::Vqdmulh: return {"vqdmulh", Signed};
        case NeonOp::Vqrdmulh: return {"vqrdmulh", Signed};
        case NeonOp::Vpadd: return {"vpadd", Integer};
        case NeonOp::VaddF: return {"vadd", Float};
        case NeonOp::VsubF: return {"vsub", Float};
        case NeonOp::VpaddF: return {"vpadd", Float};
        case NeonOp::VabdF: return {"vabd", Float};
        case NeonOp::VmlaF: return {"vmla", Float, Same, kKeeps};
        case NeonOp::VmlsF: return {"vmls", Float, Same, kKeeps};
        case NeonOp::VmulF: return {"vmul", Float};
        case NeonOp::VceqF: return {"vceq", Float};
        case NeonOp::VcgeF: return {"vcge", Float};
        case NeonOp::VcgtF: return {"vcgt", Float};
        case NeonOp::VacgeF: return {"vacge", Float};
        case NeonOp::VacgtF: return {"vacgt", Float};
        case NeonOp::VmaxF: return {"vmax", Float};
        case NeonOp::VminF: return {"vmin", Float};
        case NeonOp::VpmaxF: return {"vpmax", Float};
        case NeonOp::VpminF: return {"vpmin", Float};
        case NeonOp::VrecpsF: return {"vrecps", Float};
        case NeonOp::VrsqrtsF: return {"vrsqrts", Float};
        case NeonOp::Vaddl: return {"vaddl", Either, Long};
        case NeonOp::Vaddw: return {"vaddw", Either, Wide};
        case NeonOp::Vsubl: return {"vsubl", Either, Long};
        case NeonOp::Vsubw: return {"vsubw", Either, Wide};
        case NeonOp::Vaddhn: return {"vaddhn", Integer, Narrow};
        case NeonOp::Vraddhn: return {"vraddhn", Integer, Narrow};
        case NeonOp::Vabal: return {"vabal", Either, Long, kKeeps};
        case NeonOp::Vsubhn: return {"vsubhn", Integer, Narrow};
        case NeonOp::Vrsubhn: return {"vrsubhn", Integer, Narrow};
        case NeonOp::Vabdl: return {"vabdl", Either, Long};
        case NeonOp::Vmlal: return {"vmlal", Either, Long, kKeeps};
        case NeonOp::Vmlsl: return {"vmlsl", Either, Long, kKeeps};
        case NeonOp::Vqdmlal: return {"vqdmlal", Signed, Long, kKeeps};
        case NeonOp::Vqdmlsl: return {"vqdmlsl", Signed, Long, kKeeps};
        case NeonOp::Vmull: return {"vmull", Either, Long};
        case NeonOp::Vqdmull: return {"vqdmull", Signed, Long};
        case NeonOp::Vmullp: return {"vmull", Polynomial, Long};
        case NeonOp::VmlaS: return {"vmla", Integer, Scalar, kKeeps};
        case NeonOp::VmlsS: return {"vmls", Integer, Scalar, kKeeps};
        case NeonOp::VmlalS: return {"vmlal", Either, LongScalar, kKeeps};
        case NeonOp::VmlslS: return {"vmlsl", Either, LongScalar, kKeeps};
        case NeonOp::VqdmlalS: return {"vqdmlal", Signed, LongScalar, kKeeps};
        case NeonOp::VqdmlslS: return {"vqdmlsl", Signed, LongScalar, kKeeps};
        case NeonOp::VmulS: return {"vmul", Integer, Scalar};
        case NeonOp::VmullS: return {"vmull", Either, LongScalar};
        case NeonOp::VqdmullS: return {"vqdmull", Signed, LongScalar};
        case NeonOp::VqdmulhS: return {"vqdmulh", Signed, Scalar};
        case NeonOp::VqrdmulhS: return {"vqrdmulh", Signed, Scalar};
        case NeonOp::VmlaSF: return {"vmla", Float, Scalar, kKeeps};
        case NeonOp::VmlsSF: return {"vmls", Float, Scalar, kKeeps};
        case NeonOp::VmulSF: return {"vmul", Float, Scalar};
        case NeonOp::Vshr: return {"vshr", Either, Shift};
        case NeonOp::Vsra: return {"vsra", Either, Shift, kKeeps};
        case NeonOp::Vrshr: return {"vrshr", Either, Shift};
        case NeonOp::Vrsra: return {"vrsra", Either, Shift, kKeeps};
        case NeonOp::Vsri: return {"vsri", Bits, Shift, kKeeps};
        case NeonOp::VshlI: return {"vshl", Integer, Shift};
        case NeonOp::Vsli: return {"vsli", Bits, Shift, kKeeps};
        case NeonOp::Vqshlu: return {"vqshlu", Signed, Shift};
        case NeonOp::VqshlI: return {"vqshl", Either, Shift};
        case NeonOp::Vshrn: return {"vshrn", Integer, NarrowShift};
        case NeonOp::Vrshrn: return {"vrshrn", Integer, NarrowShift};
        case NeonOp::Vqshrn: return {"vqshrn", Either, NarrowShift};
        case NeonOp::Vqrshrn: return {"vqrshrn", Either, NarrowShift};
        case NeonOp::Vqshrun: return {"vqshrun", Signed, NarrowShift};
        case NeonOp::Vqrshrun: return {"vqrshrun", Signed, NarrowShift};
        case NeonOp::Vshll: return {"vshll", Either, LongShift};
        case NeonOp::VcvtFixedToF: return {"vcvt.f32", Either, Shift};
        case NeonOp::VcvtFToFixed: return {"vcvt", Either, Shift};  // (and .f32 after the type)
        case NeonOp::Vrev64: return {"vrev64", Bits, Unary};
        case NeonOp::Vrev32: return {"vrev32", Bits, Unary};
        case NeonOp::Vrev16: return {"vrev16", Bits, Unary};
        case NeonOp::Vpaddl: return {"vpaddl", Either, Unary};
        case NeonOp::Vcls: return {"vcls", Signed, Unary};
        case NeonOp::Vclz: return {"vclz", Integer, Unary};
        case NeonOp::Vcnt: return {"vcnt", Bits, Unary};
        case NeonOp::Vmvn: return {"vmvn", Bits, Unary};
        case NeonOp::Vpadal: return {"vpadal", Either, Unary, kKeeps};
        case NeonOp::Vqabs: return {"vqabs", Signed, Unary};
        case NeonOp::Vqneg: return {"vqneg", Signed, Unary};
        case NeonOp::Vcgt0: return {"vcgt", Signed, WithZero};
        case NeonOp::Vcge0: return {"vcge", Signed, WithZero};
        case NeonOp::Vceq0: return {"vceq", Integer, WithZero};
        case NeonOp::Vcle0: return {"vcle", Signed, WithZero};
        case NeonOp::Vclt0: return {"vclt", Signed, WithZero};
        case NeonOp::Vabs: return {"vabs", Signed, Unary};
        case NeonOp::Vneg: return {"vneg", Signed, Unary};
        case NeonOp::Vcgt0F: return {"vcgt", Float, WithZero};
        case NeonOp::Vcge0F: return {"vcge", Float, WithZero};
        case NeonOp::Vceq0F: return {"vceq", Float, WithZero};
        case NeonOp::Vcle0F: return {"vcle", Float, WithZero};
        case NeonOp::Vclt0F: return {"vclt", Float, WithZero};
        case NeonOp::VabsF: return {"vabs", Float, Unary};
        case NeonOp::VnegF: return {"vneg", Float, Unary};
        case NeonOp::Vswp: return {"vswp", Bits, Exchange, kKeeps};
        case NeonOp::Vtrn: return {"vtrn", Bits, Exchange, kKeeps};
        case NeonOp::Vuzp: return {"vuzp", Bits, Exchange, kKeeps};
        case NeonOp::Vzip: return {"vzip", Bits, Exchange, kKeeps};
        case NeonOp::Vmovn: return {"vmovn", Integer, NarrowUnary};
        case NeonOp::Vqmovun: return {"vqmovun", Signed, NarrowUnary};
        case NeonOp::Vqmovn: return {"vqmovn", Either, NarrowUnary};
        case NeonOp::VshllMax: return {"vshll", Integer, LongShift};
        case NeonOp::VcvtF16ToF32: return {"vcvt.f32.f16", Named, LongUnary};
        case NeonOp::VcvtF32ToF16: return {"vcvt.f16.f32", Named, NarrowUnary};
        case NeonOp::Vrecpe: return {"vrecpe.u32", Named, Unary};
        case NeonOp::Vrsqrte: return {"vrsqrte.u32", Named, Unary};
        case NeonOp::VrecpeF: return {"vrecpe", Float, Unary};
        case NeonOp::VrsqrteF: return {"vrsqrte", Float, Unary};
        case NeonOp::VcvtFToS: return {"vcvt.s32.f32", Named, Unary};
        case NeonOp::VcvtFToU: return {"vcvt.u32.f32", Named, Unary};
        case NeonOp::VcvtSToF: return {"vcvt.f32.s32", Named, Unary};
        case NeonOp::VcvtUToF: return {"vcvt.f32.u32", Named, Unary};
        case NeonOp::VmovI: return {"vmov", Integer, Immediate};
        case NeonOp::VorrI: return {"vorr", Integer, Immediate, kKeeps};
        case NeonOp::VmvnI: return {"vmvn", Integer, Immediate};
        case NeonOp::VbicI: return {"vbic", Integer, Immediate, kKeeps};
        case NeonOp::Vext: return {"vext", Bits, Extract};
        case NeonOp::Vtbl: return {"vtbl", Bits, Table};
        case NeonOp::Vtbx: return {"vtbx", Bits, Table, kKeeps};
        case NeonOp::VdupScalar: return {"vdup", Bits, Repeat};
        case NeonOp::VdupCore: return {"vdup", Bits, Repeat};
        case NeonOp::Vld: return {"vld", Bits, Structure};
        case NeonOp::Vst: return {"vst", Bits, Structure};
        case NeonOp::Count_: break;
    }
    return {"?"};
}

// The bytes of each operand, 0 for one that there is not. Of a table n is all of its registers.
struct Lengths {
    uint8_t d = 0, n = 0, m = 0;
};
constexpr Lengths lengths(const Insn& in) {
    const uint8_t all = in.has(flag::kQuad) ? 16 : 8;
    switch (operation(NeonOp(in.sub)).form) {
        case Form::Same: case Form::Reversed: case Form::Extract: return {all, all, all};
        case Form::Long: return {16, 8, 8};
        case Form::Wide: return {16, 16, 8};
        case Form::Narrow: return {8, 16, 16};
        case Form::Scalar: return {all, all, in.size};
        case Form::LongScalar: return {16, 8, in.size};
        case Form::Shift: case Form::Unary: case Form::WithZero: case Form::Exchange: return {all, 0, all};
        case Form::LongShift: case Form::LongUnary: return {16, 0, 8};
        case Form::NarrowShift: case Form::NarrowUnary: return {8, 0, 16};
        case Form::Table: return {8, uint8_t(8 * in.imm), 8};
        case Form::Immediate: case Form::Repeat: case Form::Structure: break;
    }
    return {all, 0, 0};
}

// The immediate behind the operands, if the form has one.
constexpr uint32_t number(const Insn& in) {
    const Form form = operation(NeonOp(in.sub)).form;
    return NeonOp(in.sub) == NeonOp::VshllMax ? 8u * in.size : form == Form::Extract ? in.imm : in.imm2;
}

// What an operation is called where a name can have no dots: vadd_f, vmax_u; the bits of an element are an operand.
struct Name {
    std::array<char, 16> text{};
    uint8_t size = 0;
    constexpr void add(std::string_view more) {
        for (const char c : more) {
            text.at(size++) = c == '.' ? '_' : c;
        }
    }
    constexpr std::string_view view() const { return {text.data(), size}; }
};
constexpr Name plain_name(NeonOp op, bool is_unsigned) {
    const Operation what = operation(op);
    Name name;
    name.add(what.name);
    if (op == NeonOp::VcvtFixedToF || op == NeonOp::VcvtFToFixed) {
        name.add(is_unsigned ? ".u32" : ".s32");
        name.add(op == NeonOp::VcvtFToFixed ? ".f32" : "");
        return name;
    }
    switch (what.kind) {
        case Kind::Either: name.add(is_unsigned ? "_u" : ""); break;
        case Kind::Float: name.add("_f"); break;
        case Kind::Polynomial: name.add("_p"); break;
        case Kind::Bits: case Kind::Integer: case Kind::Signed: case Kind::Named: break;
    }
    return name;
}
static_assert(plain_name(NeonOp::Vmax, true).view() == "vmax_u" && plain_name(NeonOp::Vadd, true).view() == "vadd" &&
              plain_name(NeonOp::VcvtFToFixed, true).view() == "vcvt_u32_f32");

// The names, each once: VMLA by a scalar is a vmla like the others. `number` is by the operation, twice, and then
// whether it is unsigned.
struct Names {
    std::array<uint16_t, 2 * size_t(NeonOp::Count_)> number{};
    std::array<Name, 2 * size_t(NeonOp::Count_)> name{};
    size_t count = 0;
};
inline constexpr Names kNames = [] {
    Names all;
    for (size_t k = 0; k < all.number.size(); ++k) {
        const Name name = plain_name(NeonOp(k / 2), k % 2 != 0);
        size_t at = 0;
        while (at < all.count && all.name.at(at).view() != name.view()) {
            ++at;
        }
        if (at == all.count) {
            all.name.at(all.count++) = name;
        }
        all.number.at(k) = uint16_t(at);
    }
    return all;
}();

}  // namespace sim::armv7::neon
