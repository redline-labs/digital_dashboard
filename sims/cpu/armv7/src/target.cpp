#include "armv7/target.h"

#include <fstream>
#include <utility>

#include "armv7/isa.h"

namespace sim::armv7 {

namespace {

using Row = common::Register<Core>;

uint64_t read_general(Core& c, size_t r) {
    return c.state.r[r];
}
void write_general(Core& c, size_t r, uint64_t value) {
    c.state.r[r] = uint32_t(value);
}
uint64_t read_pc(Core& c, size_t) {
    return c.state.pc;
}
void write_pc(Core& c, size_t, uint64_t value) {
    c.state.pc = uint32_t(value) & (c.state.thumb() ? ~1u : ~3u);
}
constexpr auto kGeneralNames = common::indexed_names<13>("r", "", 0);
constexpr auto kGeneral = common::register_row<Core>(kGeneralNames, read_general, write_general);

// The CPSR changes the mode and its banked registers, so a debugger does not write it.
constexpr std::array<Row, 12> kSpecial{{
    {.name = "sp", .read = read_general, .write = write_general, .which = 13},
    {.name = "lr", .read = read_general, .write = write_general, .which = 14},
    {.name = "r13", .read = read_general, .write = write_general, .which = 13, .listed = false},
    {.name = "r14", .read = read_general, .write = write_general, .which = 14, .listed = false},
    {.name = "pc", .read = read_pc, .write = write_pc},
    {.name = "r15", .read = read_pc, .write = write_pc, .listed = false},
    {.name = "cpsr", .read = [](Core& c, size_t) { return uint64_t{c.state.cpsr}; }},
    {.name = "spsr",
     .read = [](Core& c, size_t) { return uint64_t{c.state.spsr[size_t(bank_of(c.state.mode()))]}; },
     .present = [](const Core& c) { return c.state.has_spsr(); }},
    {.name = "fpscr",
     .read = [](Core& c, size_t) { return uint64_t{c.state.fpscr}; },
     .write = [](Core& c, size_t, uint64_t value) { c.state.fpscr = uint32_t(value); }},
    {.name = "thumb", .read = [](Core& c, size_t) { return uint64_t{c.state.thumb()}; }, .flag = true},
    {.name = "core", .read = [](Core& c, size_t) { return uint64_t{c.index}; }},
    {.name = "cycles", .read = [](Core& c, size_t) { return c.state.cycles; }},
}};
// The extension's, by name alone: there are 64 of them, two of the one for each of the lower half of the others.
constexpr auto kDoubleNames = common::indexed_names<32>("d", "", 0);
constexpr auto kDoubles = common::register_row<Core>(
    kDoubleNames, [](Core& c, size_t r) { return c.state.d[r]; },
    [](Core& c, size_t r, uint64_t value) { c.state.d[r] = value; }, false);
constexpr auto kSingleNames = common::indexed_names<32>("s", "", 0);
constexpr auto kSingles = common::register_row<Core>(
    kSingleNames, [](Core& c, size_t r) { return c.state.d[r / 2] >> (r % 2 * 32) & ~0u; },
    [](Core& c, size_t r, uint64_t value) {
        const size_t up = r % 2 * 32;
        c.state.d[r / 2] = (c.state.d[r / 2] & ~(uint64_t{~0u} << up)) | (value & ~0u) << up;
    }, false);
constexpr auto kRegisters = common::joined(kGeneral, kSpecial, kDoubles, kSingles);
static_assert(common::registers_are_sound(kRegisters));

struct Saved {
    Machine::Snapshot machine;
    unsigned core = 0;
};

}  // namespace

Target::Target(Machine& machine, common::Symbols symbols) : CoreTarget(machine, kRegisters, std::move(symbols)) {
}

Core& Target::file() const {
    return m_.core(core_);
}

uint64_t Target::pc() const {
    return file().state.pc;
}
uint64_t Target::stack_pointer() const {
    return file().state.r[13];
}

bool Target::peek_byte(uint32_t address, uint8_t& value) {
    uint32_t v = 0;
    if (!m_.peek(core_, address, 1, &v)) {
        return false;
    }
    value = uint8_t(v);
    return true;
}
bool Target::poke_byte(uint32_t address, uint8_t value) {
    return m_.poke(core_, address, 1, value);
}

std::optional<uint32_t> Target::word(uint32_t va) {
    uint32_t v = 0;
    return m_.peek(core_, va, 4, &v) ? std::optional(v) : std::nullopt;
}
std::optional<uint16_t> Target::half(uint32_t va) {
    uint32_t v = 0;
    return m_.peek(core_, va, 2, &v) ? std::optional(uint16_t(v)) : std::nullopt;
}

common::Decoded Target::decode_at(uint32_t address) {
    // the selected core's instruction set decides how the bytes read
    Insn in;
    if (file().state.thumb()) {
        const auto first = half(address);
        if (!first) {
            return nothing(2);
        }
        in = decode_thumb(*first, half(address + 2).value_or(0));
    } else {
        const auto w = word(address);
        if (!w) {
            return nothing(4);
        }
        in = decode_arm(*w);
    }
    return {.text = disassemble(in, address),
            .length = in.length,
            .call = in.op == Op::Bl || in.op == Op::BlxImm || in.op == Op::BlxReg,
            .ret = (in.op == Op::Bx && in.rm == 14) || (in.op == Op::Ldm && (in.reglist & 0x8000) != 0)};
}

// It stays on its core.
common::Stop Target::step(uint64_t max_ticks, bool& executed) {
    return m_.step_instruction(core_, max_ticks, &executed);
}
void Target::ran(const common::Stop& stop) {
    if (stop.kind == StopKind::Watch || stop.kind == StopKind::Break) {
        core_ = m_.stopped_core();
    }
}

bool Target::after_call(uint32_t ret) {
    // A32: a BL or BLX at ret - 4; Thumb (bit 0 set): a 32-bit BL/BLX at ret - 4 or a 16-bit BLX at ret - 2
    if ((ret & 1u) != 0) {
        const uint32_t at = ret & ~1u;
        const auto high = half(at - 4);
        const auto low = half(at - 2);
        if (high && low && thumb_is_32bit(*high)) {
            const Op op = decode_thumb(*high, *low).op;
            if (op == Op::Bl || op == Op::BlxImm) {
                return true;
            }
        }
        return low && decode_thumb(*low, 0).op == Op::BlxReg;
    }
    const auto w = word(ret - 4);
    if (!w) {
        return false;
    }
    const Op op = decode_arm(*w).op;
    return op == Op::Bl || op == Op::BlxImm || op == Op::BlxReg;
}

std::vector<uint64_t> Target::return_addresses() {
    std::vector<uint64_t> out;
    const CpuState& s = file().state;
    if (s.r[14] != 0 && after_call(s.r[14])) {
        out.push_back(s.r[14] & ~1u);
    }
    uint32_t fp = s.r[11];
    for (int depth = 0; depth < 32 && out.size() < 16 && fp != 0; ++depth) {
        const auto ret = word(fp);
        const auto prev = word(fp - 4);
        if (!ret || !prev) {
            break;
        }
        if (after_call(*ret) && (out.empty() || out.back() != (*ret & ~1u))) {
            out.push_back(*ret & ~1u);
        }
        if (*prev <= fp) {
            break;  // the chain only goes up the stack
        }
        fp = *prev;
    }
    return out;
}

std::any Target::snapshot() {
    return Saved{m_.snapshot(), core_};
}
void Target::restore(const std::any& snapshot) {
    const auto& saved = std::any_cast<const Saved&>(snapshot);
    m_.restore(saved.machine);
    core_ = saved.core;
}

bool Target::set_profiling(bool on) {
    if (on && !profile_) {
        profile_ = std::make_unique<Profile>();
    }
    m_.set_profile(on ? profile_.get() : nullptr);
    return true;
}
void Target::clear_profile() {
    if (profile_) {
        profile_->clear();
    }
}
nlohmann::json Target::profile_status() const {
    const Profile* const p = profile_.get();
    return {{"recording", m_.profile() != nullptr},
            {"bytes", p != nullptr ? p->bytes() : 0},
            {"edges", p != nullptr ? p->edge_count() : 0},
            {"returns", p != nullptr ? p->returns() : 0}};
}
bool Target::write_profile(const std::string& path, std::string& error) const {
    std::ofstream out(path);
    if (!out) {
        error = "cannot write " + path;
        return false;
    }
    if (profile_) {
        profile_->write(out);
    }
    out.close();
    if (!out) {
        error = "writing " + path + " failed";
        return false;
    }
    return true;
}

std::optional<double> Target::read_device_name(const std::string& name, std::string& error) {
    if (name == "core") {
        return core_;
    }
    if (name == "waiting") {
        return file().waiting ? 1.0 : 0.0;
    }
    return DebugTarget::read_device_name(name, error);
}
std::optional<std::string> Target::write_device_name(const std::string& name, const nlohmann::json& value) {
    if (name != "core") {
        return DebugTarget::write_device_name(name, value);
    }
    if (!value.is_number_unsigned() || value.get<uint64_t>() >= m_.core_count()) {
        std::string error = "core: 0";
        for (unsigned c = 1; c < m_.core_count(); c++) {
            error += " or " + std::to_string(c);
        }
        return error;
    }
    core_ = value.get<unsigned>();
    return std::string();
}

}  // namespace sim::armv7
