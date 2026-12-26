#include "hc08/target.h"

#include <algorithm>
#include <utility>

#include "hc08/disasm.h"

namespace sim::hc08 {

namespace {

using Row = common::Register<Machine>;

constexpr std::array<Row, 8> kRegisters{{
    {.name = "pc",
     .read = [](Machine& m, size_t) { return uint64_t{m.cpu.pc}; },
     .write = [](Machine& m, size_t, uint64_t value) { m.cpu.pc = uint16_t(value); }},
    {.name = "a",
     .read = [](Machine& m, size_t) { return uint64_t{m.cpu.a}; },
     .write = [](Machine& m, size_t, uint64_t value) { m.cpu.a = uint8_t(value); }},
    {.name = "x",
     .read = [](Machine& m, size_t) { return uint64_t{m.cpu.x()}; },
     .write = [](Machine& m, size_t, uint64_t value) { m.cpu.set_x(uint8_t(value)); }},
    {.name = "h",
     .read = [](Machine& m, size_t) { return uint64_t{m.cpu.h()}; },
     .write = [](Machine& m, size_t, uint64_t value) { m.cpu.set_h(uint8_t(value)); }},
    {.name = "hx",
     .read = [](Machine& m, size_t) { return uint64_t{m.cpu.hx}; },
     .write = [](Machine& m, size_t, uint64_t value) { m.cpu.hx = uint16_t(value); }},
    {.name = "sp",
     .read = [](Machine& m, size_t) { return uint64_t{m.cpu.sp}; },
     .write = [](Machine& m, size_t, uint64_t value) { m.cpu.sp = uint16_t(value); }},
    {.name = "ccr",
     .read = [](Machine& m, size_t) { return uint64_t{m.cpu.ccr}; },
     .write = [](Machine& m, size_t, uint64_t value) { m.cpu.ccr = uint8_t(value | ccr::kOnes); }},
    {.name = "cycles", .read = [](Machine& m, size_t) { return m.cpu.cycles; }},
}};
static_assert(common::registers_are_sound(kRegisters));

}  // namespace

Target::Target(Machine& machine, common::Symbols symbols, Layout layout)
    : CoreTarget(machine, kRegisters, std::move(symbols)), layout_(layout) {
}

uint64_t Target::pc() const {
    return m_.cpu.pc;
}
uint64_t Target::stack_pointer() const {
    return m_.cpu.sp;
}

bool Target::peek_byte(uint32_t address, uint8_t& value) {
    value = m_.peek(uint16_t(address));
    return true;
}
bool Target::poke_byte(uint32_t address, uint8_t value) {
    m_.poke(uint16_t(address), value);
    return true;
}

common::Decoded Target::decode_at(uint32_t address) {
    const auto pc = uint16_t(address);
    const Insn insn = hc08::decode(pc, [this](uint16_t a) { return m_.mem.bytes[a]; });
    return {.text = disassemble(insn, pc),
            .length = insn.length,
            .call = insn.op == Op::Jsr || insn.op == Op::Bsr,
            .ret = insn.op == Op::Rts};
}

common::Stop Target::step(uint64_t max_ticks, bool& executed) {
    // A tick is a fraction of a cycle and a sleeping CPU's time jumps, so an instruction ran when the cycles moved.
    const uint64_t cycles = m_.cpu.cycles;
    const uint64_t end = common::later(m_.now(), max_ticks);
    while (m_.cpu.cycles == cycles && m_.now() < end) {
        const common::Stop stop = m_.run_until(m_.now() + 1);
        executed = m_.cpu.cycles != cycles;
        if (stop.kind == StopKind::Watch) {
            m_.skip_pc_once(stop.pc);  // a step passes a watched pc
        } else if (stop.kind == StopKind::Break || stop.kind == StopKind::Exit) {
            return stop;
        }
    }
    return {StopKind::Limit, m_.cpu.pc};
}

std::vector<uint64_t> Target::return_addresses() {
    // words on the stack that follow a JSR/BSR
    std::vector<uint64_t> out;
    const auto byte = [this](uint32_t a) { return m_.mem.bytes[a & 0xFFFF]; };
    const uint32_t top = std::max(m_.cpu.sp, layout_.stack_top);
    for (uint32_t a = uint32_t{m_.cpu.sp} + 1; a + 1 <= top && out.size() < 15; a++) {
        const uint32_t ret = (uint32_t{byte(a)} << 8) | byte(a + 1);
        if (ret < layout_.code_start) {
            continue;
        }
        const bool after_call = byte(ret - 3) == 0xCD || byte(ret - 3) == 0xDD || byte(ret - 2) == 0xAD ||
                                byte(ret - 2) == 0xBD || byte(ret - 2) == 0xED || byte(ret - 1) == 0xFD;
        if (after_call) {
            out.push_back(ret);
            a++;
        }
    }
    return out;
}

std::optional<double> Target::read_device_name(const std::string& name, std::string& error) {
    if (const auto signal = DebugTarget::read_device_name(name, error)) {
        return signal;
    }
    const size_t dot = name.find('.');
    if (dot == std::string::npos) {
        return std::nullopt;
    }
    const std::string device_name = name.substr(0, dot);
    const std::string register_name = name.substr(dot + 1);
    auto* const device = dynamic_cast<Periph*>(m_.find(device_name));
    if (device == nullptr) {
        return std::nullopt;
    }
    for (const DeviceRegister& r : device->registers()) {
        if (r.name == register_name) {
            device->sync(m_.now());
            return device->peek(r.offset);
        }
    }
    error = name + ": " + device_name + " has no register " + register_name;
    return std::nullopt;
}

}  // namespace sim::hc08
