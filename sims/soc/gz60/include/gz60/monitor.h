// Monitor mode (data sheet, "Monitor Module"): what lets a programmer into the chip over one pin, PTA0, without any
// help from the software in its flash. Two things, kept apart here as they are in the part:
//
//   the hardware  decides at a reset whether monitor mode is entered (Entry), and then takes the reset and SWI vectors
//                 from the $FE page, keeps the COP off, and hides the flash until the security code was right
//   the ROM       352 bytes of code that talk to the host: eight bytes of security code, then six commands
//
// The ROM's code is Freescale's and is not in the tree; this is a model of what it does, like that of any other
// module. It was worked out from a unit's ROM, and gz60_test_monitor runs the two against each other when it is given
// one. Every delay below is the ROM's own in bus cycles, so that each edge on PTA0 comes when the real one's would.
//
// While the model has the chip the CPU is held (hc08::CpuMode::Held). It gets in by an address: the ROM's area is
// filled with an opcode that does not exist, which the machine hands to enter().
//
// Differences from a part: the ROM's bytes read as that opcode, its use of the stack below SP leaves no traces there,
// and the code at $1E00 that it calls with PTA1 high (a factory test, by the look of it) is not modelled. Nor is its
// slower start with the IRQ pin low, which this machine does not have.
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>

#include "common/timed.h"
#include "gz60/cgm.h"
#include "gz60/cop.h"
#include "gz60/ports.h"
#include "hc08/machine.h"

namespace sim::gz60 {

class Monitor final : public common::Timed {
   public:
    static constexpr uint16_t kRom = 0xFE20;
    static constexpr uint16_t kRomEnd = 0xFF80;
    static constexpr uint16_t kVectors = 0xFEFC;  // SWI, reset
    static constexpr uint16_t kCode = 0xFFF6;     // the security code: eight bytes of flash, usually vectors
    static constexpr uint32_t kCyclesPerBit = 278;
    // What a hidden byte of flash reads as. The data sheet only calls it "an invalid value"; not seen on a part.
    static constexpr uint8_t kHidden = 0xAD;

    Monitor(hc08::Machine& machine, Ports& ports, Cop& cop, Cgm& cgm);

    // The high voltage (VTST) on the IRQ pin. With it at a reset, and PTA0, PTA1, PTB0, PTB1 = 1, 0, 1, 0, a part is
    // in monitor mode whatever is in its flash. Without it, only one whose reset vector is blank is.
    void set_test_voltage(bool on);

    // Monitor mode was entered at the last reset.
    bool active() const {
        return entry_ != Entry::User;
    }
    // The flash can be read: the code was right once since power-on.
    bool unlocked() const {
        return unlocked_;
    }

    // To compare the model with a part's own ROM: puts that in its place, and leaves the flash readable whatever the
    // code was. (How the hardware lets the ROM itself read the code is not known, so with a ROM it cannot be hidden.)
    void run_rom(std::span<const uint8_t> rom);
    void never_hide_flash();

    uint64_t next_event() const override {
        return phase_ == Phase::Off ? kNever : at_;
    }
    void sync(uint64_t now) override;
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    enum class Entry : uint8_t { User, Forced, Normal };
    // What happens at at_.
    enum class Phase : uint8_t {
        Off,         // the CPU runs
        StartBit,    // waiting for the line to go low
        Sample,      // one of the samples of a bit
        LineIdle,    // waiting for the line to be high, before sending
        Edge,        // a bit of a byte going out
        BreakIdle,   // waiting for the line to be high, before a break
        BreakStart,
        BreakEnd,
        Act,         // act_
    };
    enum class Sampling : uint8_t { Byte, Cancel };
    // What a received byte is.
    enum class Want : uint8_t { Code, RestOfCode, Opcode, AddressHigh, AddressLow, Data };
    // What follows once a byte has gone out.
    enum class Sent : uint8_t { Echo, FirstOfTwo, StackHigh, Last };
    enum class Act : uint8_t { CodeDone, Load, LoadFirst, LoadSecond, Store, Run };

    std::optional<Entry> entry_conditions() const;
    void apply();
    bool enter(uint16_t pc);
    void step();

    // Each begins `cycles` after at_, and ends in the function named.
    void receive(uint32_t cycles, Want want);      // received()
    void sample_bit(uint32_t cycles);              // sampled()
    void send(uint32_t cycles, uint8_t byte, Sent then);  // sent()
    void send_break(uint32_t cycles);              // the next command
    void wait_for_cancel(uint32_t cycles);         // execute()
    void act(uint32_t cycles, Act what);

    void sampled(bool one);
    void received(bool ok);
    void sent();
    void next_code_byte(bool matches);
    void decode(uint32_t cycles);
    void execute();
    void do_act();
    void code_done();

    void after(uint32_t cycles) {
        at_ += uint64_t{cycles} * m_.ticks_per_cycle();
    }
    bool line() {
        return (m_.read(0x0000) & 1) != 0;
    }
    void drive(bool low);
    void push(uint8_t value) {
        m_.write(m_.cpu.sp--, value);
    }
    uint8_t pull() {
        return m_.read(++m_.cpu.sp);
    }

    hc08::Machine& m_;
    Ports& ports_;
    Cop& cop_;
    Cgm& cgm_;

    // the hardware
    bool test_voltage_ = false;
    Entry entry_ = Entry::User;
    bool unlocked_ = false;
    bool never_hide_ = false;

    // the ROM
    Phase phase_ = Phase::Off;
    uint64_t at_ = 0;
    Want want_ = Want::Code;
    Sampling sampling_ = Sampling::Byte;
    Sent then_ = Sent::Echo;
    Act act_ = Act::CodeDone;
    uint8_t samples_ = 0;
    uint8_t highs_ = 0;
    uint8_t bit_ = 0;  // of a byte, from the start bit; or of the wait for a cancel
    uint8_t byte_ = 0;
    uint8_t opcode_ = 0;
};

}  // namespace sim::gz60
