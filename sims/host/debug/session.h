// The in-process debugging driver of one simulated device, whatever its CPU: time moves only inside run, step and
// finish; a run stops at a breakpoint or a stopping watch and says why. Each simulator's session owns one, with its
// target, and adds what is its own (a connector, a console).
#pragma once

#include <any>
#include <map>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

#include "host/debug/debugger.h"
#include "common/debug/target.h"

namespace sim::common {

struct RunResult {
    std::string reason;  // "time" (reached), "break", "watch", "step", "finish", "exit", "fault"
    double t = 0;
    uint64_t pc = 0;
    std::string where;
    std::string line;       // of the firmware's C, if that is loaded
    std::optional<int> id;  // the breakpoint or watch

    nlohmann::json to_json() const;
};

class DebugSession {
   public:
    explicit DebugSession(DebugTarget& target) : target_(target), debugger_(target) {
    }

    DebugTarget& target() {
        return target_;
    }
    Debugger& debugger() {
        return debugger_;
    }

    RunResult run_until(double t_seconds);
    RunResult run_for(double seconds);
    RunResult run_to_tick(uint64_t tick);
    // `count` instructions; `over` runs a call, or an interrupt, to its return. A breakpoint on the way stops it.
    RunResult step(int count, bool over);
    // To where the next line of C begins, `count` times. Into the functions it calls whose C there is, unless `over`.
    RunResult step_lines(int count, bool over);
    // runs until the current function returns
    RunResult finish();

    // a whole-device snapshot by name (what restore() puts back)
    void snapshot(const std::string& name);
    bool restore(const std::string& name);
    nlohmann::json snapshot_names() const;

    RunResult result(const std::string& reason, std::optional<int> id = std::nullopt);

   private:
    // one instruction; false when a watch or an exit stopped it
    bool step_one(RunResult* stopped);
    // the same, with what interrupts it run to its return
    bool step_through(RunResult* stopped);
    // the call at the pc, and to its return
    bool step_call(uint32_t length, RunResult* stopped);
    // to where a call or an interrupt returns to
    bool run_back(uint64_t pc, uint64_t stack_pointer, RunResult* stopped);
    bool step_line(bool over, RunResult* stopped);

    DebugTarget& target_;
    Debugger debugger_;
    std::map<std::string, std::any> snapshots_;
};

}  // namespace sim::common
