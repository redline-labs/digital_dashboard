#include "c166/target.h"

#include <fstream>
#include <utility>

#include "c166/cpu.h"
#include "common/sha256.h"

namespace sim::c166 {

namespace {

using Row = common::Register<Machine>;

uint64_t read_general(Machine& m, size_t r) {
    return m.cpu().r[r];
}
constexpr auto kGeneralNames = common::indexed_names<16>("r", "", 0);
constexpr auto kGeneral = common::register_row<Machine>(
    kGeneralNames, read_general, [](Machine& m, size_t r, uint64_t value) { m.cpu().r[r] = uint16_t(value); });
// the halves of the first eight
constexpr auto kLowNames = common::indexed_names<8>("rl", "", 0);
constexpr auto kLow = common::register_row<Machine>(
    kLowNames, [](Machine& m, size_t r) { return read_general(m, r) & 0xFF; }, nullptr, false);
constexpr auto kHighNames = common::indexed_names<8>("rh", "", 0);
constexpr auto kHigh = common::register_row<Machine>(
    kHighNames, [](Machine& m, size_t r) { return read_general(m, r) >> 8; }, nullptr, false);

// `which` is its address; writing it is what the CPU's own write does
constexpr Row core_register(std::string_view name, uint16_t address) {
    return {.name = name,
            .read = [](Machine& m, size_t a) { return uint64_t{m.peek16(uint32_t(a))}; },
            .write = [](Machine& m, size_t a, uint64_t value) { m.write_core_register(uint16_t(a), uint16_t(value)); },
            .which = address};
}
constexpr std::array<Row, 17> kSpecial{{
    core_register("psw", sfr::kPsw),
    core_register("sp", sfr::kSp),
    core_register("cp", sfr::kCp),
    core_register("dpp0", sfr::kDpp0),
    core_register("dpp1", sfr::kDpp0 + 2),
    core_register("dpp2", sfr::kDpp0 + 4),
    core_register("dpp3", sfr::kDpp3),
    core_register("mdl", sfr::kMdl),
    core_register("mdh", sfr::kMdh),
    core_register("mdc", sfr::kMdc),
    core_register("spseg", sfr::kSpseg),
    core_register("stkov", sfr::kStkov),
    core_register("stkun", sfr::kStkun),
    core_register("vecseg", sfr::kVecseg),
    core_register("tfr", sfr::kTfr),
    {.name = "pc",
     .read = [](Machine& m, size_t) { return uint64_t{m.cpu().pc}; },
     .write = [](Machine& m, size_t, uint64_t value) { m.cpu().pc = uint32_t(value) & kCoreInfo.pc_mask & ~1u; }},
    {.name = "cycles", .read = [](Machine& m, size_t) { return m.now(); }},
}};
constexpr auto kRegisters = common::joined(kGeneral, kLow, kHigh, kSpecial);
static_assert(common::registers_are_sound(kRegisters));

}  // namespace

std::string firmware_hash(const Core& core) {
    common::Sha256 hash;
    hash.add(core.flash);
    return hash.hex();
}

Target::Target(Machine& machine, common::Symbols symbols, std::string board)
    : CoreTarget(machine, kRegisters, std::move(symbols)),
      board_(std::move(board)),
      firmware_(firmware_hash(machine.core())) {
}

uint64_t Target::pc() const {
    return m_.cpu().pc;
}
uint64_t Target::stack_pointer() const {
    const CpuState& s = m_.cpu();
    return (uint32_t{s.spseg} << 16) | s.sp;
}

bool Target::peek_byte(uint32_t address, uint8_t& value) {
    return m_.peek(address, value);
}
bool Target::poke_byte(uint32_t address, uint8_t value) {
    return m_.poke(address, value);
}

common::Decoded Target::decode_at(uint32_t address) {
    Insn in;
    if ((address & 1) != 0 || !fetch(m_.core(), address, in)) {
        return nothing(2);
    }
    return {.text = disassemble(in, false),
            .length = in.words * 2u,
            .call = in.op == Op::Calla || in.op == Op::Calli || in.op == Op::Callr || in.op == Op::Calls ||
                    in.op == Op::Pcall,
            .ret = in.op == Op::Ret || in.op == Op::Rets || in.op == Op::Retp || in.op == Op::Reti};
}

common::Stop Target::step(uint64_t max_ticks, bool& executed) {
    const uint64_t interrupts = m_.interrupts_taken();
    const common::Stop stop = step_by_ticks(max_ticks, executed);
    interrupted_ = m_.interrupts_taken() != interrupts;
    return stop;
}

uint64_t Target::data_address(uint64_t near) const {
    const auto page = m_.peek16(uint32_t(sfr::kDpp0 + 2 * (near >> 14 & 3)));
    return uint64_t{page & 0x3FFu} << 14 | (near & 0x3FFF);
}
uint64_t Target::pointed_to(uint64_t pointer, size_t size) const {
    return size == 4 ? (pointer >> 16 & 0x3FF) << 14 | (pointer & 0x3FFF) : data_address(pointer);
}

std::vector<uint64_t> Target::return_addresses() {
    // There is no frame pointer to follow: every word on the stack that points behind a call. A call into another segment
    // pushed the segment first, so it lies above the offset, and the frames beyond are of that segment.
    std::vector<uint64_t> out;
    const CpuState& s = m_.cpu();
    const uint32_t stack = uint32_t{s.spseg} << 16;
    uint32_t segment = s.pc & 0xFF'0000;
    for (uint32_t a = s.sp; a + 1 < s.stkun && out.size() < 16; a += 2) {
        const uint16_t word = m_.peek16(stack | a);
        const uint32_t above = a + 3 < s.stkun ? m_.peek16(stack | (a + 2)) : 0;
        if ((word & 1) != 0) {
            continue;
        }
        const uint32_t far = (above & 0xFF) << 16 | word;
        if (above <= 0xFF && call_before(m_.core(), far) == Op::Calls) {
            out.push_back(far);
            segment = far & 0xFF'0000;
            a += 2;
        } else if (call_before(m_.core(), segment | word) == Op::Calla) {
            out.push_back(segment | word);
        }
    }
    return out;
}

bool Target::set_profiling(bool on) {
    if (on && !recorder_) {
        recorder_ = std::make_unique<Recorder>();
    }
    m_.record(on ? recorder_.get() : nullptr);
    return true;
}
void Target::clear_profile() {
    if (recorder_) {
        recorder_->clear();
    }
}
nlohmann::json Target::profile_status() const {
    const Recorder* const r = recorder_.get();
    return {{"recording", m_.recorder() != nullptr},
            {"instructions", r != nullptr ? r->instructions() : 0},
            {"branches", r != nullptr ? r->branches() : 0},
            {"accesses", r != nullptr ? r->accesses() : 0}};
}
bool Target::write_profile(const std::string& path, std::string& error) const {
    if (!recorder_) {
        error = "nothing was recorded";
        return false;
    }
    common::Profile profile = recorder_->profile();
    profile.board = board_;
    profile.firmware = firmware_;
    std::ofstream out(path, std::ios::binary);
    out << common::to_text(profile);
    out.close();
    if (!out) {
        error = "cannot write " + path;
        return false;
    }
    return true;
}

}  // namespace sim::c166
