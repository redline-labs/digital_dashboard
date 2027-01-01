// A machine for the tests: flash at 0 with a vector table, whose handlers spin where they start, and RAM.
#pragma once

#include <array>
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <vector>

#include "mcore/assembler.h"
#include "mcore/machine.h"
#include "mcore/mpu.h"
#include "mctest/test.h"

namespace sim::mcore::test {

inline constexpr uint32_t kCode = 0x1000;  // where a case's program starts
inline constexpr uint32_t kHandlers = 0x2000;
inline constexpr uint32_t kHandlerSize = 0x10;
inline constexpr uint32_t kOtherTable = 0x800;  // another vector table, and its handlers
inline constexpr uint32_t kOtherHandlers = 0x3000;
inline constexpr uint32_t kRam = 0x40'0000;
inline constexpr uint32_t kRamSize = 0x1'0000;
inline constexpr int kNoException = -1;

inline constexpr std::array kEngines = {Engine::Interpreter, Engine::Block, Engine::Jit};

struct Bench {
    explicit Bench(Engine engine = Engine::Block) : Bench(MachineConfig{.code_size = 0x1'0000, .engine = engine}) {
    }
    explicit Bench(const MachineConfig& config) : machine(config) {
        for (uint32_t v = 0; v < 64; ++v) {
            put32(4 * v, kHandlers + kHandlerSize * v);
            put16(kHandlers + kHandlerSize * v, encode::br(0, 0));
            put32(kOtherTable + 4 * v, kOtherHandlers + kHandlerSize * v);
            put16(kOtherHandlers + kHandlerSize * v, encode::br(0, 0));
        }
    }

    void put16(uint32_t address, uint16_t halfword) {
        store_be16(&rom[address], halfword);
    }
    void put32(uint32_t address, uint32_t word) {
        store_be32(&rom[address], word);
    }
    void put(uint32_t address, const std::vector<uint16_t>& words) {
        for (const uint16_t word : words) {
            put16(address, word);
            address += 2;
        }
    }

    // What has been put, and `program` at kCode, which is to run with this PSR.
    void start(const std::vector<uint16_t>& program, uint32_t psr) {
        put(kCode, program);
        machine.mem.add_rom(0, rom, "flash");
        machine.mem.add_ram(kRam, kRamSize, "ram");
        machine.set_code(rom);
        machine.cpu.write_psr(psr);
        machine.cpu.pc = kCode;
    }

    // Until the core spins. The number of the exception whose handler that is in, or kNoException.
    int run(uint64_t until = 100'000) {
        machine.run_until(until);
        if (!machine.spinning()) {
            return kNoException;
        }
        const uint32_t pc = machine.cpu.pc;
        for (const uint32_t handlers : {kHandlers, kOtherHandlers}) {
            if (pc >= handlers && pc < handlers + 64 * kHandlerSize) {
                return int((pc - handlers) / kHandlerSize);
            }
        }
        return kNoException;
    }

    uint32_t& r(size_t n) {
        return machine.cpu.r[n];
    }
    uint32_t epc() const {
        return machine.cpu.cr[control::kEpc];
    }
    uint32_t epsr() const {
        return machine.cpu.cr[control::kEpsr];
    }
    uint32_t psr() const {
        return machine.cpu.read_psr();
    }

    std::vector<uint8_t> rom = std::vector<uint8_t>(0x1'0000);
    Machine machine;
};

// Registers that read 0, for a device that is there for its events.
class Silent : public Device {
   public:
    using Device::Device;

    uint32_t read(uint32_t, unsigned) override {
        return 0;
    }
    void write(uint32_t, unsigned, uint32_t) override {
    }
};

// One event.
class Alarm final : public Silent {
   public:
    explicit Alarm(uint64_t at) : Silent("alarm", common::Timing::Timed), at_(at) {
    }

    uint64_t next_event() const override {
        return at_;
    }
    void sync(uint64_t now) override {
        if (now >= at_) {
            fired_at = now;
            at_ = kNever;
        }
    }

    uint64_t fired_at = 0;

   private:
    uint64_t at_;
};

// An interrupt controller with one source.
class OneSource final : public Silent, public InterruptController {
   public:
    explicit OneSource(uint32_t vector, bool fast = false) : Silent("controller"), request_{vector, fast} {
    }

    void set_line(int, bool on) override {
        on_ = on;
        machine_->irq_changed();
    }
    Request request() const override {
        return on_ ? request_ : Request{};
    }

   private:
    Request request_;
    bool on_ = false;
};

// Raises its line every `period` ticks. A write takes it back.
class PeriodicFlag final : public Silent {
   public:
    PeriodicFlag(uint64_t period, InterruptController& controller)
        : Silent("flag", common::Timing::Timed), line_(&controller, 0), period_(period), next_(period) {
    }

    uint64_t next_event() const override {
        return next_;
    }
    void sync(uint64_t now) override {
        while (now >= next_) {
            raised_at.push_back(next_);
            next_ += period_;
            line_.set(true, now);
        }
    }
    void write(uint32_t, unsigned, uint32_t) override {
        ++acknowledged;
        line_.set(false, machine_->now());
    }

    std::vector<uint64_t> raised_at;
    size_t acknowledged = 0;

   private:
    common::IrqLine line_;
    uint64_t period_;
    uint64_t next_;
};

}  // namespace sim::mcore::test
