#include "hcs12/target.h"

#include <algorithm>
#include <utility>

#include "common/sha256.h"
#include "hcs12/disasm.h"

namespace sim::hcs12 {

namespace {

using Row = common::Register<Machine>;

template <uint16_t CpuState::*kField>
constexpr Row word(std::string_view name) {
    return {.name = name,
            .read = [](Machine& m, size_t) { return uint64_t{m.cpu.*kField}; },
            .write = [](Machine& m, size_t, uint64_t value) { m.cpu.*kField = uint16_t(value); }};
}

constexpr std::array<Row, 9> kRegisters{{
    word<&CpuState::pc>("pc"),
    word<&CpuState::d>("d"),
    {.name = "a",
     .read = [](Machine& m, size_t) { return uint64_t{m.cpu.a()}; },
     .write = [](Machine& m, size_t, uint64_t value) { m.cpu.set_a(uint8_t(value)); }},
    {.name = "b",
     .read = [](Machine& m, size_t) { return uint64_t{m.cpu.b()}; },
     .write = [](Machine& m, size_t, uint64_t value) { m.cpu.set_b(uint8_t(value)); }},
    word<&CpuState::x>("x"),
    word<&CpuState::y>("y"),
    word<&CpuState::sp>("sp"),
    {.name = "ccr",
     .read = [](Machine& m, size_t) { return uint64_t{m.cpu.ccr}; },
     .write = [](Machine& m, size_t, uint64_t value) { m.cpu.ccr = uint8_t(value); }},
    {.name = "cycles", .read = [](Machine& m, size_t) { return m.cpu.cycles; }},
}};
static_assert(common::registers_are_sound(kRegisters));

}  // namespace

std::string firmware_hash(std::span<const uint8_t> code) {
    common::Sha256 hash;
    hash.add(code);
    return hash.hex();
}

Target::Target(Machine& machine, common::Symbols symbols, Layout layout, Identity identity)
    : RecordingTarget(machine, kRegisters, std::move(symbols), std::move(identity)), layout_(layout) {
}

std::unique_ptr<Recorder> Target::make_recorder() const {
    return std::make_unique<Recorder>(layout_.stack_top);
}

uint64_t Target::pc() const {
    return m_.cpu.pc;
}
uint64_t Target::stack_pointer() const {
    return m_.cpu.sp;
}

bool Target::peek_byte(uint32_t address, uint8_t& value) {
    value = m_.peek(uint16_t(address));
    return m_.mem.region(uint16_t(address)) != Region::Unmapped;
}
bool Target::poke_byte(uint32_t address, uint8_t value) {
    m_.poke(uint16_t(address), value);
    return m_.mem.region(uint16_t(address)) != Region::Unmapped;
}

common::Decoded Target::decode_at(uint32_t address) {
    const Insn in = hcs12::decode(uint16_t(address), [this](uint16_t a) { return m_.fetch(a); });
    return {.text = disassemble(in),
            .length = in.length,
            .call = in.op == Op::Jsr || in.op == Op::Bsr || in.op == Op::Call,
            .ret = in.op == Op::Rts || in.op == Op::Rtc};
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
    // words on the stack that follow a JSR or BSR
    std::vector<uint64_t> out;
    const auto fetch = [this](uint16_t a) { return m_.fetch(a); };
    const uint32_t top = std::max(m_.cpu.sp, layout_.stack_top);
    for (uint32_t a = m_.cpu.sp; a + 1 < top && out.size() < 15; a++) {
        const auto ret = uint16_t((fetch(uint16_t(a)) << 8) | fetch(uint16_t(a + 1)));
        if (ret < layout_.code_start) {
            continue;
        }
        if (is_after_call(ret, fetch)) {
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
            uint32_t value = 0;
            for (uint16_t k = 0; k < r.bytes; k++) {
                value = (value << 8) | device->peek(uint16_t(r.offset + k));
            }
            return value;
        }
    }
    error = name + ": " + device_name + " has no register " + register_name;
    return std::nullopt;
}

}  // namespace sim::hcs12
