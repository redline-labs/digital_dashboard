#include "host/debug/session.h"

namespace sim::common {

nlohmann::json RunResult::to_json() const {
    nlohmann::json j{{"reason", reason}, {"t", t}, {"pc", pc}, {"where", where}};
    if (!line.empty()) {
        j["line"] = line;
    }
    if (id) {
        j["id"] = *id;
    }
    return j;
}

RunResult DebugSession::result(const std::string& reason, std::optional<int> id) {
    RunResult r;
    r.reason = reason;
    r.t = target_.seconds();
    r.pc = target_.pc();
    r.where = debugger_.where(r.pc);
    if (const auto here = target_.source() != nullptr ? target_.source()->place(r.pc) : std::nullopt) {
        const std::string& text = here->function->lines[here->statement->line - 1];
        r.line = text.substr(std::min(text.find_first_not_of(' '), text.size()));
    }
    r.id = id;
    return r;
}

RunResult DebugSession::run_to_tick(uint64_t tick) {
    target_.clear_exit();
    for (;;) {
        const TargetStop stop = target_.run_until(tick);
        switch (stop.kind) {
            case TargetStopKind::PcWatch:
                target_.skip_pc_once(stop.pc);  // the next run passes it
                if (debugger_.on_pc(stop.pc)) {
                    return result("break", debugger_.last_breakpoint());
                }
                continue;
            case TargetStopKind::DataWatch:
                return result("watch", debugger_.take_watch_hit());
            case TargetStopKind::Exit:
                return result("exit");
            case TargetStopKind::Fault:
                return result("fault");
            case TargetStopKind::Time:
                return result("time");
        }
    }
}

RunResult DebugSession::run_until(double t_seconds) {
    return run_to_tick(target_.ticks(t_seconds));
}

RunResult DebugSession::run_for(double seconds) {
    return run_to_tick(target_.now() + target_.ticks(seconds));
}

bool DebugSession::step_one(RunResult* stopped) {
    target_.skip_pc_once(target_.pc());
    // a sleeping CPU: time passes until an interrupt wakes it (at most a second)
    const TargetStop stop = target_.step_instruction(target_.ticks(1.0));
    switch (stop.kind) {
        case TargetStopKind::DataWatch:
            *stopped = result("watch", debugger_.take_watch_hit());
            return false;
        case TargetStopKind::Exit:
            *stopped = result("exit");
            return false;
        case TargetStopKind::Fault:
            *stopped = result("fault");
            return false;
        case TargetStopKind::PcWatch:
        case TargetStopKind::Time:
            break;
    }
    if (!target_.stepped()) {
        *stopped = result("time");  // asleep for the whole second
        return false;
    }
    return true;
}

bool DebugSession::run_back(uint64_t pc, uint64_t stack_pointer, RunResult* stopped) {
    const uint64_t end = target_.now() + target_.ticks(10.0);
    target_.watch_pc(pc, true);
    bool back = false;
    for (;;) {
        const TargetStop stop = target_.run_until(end);
        if (stop.kind != TargetStopKind::PcWatch) {
            *stopped = stop.kind == TargetStopKind::DataWatch ? result("watch", debugger_.take_watch_hit())
                       : stop.kind == TargetStopKind::Exit    ? result("exit")
                       : stop.kind == TargetStopKind::Fault   ? result("fault")
                                                              : result("time");
            break;
        }
        target_.skip_pc_once(stop.pc);
        // (deeper in the stack it is another call's: this one's calls itself)
        if (stop.pc == pc && target_.stack_pointer() >= stack_pointer) {
            back = true;
            break;
        }
        if (debugger_.on_pc(stop.pc)) {
            *stopped = result("break", debugger_.last_breakpoint());
            break;
        }
    }
    target_.watch_pc(pc, debugger_.breaks_at(pc));
    return back;
}

bool DebugSession::step_through(RunResult* stopped) {
    for (;;) {
        const uint64_t pc = target_.pc();
        const uint64_t sp = target_.stack_pointer();
        if (!step_one(stopped)) {
            return false;
        }
        if (!target_.interrupted()) {
            return true;
        }
        if (!run_back(pc, sp, stopped)) {
            return false;
        }
    }
}

bool DebugSession::step_call(uint32_t length, RunResult* stopped) {
    const uint64_t back = target_.pc() + length;
    const uint64_t sp = target_.stack_pointer();
    return step_through(stopped) && (target_.pc() == back || run_back(back, sp, stopped));
}

RunResult DebugSession::step(int count, bool over) {
    RunResult stopped;
    for (int k = 0; k < count; k++) {
        const Decoded insn = target_.decode(target_.pc());
        const bool stepped = !over       ? step_one(&stopped)
                             : insn.call ? step_call(insn.length, &stopped)
                                         : step_through(&stopped);
        if (!stepped) {
            return stopped;
        }
    }
    return result("step");
}

bool DebugSession::step_line(bool over, RunResult* stopped) {
    const Source& source = *target_.source();
    auto from = source.place(target_.pc());
    for (int k = 0; k < 1'000'000; k++) {
        const Decoded insn = target_.decode(target_.pc());
        if (insn.call && !over) {
            const uint64_t back = target_.pc() + insn.length;
            const uint64_t sp = target_.stack_pointer();
            if (!step_through(stopped)) {
                return false;
            }
            const auto in = source.place(target_.pc());
            if (in && in->function->address == target_.pc()) {
                return true;
            }
            if (target_.pc() != back && !run_back(back, sp, stopped)) {
                return false;
            }
        } else if (!(insn.call ? step_call(insn.length, stopped) : step_through(stopped))) {
            return false;
        }
        const auto here = source.place(target_.pc());
        if (insn.ret) {
            if (!here) {
                return true;  // to code there is no C for
            }
            from = here;  // the rest of the line that called
        }
        if (here && here->statement->start && here->statement->code.first == target_.pc() &&
            !(from && from->function == here->function && from->statement->line == here->statement->line)) {
            return true;
        }
        if (debugger_.breaks_at(target_.pc()) && debugger_.on_pc(target_.pc())) {  // in the middle of the line
            *stopped = result("break", debugger_.last_breakpoint());
            return false;
        }
    }
    *stopped = result("time");
    return false;
}

RunResult DebugSession::step_lines(int count, bool over) {
    RunResult stopped;
    for (int k = 0; k < count; k++) {
        if (!step_line(over, &stopped)) {
            return stopped;
        }
    }
    return result("step");
}

RunResult DebugSession::finish() {
    RunResult stopped;
    for (int k = 0; k < 10'000'000; k++) {
        const uint64_t pc = target_.pc();
        const Decoded insn = target_.decode(pc);
        if (!(insn.call ? step_call(insn.length, &stopped) : step_through(&stopped))) {
            return stopped;
        }
        if (insn.ret && target_.pc() != pc + insn.length) {  // (some are conditional)
            return result("finish");
        }
    }
    return result("time");
}

void DebugSession::snapshot(const std::string& name) {
    snapshots_[name] = target_.snapshot();
}

bool DebugSession::restore(const std::string& name) {
    const auto it = snapshots_.find(name);
    if (it == snapshots_.end()) {
        return false;
    }
    target_.restore(it->second);
    return true;
}

nlohmann::json DebugSession::snapshot_names() const {
    nlohmann::json out = nlohmann::json::array();
    for (const auto& [name, saved] : snapshots_) {
        out.push_back(name);
    }
    return out;
}

}  // namespace sim::common
