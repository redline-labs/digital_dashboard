// What the tests of the QSPI, the SCI and the ports share: a machine that runs no code, a log that can be read, and an
// interrupt controller that only remembers.
#pragma once

#include <cstdint>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <spdlog/sinks/ostream_sink.h>
#include <spdlog/spdlog.h>

#include "common/irq_line.h"
#include "common/model_gap.h"
#include "mcore/machine.h"
#include "mctest/test.h"

namespace sim::sc560002::test {

using mcore::BadAccessKind;
using mcore::Machine;
using mcore::MachineConfig;

// 80 MHz of core clock, in ticks of 240 MHz.
struct BareMachine {
    Machine m{MachineConfig{.code_size = 0x1'0000}};

    BareMachine() {
        const std::vector<uint8_t> flash(0x1'0000);
        m.mem.add_rom(0, flash, "flash");
        m.mem.add_ram(0x40'0000, 0x1'0000, "ram");
        m.set_code(flash);
    }
    void pass(uint64_t clocks) {
        m.cpu.cycles += clocks;
    }
};

// The log while it lives, every model gap warning again.
class LogCapture {
   public:
    LogCapture() : previous_(spdlog::default_logger()) {
        auto sink = std::make_shared<spdlog::sinks::ostream_sink_mt>(text_);
        sink->set_pattern("%l %v");
        spdlog::set_default_logger(std::make_shared<spdlog::logger>("capture", sink));
        model_gap::reset_all();
    }
    ~LogCapture() {
        spdlog::set_default_logger(previous_);
    }
    LogCapture(const LogCapture&) = delete;
    LogCapture& operator=(const LogCapture&) = delete;

    bool contains(const std::string& part) const {
        return text_.str().find(part) != std::string::npos;
    }

   private:
    std::shared_ptr<spdlog::logger> previous_;
    std::ostringstream text_;
};

struct Requests final : common::IrqSink {
    std::set<int> raised;
    void set_line(int source, bool on) override {
        if (on) {
            raised.insert(source);
        } else {
            raised.erase(source);
        }
    }
};

}  // namespace sim::sc560002::test
