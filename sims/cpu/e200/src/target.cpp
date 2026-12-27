#include "e200/target.h"

#include <utility>

#include "e200/decode.h"
#include "e200/isa.h"

namespace sim::e200 {

namespace {

using Row = common::Register<Machine>;

uint64_t read_general(Machine& m, size_t r) {
    return m.state.gpr[r];
}
void write_general(Machine& m, size_t r, uint64_t value) {
    m.state.gpr[r] = uint32_t(value);
}
constexpr auto kGeneralNames = common::indexed_names<32>("r", "", 0);
constexpr auto kGeneral = common::register_row<Machine>(kGeneralNames, read_general, write_general);

template <uint32_t CpuState::*kField>
constexpr Row field(std::string_view name) {
    return {.name = name,
            .read = [](Machine& m, size_t) { return uint64_t{m.state.*kField}; },
            .write = [](Machine& m, size_t, uint64_t value) { m.state.*kField = uint32_t(value); }};
}
// one that decides how addresses translate
template <uint32_t CpuState::*kField>
constexpr Row translating(std::string_view name) {
    Row row = field<kField>(name);
    row.write = [](Machine& m, size_t, uint64_t value) {
        m.state.*kField = uint32_t(value);
        m.translation_changed();
    };
    return row;
}
constexpr std::array<Row, 22> kSpecial{{
    {.name = "pc",
     .read = [](Machine& m, size_t) { return uint64_t{m.state.pc}; },
     .write = [](Machine& m, size_t, uint64_t value) { m.state.pc = uint32_t(value) & ~3u; }},
    field<&CpuState::lr>("lr"),
    field<&CpuState::ctr>("ctr"),
    field<&CpuState::cr>("cr"),
    field<&CpuState::xer>("xer"),
    translating<&CpuState::msr>("msr"),
    field<&CpuState::srr0>("srr0"),
    field<&CpuState::srr1>("srr1"),
    field<&CpuState::csrr0>("csrr0"),
    field<&CpuState::csrr1>("csrr1"),
    field<&CpuState::dear>("dear"),
    field<&CpuState::esr>("esr"),
    field<&CpuState::ivpr>("ivpr"),
    translating<&CpuState::pid0>("pid0"),
    field<&CpuState::spefscr>("spefscr"),
    field<&CpuState::tcr>("tcr"),
    field<&CpuState::tsr>("tsr"),
    field<&CpuState::hid0>("hid0"),
    {.name = "sp", .read = read_general, .write = write_general, .which = 1, .listed = false},
    {.name = "dec", .read = [](Machine& m, size_t) { return uint64_t{m.state.decrementer()}; }},
    {.name = "tb", .read = [](Machine& m, size_t) { return uint64_t{m.state.timebase()}; }},
    {.name = "cycles", .read = [](Machine& m, size_t) { return m.state.cycles; }},
}};
constexpr auto kRegisters = common::joined(kGeneral, kSpecial);
static_assert(common::registers_are_sound(kRegisters));

bool sets_lr(const Insn& in) {
    return (in.op == Op::B || in.op == Op::Bc || in.op == Op::Bclr || in.op == Op::Bcctr) && in.has(flag::kLk);
}

}  // namespace

Target::Target(Machine& machine, common::Symbols symbols) : CoreTarget(machine, kRegisters, std::move(symbols)) {
}

uint64_t Target::pc() const {
    return m_.state.pc;
}
uint64_t Target::stack_pointer() const {
    return m_.state.gpr[1];
}

bool Target::peek_byte(uint32_t address, uint8_t& value) {
    uint32_t v = 0;
    if (!m_.peek(address, 1, &v)) {
        return false;
    }
    value = uint8_t(v);
    return true;
}
bool Target::poke_byte(uint32_t address, uint8_t value) {
    return m_.poke(address, 1, value);
}

std::optional<uint32_t> Target::word(uint32_t ea) {
    uint32_t v = 0;
    return m_.peek(ea, 4, &v) ? std::optional(v) : std::nullopt;
}

common::Decoded Target::decode_at(uint32_t address) {
    const auto w = word(address);
    if (!w) {
        return nothing(4);
    }
    const Insn in = e200::decode(*w);
    return {.text = disassemble(in, address),
            .length = 4,
            .call = sets_lr(in),
            .ret = in.op == Op::Bclr && !in.has(flag::kLk)};
}

common::Stop Target::step(uint64_t max_ticks, bool& executed) {
    return m_.step_instruction(max_ticks, &executed);
}

bool Target::after_call(uint32_t ret) {
    const auto w = word(ret - 4);
    return w && sets_lr(e200::decode(*w));
}

std::vector<uint64_t> Target::return_addresses() {
    // LR (the innermost return, until the function saves it), then the LR save words up the back chain: each frame's
    // first word is the caller's stack pointer, and a function saves LR in its caller's frame at +4.
    std::vector<uint64_t> out;
    const CpuState& s = m_.state;
    if (s.lr != 0 && after_call(s.lr)) {
        out.push_back(s.lr);
    }
    uint32_t sp = s.gpr[1];
    for (int depth = 0; depth < 32 && out.size() < 16; ++depth) {
        const auto next = word(sp);
        if (!next || *next == 0 || *next <= sp) {
            break;
        }
        const auto ret = word(*next + 4);
        if (ret && after_call(*ret) && (out.empty() || out.back() != *ret)) {
            out.push_back(*ret);
        }
        sp = *next;
    }
    return out;
}

}  // namespace sim::e200
