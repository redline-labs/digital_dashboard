#include "avr/target.h"

#include <array>
#include <utility>

#include "avr/isa.h"
#include "common/sha256.h"

namespace sim::avr {

namespace {

using Row = common::Register<Machine>;

constexpr auto kGeneralNames = common::indexed_names<32>("r", "", 0);
constexpr auto kGeneral = common::register_row<Machine>(
    kGeneralNames, [](Machine& m, size_t r) { return uint64_t{m.cpu().data[r]}; },
    [](Machine& m, size_t r, uint64_t value) { m.cpu().data[r] = uint8_t(value); });

uint64_t read_word(Machine& m, size_t low) {
    return m.cpu().word(uint16_t(low));
}
void write_word(Machine& m, size_t low, uint64_t value) {
    m.cpu().set_word(uint16_t(low), uint16_t(value));
}
constexpr std::array<Row, 7> kSpecial{{
    {.name = "X", .read = read_word, .write = write_word, .which = kX},
    {.name = "Y", .read = read_word, .write = write_word, .which = kY},
    {.name = "Z", .read = read_word, .write = write_word, .which = kZ},
    {.name = "sp", .read = read_word, .write = write_word, .which = kSpl},
    {.name = "sreg",
     .read = [](Machine& m, size_t) { return uint64_t{m.cpu().data[kSreg]}; },
     .write = [](Machine& m, size_t, uint64_t value) { m.cpu().data[kSreg] = uint8_t(value); }},
    {.name = "pc",
     .read = [](Machine& m, size_t) { return uint64_t{m.cpu().pc} * 2; },
     .write = [](Machine& m, size_t, uint64_t value) { m.cpu().pc = uint32_t(value / 2) & kPcMask; }},
    {.name = "cycles", .read = [](Machine& m, size_t) { return m.cpu().cycles; }},
}};
constexpr auto kRegisters = common::joined(kGeneral, kSpecial);
static_assert(common::registers_are_sound(kRegisters));

constexpr uint32_t kFlashBytes = uint32_t{kFlashWords} * 2;

}  // namespace

std::string firmware_hash(const Core& core) {
    common::Sha256 hash;
    for (const uint16_t word : core.flash) {
        hash.add(std::array{uint8_t(word), uint8_t(word >> 8)});
    }
    return hash.hex();
}

Target::Target(Machine& machine, common::Symbols symbols)
    : CoreTarget(machine, kRegisters, std::move(symbols)), firmware_(firmware_hash(machine.core())) {
}

uint64_t Target::pc() const {
    return address_of(m_.cpu().pc);
}
uint64_t Target::stack_pointer() const {
    return kDataBase + m_.cpu().sp();
}

bool Target::in_data(uint32_t address) const {
    return address >= kDataBase && address - kDataBase < kSramBase + m_.cfg.sram_size;
}

bool Target::peek_byte(uint32_t address, uint8_t& value) {
    if (address < kFlashBytes) {
        value = uint8_t(m_.core().flash[address / 2] >> (8 * (address & 1)));
        return true;
    }
    if (!in_data(address)) {
        return false;
    }
    value = m_.peek(uint16_t(address - kDataBase));
    return true;
}

bool Target::poke_byte(uint32_t address, uint8_t value) {
    if (!in_data(address)) {
        return false;  // the flash is the image's
    }
    m_.poke(uint16_t(address - kDataBase), value);
    return true;
}

Insn Target::insn(uint32_t word) const {
    const auto& flash = m_.core().flash;
    return avr::decode(flash[word & kPcMask], flash[(word + 1) & kPcMask]);
}

common::Decoded Target::decode_at(uint32_t address) {
    if (address >= kFlashBytes || (address & 1) != 0) {
        return nothing(2);
    }
    const Insn in = insn(address / 2);
    return {.text = disassemble(in, uint16_t(address / 2)),
            .length = in.words * 2u,
            .call = in.op == Op::Rcall || in.op == Op::Call || in.op == Op::Icall,
            .ret = in.op == Op::Ret || in.op == Op::Reti};
}

common::Stop Target::step(uint64_t max_ticks, bool& executed) {
    return step_by_ticks(max_ticks, executed);
}

bool Target::after_call(uint32_t ret) const {
    if (ret == 0 || ret >= kFlashWords) {
        return false;
    }
    const Op one = insn(ret - 1).op;
    return one == Op::Rcall || one == Op::Icall || (ret >= 2 && insn(ret - 2).op == Op::Call);
}

std::vector<uint64_t> Target::return_addresses() {
    // There is no frame pointer to follow: every two bytes on the stack that point behind a call, high byte first.
    std::vector<uint64_t> out;
    const CpuState& s = m_.cpu();
    const uint32_t top = kSramBase + m_.cfg.sram_size;
    for (uint32_t a = s.sp() + 1u; a + 1 < top && out.size() < 16; a++) {
        const uint32_t ret = (uint32_t{s.data[a]} << 8) | s.data[a + 1];
        if (after_call(ret)) {
            out.push_back(address_of(ret));
            a++;
        }
    }
    return out;
}

}  // namespace sim::avr
