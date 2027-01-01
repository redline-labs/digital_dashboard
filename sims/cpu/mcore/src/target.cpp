#include "mcore/target.h"

#include <algorithm>
#include <array>
#include <numeric>
#include <utility>

#include "common/sha256.h"
#include "mcore/decode.h"

namespace sim::mcore {

namespace {

using Row = common::Register<Machine>;

constexpr auto kGeneralNames = common::indexed_names<kRegisters>("r", "", 0);
constexpr auto kGeneral = common::register_row<Machine>(
    kGeneralNames, [](Machine& m, size_t n) { return uint64_t{m.cpu.r[n]}; },
    [](Machine& m, size_t n, uint64_t value) { m.cpu.r[n] = uint32_t(value); });
// The file that is not in use.
constexpr auto kOtherNames = common::indexed_names<kRegisters>("other_r", "", 0);
constexpr auto kOther = common::register_row<Machine>(
    kOtherNames, [](Machine& m, size_t n) { return uint64_t{m.cpu.alternate[n]}; },
    [](Machine& m, size_t n, uint64_t value) { m.cpu.alternate[n] = uint32_t(value); }, false);

constexpr Row control_register(std::string_view name, uint32_t number) {
    return {.name = name,
            .read = [](Machine& m, size_t n) { return uint64_t{m.cpu.cr[n]}; },
            .write = [](Machine& m, size_t n, uint64_t value) { m.cpu.cr[n] = uint32_t(value); },
            .which = number};
}
constexpr std::array<Row, 14> kSpecial{{
    {.name = "pc",
     .read = [](Machine& m, size_t) { return uint64_t{m.cpu.pc}; },
     .write = [](Machine& m, size_t, uint64_t value) { m.set_pc(uint32_t(value)); }},
    {.name = "psr",
     .read = [](Machine& m, size_t) { return uint64_t{m.cpu.read_psr()}; },
     .write =
         [](Machine& m, size_t, uint64_t value) {
             m.cpu.write_psr(uint32_t(value) & psr::kWritable);
             m.irq_changed();
         }},
    control_register("vbr", control::kVbr),
    control_register("epsr", control::kEpsr),
    control_register("fpsr", control::kFpsr),
    control_register("epc", control::kEpc),
    control_register("fpc", control::kFpc),
    control_register("ss0", 6),
    control_register("ss1", 7),
    control_register("ss2", 8),
    control_register("ss3", 9),
    control_register("ss4", 10),
    {.name = "sp",
     .read = [](Machine& m, size_t n) { return uint64_t{m.cpu.r[n]}; },
     .write = [](Machine& m, size_t n, uint64_t value) { m.cpu.r[n] = uint32_t(value); },
     .which = kStackPointer,
     .listed = false},
    {.name = "cycles", .read = [](Machine& m, size_t) { return m.cpu.cycles; }},
}};
constexpr auto kRegisterTable = common::joined(kGeneral, kOther, kSpecial);
static_assert(common::registers_are_sound(kRegisterTable));

bool is_call(Op op) {
    return op == Op::Bsr || op == Op::Jsr || op == Op::Jsri;
}

uint64_t exceptions(const Machine& m) {
    const auto& counts = m.records().exceptions;
    return std::accumulate(counts.begin(), counts.end(), uint64_t{0});
}

}  // namespace

std::string firmware_hash(Machine& machine) {
    common::Sha256 hash;
    if (const MemoryMap::Region* const flash = machine.mem.rom_at(0)) {
        hash.add(flash->bytes);
    }
    return hash.hex();
}

Target::Target(Machine& machine, common::Symbols symbols, std::string board)
    : RecordingTarget(machine, kRegisterTable, std::move(symbols),
                      {.board = std::move(board), .firmware = firmware_hash(machine)}) {
}

uint64_t Target::pc() const {
    return m_.cpu.pc;
}
uint64_t Target::stack_pointer() const {
    return m_.cpu.r[kStackPointer];
}

bool Target::peek_byte(uint32_t address, uint8_t& value) {
    return m_.peek(address, value);
}
bool Target::poke_byte(uint32_t address, uint8_t value) {
    return m_.poke(address, value);
}

common::Decoded Target::decode_at(uint32_t address) {
    std::array<uint8_t, kInstructionSize> bytes{};
    if ((address & 1) != 0 || !m_.peek(address, bytes)) {
        return nothing(kInstructionSize);
    }
    const uint16_t word = load_be16(bytes.data());
    const Insn insn = mcore::decode(word, address);
    return {.text = disassemble(word, address),
            .length = kInstructionSize,
            .call = is_call(insn.op),
            .ret = (insn.op == Op::Jmp && insn.x == kLinkRegister) || insn.op == Op::Rte || insn.op == Op::Rfi};
}

common::Stop Target::step(uint64_t max_ticks, bool& executed) {
    const uint64_t before = exceptions(m_);
    const common::Stop stop = m_.step_instruction(common::later(m_.now(), max_ticks), executed);
    interrupted_ = exceptions(m_) != before;
    return stop;
}

bool Target::after_call(uint32_t address) {
    std::array<uint8_t, kInstructionSize> bytes{};
    return address >= kInstructionSize && (address & 1) == 0 && m_.peek(address - kInstructionSize, bytes) &&
           is_call(mcore::decode(load_be16(bytes.data()), address - kInstructionSize).op);
}

std::vector<uint64_t> Target::return_addresses() {
    constexpr uint32_t kStackWords = 256;
    constexpr size_t kMost = 16;
    std::vector<uint64_t> out;
    if (after_call(m_.cpu.r[kLinkRegister])) {
        out.push_back(m_.cpu.r[kLinkRegister]);
    }
    const uint32_t stack = m_.cpu.r[kStackPointer] & ~3u;
    for (uint32_t n = 0; n < kStackWords && out.size() < kMost; n++) {
        std::array<uint8_t, 4> bytes{};
        if (!m_.peek(stack + 4 * n, bytes)) {
            break;
        }
        const uint32_t word = load_be32(bytes.data());
        // (r15 is often what has just been saved)
        if (after_call(word) && (out.empty() || out.back() != word)) {
            out.push_back(word);
        }
    }
    return out;
}

}  // namespace sim::mcore
