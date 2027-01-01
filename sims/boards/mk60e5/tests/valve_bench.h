// The ASIC with the valve latch, the loads behind them and the safety monitor, wired as on the board, on a clock that a
// test sets.
#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <utility>
#include <vector>

#include "hand_clock.h"
#include "mctest/test.h"
#include "mk60e5/board/asic.h"
#include "mk60e5/board/safety_monitor.h"
#include "mk60e5/board/valve_latch.h"
#include "mk60e5/board/valves.h"

namespace sim::mk60e5::test {

// The valves, by number, and their bits of the latch.
inline constexpr int kInletFl = 0;
inline constexpr int kInletFr = 1;
inline constexpr int kOutletFl = 4;
inline constexpr int kOutletRr = 7;
inline constexpr int kFrontUsv = 8;
inline constexpr int kRearUsv = 9;
inline constexpr int kFrontHsv = 10;
inline constexpr int kRearHsv = 11;

constexpr uint16_t latch_bit(int valve) {
    return kValveWiring[size_t(valve)].latch_bit;
}

// Words of the output control, register 0x2F0.
inline constexpr uint16_t kRelayRequest = 0x001;
inline constexpr uint16_t kPumpDriveOnly = 0x004;
inline constexpr uint16_t kTestSupply = 0x008;
inline constexpr uint16_t kRearm = 0x020;
inline constexpr uint16_t kPumpEnableOnly = 0x080;
inline constexpr uint16_t kPumpOn = 0x084;

// The ASIC and its loads without a monitor: everything is enabled.
struct AsicBench : HandClock {
    Asic asic;
    Valves valves;
    ValveLatch latch;

    explicit AsicBench(const common::FaultSite& site = {})
        : asic(site.sub("asic")), valves(site.sub("valves")), latch(site.sub("latch")) {
        asic.connect_clock(clock());
        asic.connect_valves(&valves);
        valves.connect_clock(clock());
        valves.connect_latch(latch.pattern);
        set_asic_power_up_registers(asic);
    }

    // One select. The replies to its frames.
    std::vector<uint32_t> select(std::initializer_list<uint32_t> frames) {
        std::vector<uint32_t> replies;
        asic.begin();
        for (const uint32_t frame : frames) {
            replies.push_back(asic.xfer(frame, 10));
        }
        asic.end();
        return replies;
    }
    uint32_t read(uint32_t address) {
        return select({address, 0})[1];
    }
    // The reply to the data: the register before the write.
    uint32_t write(uint32_t address, uint32_t data) {
        return select({address | asic_reg::kWriteBit, data})[1];
    }
    uint32_t control(uint16_t word) {
        return write(asic_reg::kOutputControl, word);
    }
    uint32_t stage() {
        return read(asic_reg::kStageStatus);
    }

    // The relay driver's release, by its port: a relay request closes the contact from then on.
    void release_stage() {
        valves.relay_command(0xD);
        valves.relay_command(0x0);
    }
    void configure_regulators() {
        for (const asic_reg::ConfigWord& word : asic_reg::kRegulatorConfiguration) {
            write(word.address, word.value);
        }
    }
    // The stage released and the relay closed, at 5 ms.
    void close_relay() {
        release_stage();
        control(kRelayRequest);
        at_ms(5);
        valves.integrate_to_now();
        CHECK(valves.relay_closed());
    }
    void setpoint(int valve, uint32_t count) {
        write(kValveWiring[size_t(valve)].setpoint_register, count);
    }
    // These valves are driven, and no others.
    void latch_valves(std::initializer_list<int> valves_on) {
        uint16_t pattern = 0;
        for (const int valve : valves_on) {
            pattern = uint16_t(pattern | latch_bit(valve));
        }
        latch.xfer(pattern, 16);
    }
};

// The challenges that keep the monitor running.
struct ChallengeSequence {
    uint8_t value = SafetyMonitor::kSeedB;
    uint8_t x = 0;

    uint8_t next() {
        const uint8_t following = SafetyMonitor::lfsr_next(value, x);
        x = (value >> 3) & 1;
        value = following;
        return value;
    }
};

// With the monitor.
struct BoardBench : AsicBench {
    SafetyMonitor monitor;
    ChallengeSequence sequence;

    BoardBench() {
        monitor.connect_clock(clock());
        asic.connect_monitor(&monitor);
        valves.connect_monitor(&monitor);
    }

    // The status word of a select.
    uint32_t status() {
        return select({asic_reg::kCanEnable, 0})[0];
    }
    uint32_t challenge(uint8_t value, bool error = true) {
        monitor.begin();
        const uint32_t first = monitor.xfer(0, 8);
        if (error) {
            monitor.err_line(true);
        }
        const uint32_t second = monitor.xfer(value, 8);
        monitor.end();
        monitor.err_line(false);
        return first << 8 | second;
    }
    uint32_t send(uint8_t value, double after_ms = 10, bool error = true) {
        wait_ms(after_ms);
        return challenge(value, error);
    }
    uint32_t feed(double after_ms = 10, bool error = true) {
        return send(sequence.next(), after_ms, error);
    }
    // To running.
    void seed() {
        send(SafetyMonitor::kSeedA);
        send(SafetyMonitor::kSeedB);
        sequence = {};
        feed();
        CHECK(monitor.enabled(now));
        fed_from_ = now;
        next_feed_ = now + ticks(10);
    }
    // To `ms` after the last seed(), with a challenge every 10 ms.
    void feed_to(double ms) {
        const uint64_t until = fed_from_ + ticks(ms);
        while (next_feed_ <= until) {
            now = next_feed_;
            challenge(sequence.next());
            next_feed_ += ticks(10);
        }
        now = until;
    }
    void error_pulse() {
        monitor.err_line(true);
        monitor.err_line(false);
    }
    // The supply was lost and is back.
    void power_cycle() {
        asic.power_reset();
        monitor.power_reset();
    }

   private:
    uint64_t fed_from_ = 0;
    uint64_t next_feed_ = 0;
};

// A part's state taken over by another of its kind, all of it.
template <class Part>
void reload(const Part& from, Part& into) {
    std::vector<uint8_t> saved;
    from.save(saved);
    const uint8_t* in = saved.data();
    into.load(in);
    CHECK(in == saved.data() + saved.size());
}

inline common::FaultRecord fault(const char* path, common::EffectKind kind, double from, double until) {
    common::FaultRecord record{.path = path, .effect = {}, .activation = {}};
    record.effect.kind = kind;
    record.activation.from = from;
    record.activation.until = until;
    return record;
}

}  // namespace sim::mk60e5::test
