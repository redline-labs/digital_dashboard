// The half of a DebugTarget that is the same for every core. A core derives its target from this (cpu/*/target.h) and
// adds what only it knows: its registers' table, its instructions, its stack. A board derives from that, and adds its
// signals and its reset.
#pragma once

#include <algorithm>
#include <any>
#include <concepts>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "common/debug/registers.h"
#include "common/debug/target.h"
#include "common/run.h"
#include "common/time.h"

namespace sim::common {

// What a machine must have to be debugged. Pcs are as the core counts them.
template <class M>
concept DebuggedMachine = requires(M& m, const M& constant, uint64_t ticks, uint32_t pc, bool on, DataWatch watch, int id,
                                   const typename M::Snapshot& snapshot) {
    { constant.now() } -> std::same_as<uint64_t>;
    { constant.hz() } -> std::same_as<uint64_t>;  // ticks a second
    { m.run_until(ticks) } -> std::same_as<Stop>;
    { m.request_exit() } -> std::same_as<void>;
    { m.clear_exit() } -> std::same_as<void>;
    { m.request_break() } -> std::same_as<void>;
    { m.watch_pc(pc, on) } -> std::same_as<void>;
    // the next run passes a watch at `pc` once
    { m.skip_pc_once(pc) } -> std::same_as<void>;
    { m.add_data_watch(std::move(watch)) } -> std::same_as<int>;
    { m.remove_data_watch(id) } -> std::same_as<void>;
    { constant.snapshot() } -> std::same_as<typename M::Snapshot>;
    { m.restore(snapshot) } -> std::same_as<void>;
};

struct CoreInfo {
    std::string_view cpu;  // "hc08"
    int address_digits = 0;
    bool little_endian = false;
    uint32_t pc_unit = 1;  // bytes: an AVR's pc counts words
    uint32_t pc_mask = 0xFFFF'FFFF;
    // Where the debugger has the data space, if not where the core does (an AVR's is apart from its code), and its size.
    uint64_t data_base = 0;
    uint64_t data_size = 0;  // 0: all addresses

    constexpr uint64_t address_end() const {
        return uint64_t{1} << (4 * address_digits);
    }
    constexpr uint64_t data_end() const {
        return data_size == 0 ? address_end() : data_base + data_size;
    }
};
constexpr bool core_is_sound(const CoreInfo& c) {
    return !c.cpu.empty() && c.address_digits > 0 && c.address_digits <= 8 && c.pc_unit > 0 &&
           (uint64_t{c.pc_mask} + 1) * c.pc_unit - 1 <= 0xFFFF'FFFF && c.data_base < c.data_end() &&
           c.data_end() <= c.address_end();
}

constexpr TargetStopKind target_stop_kind(StopKind kind) {
    switch (kind) {
        case StopKind::Watch: return TargetStopKind::PcWatch;
        case StopKind::Break: return TargetStopKind::DataWatch;
        case StopKind::Exit: return TargetStopKind::Exit;
        case StopKind::Illegal:
        case StopKind::Checkstop: return TargetStopKind::Fault;
        case StopKind::None:
        case StopKind::Limit:
        case StopKind::Sleep:
        case StopKind::StopMode:
        case StopKind::Yield:
            break;
    }
    return TargetStopKind::Time;
}

// `File` has the registers: the machine itself, unless it has several cores.
template <DebuggedMachine Machine, const CoreInfo& kCore, class File = Machine>
class CoreTarget : public DebugTarget {
    static_assert(core_is_sound(kCore));

   public:
    std::string cpu() const final {
        return std::string(kCore.cpu);
    }
    int address_digits() const final {
        return kCore.address_digits;
    }
    bool little_endian() const final {
        return kCore.little_endian;
    }

    double seconds() const final {
        return to_seconds(now(), m_.hz());
    }
    uint64_t now() const override {
        return m_.now();
    }
    uint64_t ticks(double seconds) const final {
        return to_ticks(seconds, m_.hz());
    }

    nlohmann::json registers() const final {
        nlohmann::json out = nlohmann::json::object();
        File& f = file();
        for (const Register<File>& r : registers_) {
            if (r.listed && (r.present == nullptr || r.present(f))) {
                const uint64_t value = r.read(f, r.which);
                out[std::string(r.name)] = r.flag ? nlohmann::json(value != 0) : nlohmann::json(value);
            }
        }
        return out;
    }
    std::optional<uint64_t> read_register(const std::string& name) const final {
        File& f = file();
        const Register<File>* const r = find_register(registers_, f, name);
        return r != nullptr ? std::optional(r->read(f, r->which)) : std::nullopt;
    }
    bool write_register(const std::string& name, uint64_t value) final {
        File& f = file();
        const Register<File>* const r = find_register(registers_, f, name);
        if (r == nullptr || r->write == nullptr) {
            return false;
        }
        r->write(f, r->which, value);
        return true;
    }

    bool peek(uint64_t address, uint8_t* out, size_t size) final {
        if (!in_reach(address, size)) {
            return false;
        }
        for (size_t k = 0; k < size; k++) {
            if (!peek_byte(uint32_t(address + k), out[k])) {
                return false;
            }
        }
        return true;
    }
    bool poke(uint64_t address, const uint8_t* in, size_t size) final {
        if (!in_reach(address, size)) {
            return false;
        }
        for (size_t k = 0; k < size; k++) {
            if (!poke_byte(uint32_t(address + k), in[k])) {
                return false;
            }
        }
        return true;
    }
    Decoded decode(uint64_t address) final {
        return in_reach(address, 1) ? decode_at(uint32_t(address)) : nothing(1);
    }

    void watch_pc(uint64_t pc, bool on) final {
        m_.watch_pc(core_pc(pc), on);
    }
    void skip_pc_once(uint64_t pc) final {
        m_.skip_pc_once(core_pc(pc));
    }
    int add_data_watch(uint64_t begin, uint64_t end, bool on_read, bool on_write, DataWatchFn fn) final {
        DataWatch w{.on_read = on_read, .on_write = on_write, .fn = std::move(fn)};
        const uint64_t first = std::max(begin, kCore.data_base);
        const uint64_t past = std::min(end, kCore.data_end());
        if (first < past) {  // otherwise it is of nothing the core reads or writes, and never fires
            w.begin = first - kCore.data_base;
            w.end = past - kCore.data_base;
        }
        if constexpr (kCore.data_base != 0) {
            w.fn = [callback = std::move(w.fn)](uint64_t address, uint8_t value, bool write) {
                return callback(kCore.data_base + address, value, write);
            };
        }
        return m_.add_data_watch(std::move(w));
    }
    void remove_data_watch(int id) final {
        m_.remove_data_watch(id);
    }

    TargetStop run_until(uint64_t tick) final {
        const Stop stop = m_.run_until(tick);
        ran(stop);
        return {target_stop_kind(stop.kind), address_of(stop.pc)};
    }
    TargetStop step_instruction(uint64_t max_ticks) final {
        stepped_ = false;
        const Stop stop = step(max_ticks, stepped_);
        return {target_stop_kind(stop.kind), address_of(stop.pc)};
    }
    bool stepped() const final {
        return stepped_;
    }
    void clear_exit() final {
        m_.clear_exit();
    }

    std::any snapshot() override {
        return m_.snapshot();
    }
    void restore(const std::any& snapshot) override {
        m_.restore(std::any_cast<const typename Machine::Snapshot&>(snapshot));
    }

    const Symbols& symbols() const override {
        return symbols_;
    }

   protected:
    // `registers` must outlive this, as a constexpr table does.
    CoreTarget(Machine& machine, std::span<const Register<File>> registers, Symbols symbols)
        : m_(machine), registers_(registers), symbols_(std::move(symbols)) {
    }

    // What a core adds, besides pc(), stack_pointer() and return_addresses(). Addresses are in reach.
    virtual bool peek_byte(uint32_t address, uint8_t& value) = 0;
    virtual bool poke_byte(uint32_t address, uint8_t value) = 0;
    virtual Decoded decode_at(uint32_t address) = 0;
    // DebugTarget::step_instruction, as the core says it. It passes a watched pc.
    virtual Stop step(uint64_t max_ticks, bool& executed) = 0;
    // A run (not a step) ended so.
    virtual void ran(const Stop& stop) {
        (void)stop;
    }
    virtual File& file() const {
        if constexpr (std::same_as<File, Machine>) {
            return m_;
        } else {
            std::unreachable();  // a machine with cores overrides it
        }
    }

    static uint64_t address_of(uint32_t pc) {
        return uint64_t{pc} * kCore.pc_unit;
    }
    static Decoded nothing(uint32_t length) {
        return {.text = "??", .length = length, .valid = false};
    }
    // A step for a machine whose run of one tick is one instruction, or an interrupt's entry, whatever it takes.
    Stop step_by_ticks(uint64_t max_ticks, bool& executed) {
        const uint64_t end = later(m_.now(), max_ticks);
        while (m_.now() < end) {
            const bool asleep = m_.sleeping();
            const Stop stop = m_.run_until(m_.now() + 1);
            if (stop.kind == StopKind::Watch) {
                m_.skip_pc_once(stop.pc);
                continue;
            }
            executed = !asleep;
            if (executed || target_stop_kind(stop.kind) != TargetStopKind::Time) {
                return stop;
            }
        }
        return {StopKind::Limit, uint32_t(pc() / kCore.pc_unit)};
    }

    Machine& m_;

   private:
    static bool in_reach(uint64_t address, size_t size) {
        return address < kCore.address_end() && size <= kCore.address_end() - address;
    }
    static uint32_t core_pc(uint64_t address) {
        return uint32_t(address / kCore.pc_unit) & kCore.pc_mask;
    }

    std::span<const Register<File>> registers_;
    Symbols symbols_;
    bool stepped_ = false;
};

}  // namespace sim::common
