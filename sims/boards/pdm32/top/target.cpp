#include "pdm32/top/target.h"

#include <algorithm>
#include <array>
#include <regex>
#include <stdexcept>

#include "common/time.h"
#include "dbc_parser/decode.h"
#include "hc08/disasm.h"
#include "host/control.h"
#include "pdm32/top/signals.h"

namespace sim::pdm32 {

namespace {

const std::regex kDeviceRegister(R"(^([a-z][a-z0-9]*)\.([A-Za-z0-9]+)$)");

// Which of a row's names `name` is.
template <size_t N>
std::optional<size_t> index_in(const std::array<common::IndexedName, N>& names, const std::string& name) {
    const auto it = std::ranges::find(names, name, &common::IndexedName::view);
    return it == names.end() ? std::nullopt : std::optional(size_t(it - names.begin()));
}

// Everything a snapshot holds: the machine and the world around it.
struct Saved {
    hc08::Machine::Snapshot machine;
    Stimulus::State stimulus;
    plant::Harness harness;
    std::map<std::string, ExternalCanNode::Value> signals;
};

}  // namespace

Pdm32Target::Pdm32Target(Instance& instance) : in_(instance) {
    set_signals(common::Signals(in_, kSignals));
}

double Pdm32Target::seconds() const {
    return in_.m().seconds();
}
uint64_t Pdm32Target::now() const {
    return in_.m().now();
}
uint64_t Pdm32Target::ticks(double s) const {
    return in_.ticks(s);
}

uint64_t Pdm32Target::pc() const {
    return in_.m().cpu.pc;
}
uint64_t Pdm32Target::stack_pointer() const {
    return in_.m().cpu.sp;
}

nlohmann::json Pdm32Target::registers() const {
    const hc08::CpuState& c = in_.m().cpu;
    return nlohmann::json{{"pc", c.pc}, {"a", c.a},   {"x", c.x()},     {"h", c.h()},
                          {"hx", c.hx}, {"sp", c.sp}, {"ccr", c.ccr}, {"cycles", c.cycles}};
}

std::optional<uint64_t> Pdm32Target::read_register(const std::string& name) const {
    const hc08::CpuState& c = in_.m().cpu;
    if (name == "pc") {
        return c.pc;
    }
    if (name == "a") {
        return c.a;
    }
    if (name == "x") {
        return c.x();
    }
    if (name == "h") {
        return c.h();
    }
    if (name == "hx") {
        return c.hx;
    }
    if (name == "sp") {
        return c.sp;
    }
    if (name == "ccr") {
        return c.ccr;
    }
    return std::nullopt;
}

bool Pdm32Target::write_register(const std::string& name, uint64_t v) {
    hc08::CpuState& c = in_.m().cpu;
    if (name == "pc") {
        c.pc = uint16_t(v);
    } else if (name == "a") {
        c.a = uint8_t(v);
    } else if (name == "x") {
        c.set_x(uint8_t(v));
    } else if (name == "h") {
        c.set_h(uint8_t(v));
    } else if (name == "hx") {
        c.hx = uint16_t(v);
    } else if (name == "sp") {
        c.sp = uint16_t(v);
    } else if (name == "ccr") {
        c.ccr = uint8_t(v | hc08::ccr::kOnes);
    } else {
        return false;
    }
    return true;
}

bool Pdm32Target::peek(uint64_t address, uint8_t* out, size_t size) {
    for (size_t k = 0; k < size; ++k) {
        if (address + k > 0xFFFF) {
            return false;
        }
        out[k] = in_.m().peek(uint16_t(address + k));
    }
    return true;
}

bool Pdm32Target::poke(uint64_t address, const uint8_t* bytes, size_t size) {
    for (size_t k = 0; k < size; ++k) {
        if (address + k > 0xFFFF) {
            return false;
        }
        in_.m().poke(uint16_t(address + k), bytes[k]);
    }
    return true;
}

common::Decoded Pdm32Target::decode(uint64_t address) {
    hc08::Machine& m = in_.m();
    const uint16_t pc = uint16_t(address);
    const hc08::Insn insn = hc08::decode(pc, [&m](uint16_t a) { return m.mem.bytes[a]; });
    common::Decoded d;
    d.text = hc08::disassemble(insn, pc);
    d.length = insn.length;
    d.call = insn.op == hc08::Op::Jsr || insn.op == hc08::Op::Bsr;
    d.ret = insn.op == hc08::Op::Rts;
    return d;
}

void Pdm32Target::watch_pc(uint64_t pc, bool on) {
    in_.m().watch_pc(uint16_t(pc), on);
}
void Pdm32Target::skip_pc_once(uint64_t pc) {
    in_.m().cpu.skip_watch_pc = int32_t(pc);
}

int Pdm32Target::add_data_watch(uint64_t begin, uint64_t end, bool on_read, bool on_write, DataWatchFn fn) {
    hc08::Machine::DataWatch dw;
    dw.begin = uint16_t(begin);
    dw.end = uint16_t(std::min<uint64_t>(end, 0x10000));
    dw.on_read = on_read;
    dw.on_write = on_write;
    dw.fn = [callback = std::move(fn)](uint16_t a, uint8_t value, bool write) { return callback(a, value, write); };
    return in_.m().add_data_watch(std::move(dw));
}
void Pdm32Target::remove_data_watch(int id) {
    in_.m().remove_data_watch(id);
}

namespace {
common::TargetStop from(const hc08::Stop& stop) {
    switch (stop.kind) {
        case hc08::StopKind::Watch:
            return {common::TargetStopKind::PcWatch, stop.pc};
        case hc08::StopKind::Break:
            return {common::TargetStopKind::DataWatch, stop.pc};
        case hc08::StopKind::Exit:
            return {common::TargetStopKind::Exit, stop.pc};
        case hc08::StopKind::None:
        case hc08::StopKind::Limit:
        case hc08::StopKind::Wait:
        case hc08::StopKind::StopMode:
        case hc08::StopKind::Illegal:
            break;
    }
    return {common::TargetStopKind::Time, stop.pc};
}
}  // namespace

common::TargetStop Pdm32Target::run_until(uint64_t tick) {
    return from(in_.m().run_until(tick));
}

common::TargetStop Pdm32Target::step_instruction(uint64_t max_ticks) {
    hc08::Machine& m = in_.m();
    const uint64_t cycles = m.cpu.cycles;
    const uint64_t give_up = m.now() + max_ticks;
    stepped_ = false;
    while (m.cpu.cycles == cycles && m.now() < give_up) {
        const common::TargetStop stop = from(m.run_until(m.now() + 1));
        if (stop.kind == common::TargetStopKind::DataWatch || stop.kind == common::TargetStopKind::Exit) {
            stepped_ = m.cpu.cycles != cycles;
            return stop;
        }
    }
    stepped_ = m.cpu.cycles != cycles;
    return {common::TargetStopKind::Time, m.cpu.pc};
}

void Pdm32Target::clear_exit() {
    in_.m().clear_exit();
}

void Pdm32Target::reset() {
    in_.power_on();
}

std::vector<uint64_t> Pdm32Target::return_addresses() {
    // words on the stack that follow a JSR/BSR
    hc08::Machine& m = in_.m();
    std::vector<uint64_t> out;
    const uint16_t top = std::max<uint16_t>(m.cpu.sp, 0x0934);
    for (uint32_t a = uint32_t(m.cpu.sp) + 1; a + 1 <= top && out.size() < 15; a++) {
        const uint16_t ret = uint16_t((uint16_t(m.mem.bytes[a]) << 8) | m.mem.bytes[a + 1]);
        if (ret < 0x8000 && !(ret >= 0x1E20 && ret < 0x8000)) {
            continue;
        }
        const auto byte = [&m](uint16_t x) { return m.mem.bytes[x]; };
        const bool after_call = byte(uint16_t(ret - 3)) == 0xCD || byte(uint16_t(ret - 3)) == 0xDD ||
                                byte(uint16_t(ret - 2)) == 0xAD || byte(uint16_t(ret - 2)) == 0xBD ||
                                byte(uint16_t(ret - 2)) == 0xED || byte(uint16_t(ret - 1)) == 0xFD;
        if (!after_call) {
            continue;
        }
        out.push_back(ret);
        a++;
    }
    return out;
}

std::any Pdm32Target::snapshot() {
    return Saved{in_.m().snapshot(), in_.stimulus->state(), in_.harness, in_.can_node.signals};
}

void Pdm32Target::restore(const std::any& snapshot) {
    const Saved& s = std::any_cast<const Saved&>(snapshot);
    in_.m().restore(s.machine);
    in_.stimulus->restore(s.stimulus);
    in_.harness = s.harness;
    in_.can_node.signals = s.signals;
}

std::optional<double> Pdm32Target::read_device_name(const std::string& name, std::string& error) {
    hc08::Machine& m = in_.m();
    if (const auto signal = DebugTarget::read_device_name(name, error)) {
        return signal;
    }

    if (name.rfind("can:", 0) == 0 || name.rfind("can_age:", 0) == 0) {
        const bool age = name[3] == '_';
        const std::string signal = name.substr(age ? 8 : 4);
        const auto it = in_.can_node.signals.find(signal);
        if (it == in_.can_node.signals.end()) {
            error = name + ": not received yet" +
                    (dbc_parser::findMessageWithSignal(in_.dbc, signal) ? "" : " (and not in the DBC)");
            return std::nullopt;
        }
        if (age) {
            return common::to_seconds(m.now() - it->second.t, m.cfg.tick_hz);
        }
        return it->second.value;
    }

    std::smatch mt;
    if (std::regex_match(name, mt, kDeviceRegister)) {
        if (auto* dev = dynamic_cast<hc08::Periph*>(m.find(mt[1].str()))) {
            for (const hc08::DeviceRegister& r : dev->registers()) {
                if (r.name == mt[2].str()) {
                    dev->sync(m.now());
                    return dev->peek(r.offset);
                }
            }
            error = name + ": " + mt[1].str() + " has no register " + mt[2].str();
            return std::nullopt;
        }
    }
    return std::nullopt;
}

std::optional<std::string> Pdm32Target::write_device_name(const std::string& name, const nlohmann::json& value) {
    if (value.is_string()) {
        if (const auto output = index_in(kLoadNames, name)) {
            try {
                in_.harness.loads[*output] = plant::parse_load(value.get<std::string>());
            } catch (const std::runtime_error& e) {
                return std::string(e.what());
            }
            in_.stimulus->apply();
            return "";
        }
        if (const auto input = index_in(kInputNames, name)) {
            if (value == "open") {
                in_.harness.inputs[*input].open = true;
                in_.stimulus->apply();
                return "";
            }
            if (!common::parse_number(value)) {
                return name + ": volts, or \"open\"";
            }
        }
    }
    return DebugTarget::write_device_name(name, value);
}

}  // namespace sim::pdm32
