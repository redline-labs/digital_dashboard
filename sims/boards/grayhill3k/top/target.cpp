#include "grayhill3k/top/target.h"

#include <charconv>
#include <stdexcept>

#include "atmega32c1/registers.h"
#include "common/time.h"
#include "grayhill3k/board/signals.h"

namespace sim::grayhill3k {

namespace {

namespace mcu = atmega32c1;

// "r17", as its number
std::optional<size_t> general_register(const std::string& name) {
    if (name.size() < 2 || name.size() > 3 || name[0] != 'r') {
        return std::nullopt;
    }
    size_t n = 0;
    const auto [end, error] = std::from_chars(name.data() + 1, name.data() + name.size(), n);
    return error == std::errc{} && end == name.data() + name.size() && n < 32 ? std::optional(n) : std::nullopt;
}

common::TargetStop from(const avr::Stop& stop) {
    const uint64_t pc = uint64_t{stop.pc} * 2;
    switch (stop.kind) {
        case avr::StopKind::Watch: return {common::TargetStopKind::PcWatch, pc};
        case avr::StopKind::Break: return {common::TargetStopKind::DataWatch, pc};
        case avr::StopKind::Exit: return {common::TargetStopKind::Exit, pc};
        case avr::StopKind::Illegal: return {common::TargetStopKind::Fault, pc};
        case avr::StopKind::None:
        case avr::StopKind::Limit:
        case avr::StopKind::Sleep:
            break;
    }
    return {common::TargetStopKind::Time, pc};
}

}  // namespace

double KeypadTarget::seconds() const {
    return k_.soc.m.seconds();
}
uint64_t KeypadTarget::now() const {
    return k_.soc.m.now();
}
uint64_t KeypadTarget::ticks(double s) const {
    return common::to_ticks(s, kClockHz);
}

uint64_t KeypadTarget::pc() const {
    return uint64_t{k_.soc.m.cpu().pc} * 2;
}
uint64_t KeypadTarget::stack_pointer() const {
    return kDataBase + k_.soc.m.cpu().sp();
}

nlohmann::json KeypadTarget::registers() const {
    const avr::CpuState& s = k_.soc.m.cpu();
    nlohmann::json out = nlohmann::json::object();
    for (size_t r = 0; r < 32; r++) {
        out["r" + std::to_string(r)] = s.data[r];
    }
    for (const char* name : {"X", "Y", "Z", "sp", "sreg", "pc", "cycles"}) {
        out[name] = read_register(name).value();
    }
    return out;
}

std::optional<uint64_t> KeypadTarget::read_register(const std::string& name) const {
    const avr::CpuState& s = k_.soc.m.cpu();
    if (const auto r = general_register(name)) {
        return s.data[*r];
    }
    if (name == "X") {
        return s.word(avr::kX);
    }
    if (name == "Y") {
        return s.word(avr::kY);
    }
    if (name == "Z") {
        return s.word(avr::kZ);
    }
    if (name == "sp") {
        return s.sp();
    }
    if (name == "sreg") {
        return s.data[avr::kSreg];
    }
    if (name == "pc") {
        return pc();
    }
    if (name == "cycles") {
        return s.cycles;
    }
    return std::nullopt;
}

bool KeypadTarget::write_register(const std::string& name, uint64_t value) {
    avr::CpuState& s = k_.soc.m.cpu();
    if (const auto r = general_register(name)) {
        s.data[*r] = uint8_t(value);
    } else if (name == "X" || name == "Y" || name == "Z") {
        s.set_word(name == "X" ? avr::kX : name == "Y" ? avr::kY : avr::kZ, uint16_t(value));
    } else if (name == "sp") {
        s.set_word(avr::kSpl, uint16_t(value));
    } else if (name == "sreg") {
        s.data[avr::kSreg] = uint8_t(value);
    } else if (name == "pc") {
        s.pc = uint32_t(value / 2) & avr::kPcMask;
    } else {
        return false;
    }
    return true;
}

bool KeypadTarget::peek(uint64_t address, uint8_t* out, size_t size) {
    avr::Machine& m = k_.soc.m;
    for (size_t k = 0; k < size; k++) {
        const uint64_t a = address + k;
        if (a < mcu::kFlashSize) {
            out[k] = uint8_t(m.core().flash[a / 2] >> (8 * (a & 1)));
        } else if (a >= kDataBase && a < kDataBase + avr::kSramBase + mcu::kSramSize) {
            out[k] = m.peek(uint16_t(a - kDataBase));
        } else if (a >= kEepromBase && a < kEepromBase + mcu::kEepromSize) {
            out[k] = k_.soc.eeprom->contents()[a - kEepromBase];
        } else {
            return false;
        }
    }
    return true;
}

bool KeypadTarget::poke(uint64_t address, const uint8_t* in, size_t size) {
    for (size_t k = 0; k < size; k++) {
        const uint64_t a = address + k;
        if (a >= kDataBase && a < kDataBase + avr::kSramBase + mcu::kSramSize) {
            k_.soc.m.poke(uint16_t(a - kDataBase), in[k]);
        } else if (a >= kEepromBase && a < kEepromBase + mcu::kEepromSize) {
            k_.soc.eeprom->poke(uint16_t(a - kEepromBase), in[k]);
        } else {
            return false;  // the flash is the image's
        }
    }
    return true;
}

avr::Insn KeypadTarget::insn(uint32_t word) const {
    const auto& flash = k_.soc.m.core().flash;
    return avr::decode(flash[word & avr::kPcMask], flash[(word + 1) & avr::kPcMask]);
}

common::Decoded KeypadTarget::decode(uint64_t address) {
    common::Decoded d;
    d.length = 2;
    if (address >= mcu::kFlashSize || (address & 1) != 0) {
        d.text = "??";
        d.valid = false;
        return d;
    }
    const avr::Insn in = insn(uint32_t(address / 2));
    d.text = avr::disassemble(in, uint16_t(address / 2));
    d.length = in.words * 2u;
    d.call = in.op == avr::Op::Rcall || in.op == avr::Op::Call || in.op == avr::Op::Icall;
    d.ret = in.op == avr::Op::Ret || in.op == avr::Op::Reti;
    return d;
}

void KeypadTarget::watch_pc(uint64_t pc, bool on) {
    k_.soc.m.watch_pc(uint16_t(pc / 2), on);
}
void KeypadTarget::skip_pc_once(uint64_t pc) {
    k_.soc.m.cpu().skip_watch_pc = int32_t(pc / 2);
}

int KeypadTarget::add_data_watch(uint64_t begin, uint64_t end, bool on_read, bool on_write, DataWatchFn fn) {
    // `end` is exclusive, the machine's inclusive; a watch outside the data space never fires
    const uint64_t first = std::max(begin, kDataBase);
    const uint64_t last = std::min(end, kDataBase + 0x10000);
    avr::Machine::DataWatch w;
    if (first < last) {
        w.begin = uint16_t(first - kDataBase);
        w.end = uint16_t(last - 1 - kDataBase);
        w.on_read = on_read;
        w.on_write = on_write;
    } else {
        w.on_read = w.on_write = false;
    }
    w.fn = [callback = std::move(fn)](uint16_t a, uint8_t value, bool write) {
        return callback(kDataBase + a, value, write);
    };
    return k_.soc.m.add_data_watch(std::move(w));
}
void KeypadTarget::remove_data_watch(int id) {
    k_.soc.m.remove_data_watch(id);
}

common::TargetStop KeypadTarget::run_until(uint64_t tick) {
    return from(k_.soc.m.run_until(tick));
}

common::TargetStop KeypadTarget::step_instruction(uint64_t max_ticks) {
    avr::Machine& m = k_.soc.m;
    const uint64_t end = m.now() + max_ticks;
    stepped_ = false;
    while (m.now() < end) {
        // one cycle's worth is one instruction, or an interrupt's entry, whatever it takes
        stepped_ = !m.sleeping();
        const common::TargetStop stop = from(m.run_until(m.now() + 1));
        if (stepped_ || stop.kind != common::TargetStopKind::Time) {
            return stop.kind == common::TargetStopKind::PcWatch
                       ? common::TargetStop{common::TargetStopKind::Time, stop.pc}
                       : stop;
        }
    }
    return {common::TargetStopKind::Time, pc()};
}

void KeypadTarget::clear_exit() {
    k_.soc.m.clear_exit();
}

void KeypadTarget::reset() {
    k_.power_on();
}

bool KeypadTarget::after_call(uint32_t ret) const {
    if (ret == 0 || ret >= avr::kFlashWords) {
        return false;
    }
    const avr::Op one = insn(ret - 1).op;
    return one == avr::Op::Rcall || one == avr::Op::Icall || (ret >= 2 && insn(ret - 2).op == avr::Op::Call);
}

std::vector<uint64_t> KeypadTarget::return_addresses() {
    // There is no frame pointer to follow: every two bytes on the stack that point behind a call, high byte first.
    std::vector<uint64_t> out;
    const avr::CpuState& s = k_.soc.m.cpu();
    const uint32_t top = avr::kSramBase + mcu::kSramSize;
    for (uint32_t a = s.sp() + 1u; a + 1 < top && out.size() < 16; a++) {
        const uint32_t ret = (uint32_t{s.data[a]} << 8) | s.data[a + 1];
        if (after_call(ret)) {
            out.push_back(uint64_t{ret} * 2);
            a++;
        }
    }
    return out;
}

std::any KeypadTarget::snapshot() {
    return k_.soc.m.snapshot();
}

void KeypadTarget::restore(const std::any& snapshot) {
    k_.soc.m.restore(std::any_cast<const avr::Machine::Snapshot&>(snapshot));
}

KeypadTarget::KeypadTarget(Keypad& keypad, common::Symbols symbols) : k_(keypad), symbols_(std::move(symbols)) {
    set_signals(common::Signals(k_, kSignals));
}

std::optional<double> KeypadTarget::read_device_name(const std::string& name, std::string& error) {
    if (const auto signal = DebugTarget::read_device_name(name, error)) {
        return signal;
    }
    for (const mcu::NamedRegister& r : mcu::kRegisterNames) {
        if (r.name == name) {
            unsigned value = k_.soc.m.peek(r.address);
            if (r.bytes == 2) {
                value |= unsigned(k_.soc.m.peek(uint16_t(r.address + 1))) << 8;
            }
            return value;
        }
    }
    return std::nullopt;
}

}  // namespace sim::grayhill3k
