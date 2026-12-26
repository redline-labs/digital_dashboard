// What the shared debugger relies on in any core's target, whatever the core: each core's test_target.cpp runs its own
// through it.
#pragma once

#include <cstdint>
#include <limits>
#include <string>

#include "common/debug/target.h"
#include "mctest/test.h"

namespace sim::common::test {

// `target` is about to run an instruction that moves the pc and does not touch memory's end.
inline void check_target(DebugTarget& target) {
    const uint64_t end = uint64_t{1} << (4 * target.address_digits());

    // every register that is listed reads by name as listed; a name that is almost one does not
    const nlohmann::json registers = target.registers();
    CHECK(registers.contains("pc") && registers.contains("sp") + registers.contains("r1") > 0);
    CHECK_EQ(registers["pc"].get<uint64_t>(), target.pc());
    for (const auto& [name, value] : registers.items()) {
        const auto read = target.read_register(name);
        CHECK(read.has_value());
        CHECK_EQ(read.value_or(0), value.is_boolean() ? uint64_t{value.get<bool>()} : value.get<uint64_t>());
    }
    for (const char* const name : {"", "r", "r-1", "r99", "r1 ", " r1", "R1", "PC", "pc.w", "nothing"}) {
        CHECK(!target.read_register(name));
        CHECK(!target.write_register(name, 1));
    }
    CHECK(!target.write_register("cycles", 1));

    // nothing is past the last address, however it is asked for
    constexpr uint64_t kLast = std::numeric_limits<uint64_t>::max();
    uint8_t bytes[4] = {};
    CHECK(!target.peek(end, bytes, 1) && !target.peek(end - 1, bytes, 2) && !target.peek(kLast, bytes, 2));
    CHECK(!target.poke(end, bytes, 1) && !target.poke(end - 1, bytes, 2) && !target.poke(kLast, bytes, 2));
    for (const uint64_t address : {end, kLast}) {
        const Decoded d = target.decode(address);
        CHECK(!d.valid && d.length > 0 && d.text == "??");
    }

    // time
    CHECK_EQ(target.ticks(2.0), target.ticks(1.0) * 2);
    CHECK_EQ(target.ticks(-1.0), 0u);

    CHECK(!target.peek(1, bytes, std::numeric_limits<size_t>::max()));

    // a step passes a watch on its instruction, asked to or not, and a snapshot takes it back
    const std::any before = target.snapshot();
    const uint64_t pc = target.pc();
    target.watch_pc(pc, true);
    CHECK(target.step_instruction(1000).kind == TargetStopKind::Time);
    CHECK(target.stepped());
    const uint64_t next = target.pc();
    CHECK(next != pc);
    target.restore(before);
    target.skip_pc_once(pc);
    CHECK(target.step_instruction(1000).kind == TargetStopKind::Time);
    CHECK_EQ(target.pc(), next);
    // however much time there is
    CHECK(target.step_instruction(kLast).kind == TargetStopKind::Time);
    CHECK(target.stepped());
    target.restore(before);
    CHECK_EQ(target.pc(), pc);
    CHECK_EQ(target.registers(), registers);
    // a run stops at it, before running it
    const TargetStop stop = target.run_until(target.now() + 1000);
    CHECK(stop.kind == TargetStopKind::PcWatch);
    CHECK_EQ(stop.pc, pc);
    target.watch_pc(pc, false);
    target.restore(before);

    // no time to step in: nothing ran
    target.step_instruction(0);
    CHECK(!target.stepped());
    CHECK_EQ(target.pc(), pc);
}

}  // namespace sim::common::test
