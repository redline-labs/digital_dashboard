// The in-process driver of one simulated PDM: what the agent methods serve and what a test calls directly. Time only moves inside run/step/finish; a run stops at a breakpoint or a
// stopping watch and says why.
#pragma once

#include <map>
#include <memory>
#include <optional>
#include <string>

#include "host/control.h"
#include "host/debug/session.h"
#include "pdm32/top/instance.h"
#include "pdm32/top/scenario.h"

namespace sim::pdm32 {

struct SessionOptions {
    InstanceConfig instance;
    std::optional<Scenario> scenario;  // prepared on the instance (harness, events)
    bool allow_write = false;
};

class SimSession {
   public:
    explicit SimSession(SessionOptions options);

    Instance& instance() {
        return *instance_;
    }
    common::Debugger& debugger() {
        return debug_->debugger();
    }
    common::DebugSession& debug() {
        return *debug_;
    }
    bool allow_write() const {
        return options_.allow_write;
    }

    common::RunResult run_until(double t_seconds);
    common::RunResult run_for(double seconds);
    // `count` instructions; `over` runs a JSR/BSR to its return
    common::RunResult step(int count, bool over);
    // runs until the current function returns (an RTS/RTI that takes SP above its value now)
    common::RunResult finish();
    // power-on reset of the PDM (the harness, breakpoints and watches stay)
    void reset();

    void snapshot(const std::string& name);
    bool restore(const std::string& name);
    common::json snapshot_names() const;

    void can_send(const common::CanFrame& frame);

    common::json status();
    common::json outputs();
    common::json inputs();

   private:
    SessionOptions options_;
    std::unique_ptr<Instance> instance_;
    std::unique_ptr<common::DebugSession> debug_;
};

// The output status byte in words ("on", "fault", "overcurrent", "retries done", "off").
std::string describe_output_status(uint8_t status);

}  // namespace sim::pdm32
