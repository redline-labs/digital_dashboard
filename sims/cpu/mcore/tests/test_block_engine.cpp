// The engines that keep what they have made of the code: code that changes runs as changed, wherever a block led into
// it, and a run ends where the interpreter's does. More of the first is in test_machine.cpp, under "code"; the
// instructions themselves are compared by the engine-diff runs.
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "machine_cases.h"

using namespace sim::mcore;
using namespace sim::mcore::encode;
using namespace sim::mcore::test;

namespace {

constexpr uint32_t kRoutine = 0x1400;  // on another page than the program
constexpr uint32_t kDevice = 0x80'0000;

// Calls the routine at r6 three times, so that what it runs has been kept, and ends in a loop of two instructions: the
// machine holds a core that spins in one.
std::vector<uint16_t> call_three_times() {
    return {movi(7, 3), jsr(6), decne(7), bt(6, 2), br(8, 10), br(10, 8)};
}
constexpr uint32_t kCallsEnd = kCode + 8;

// A routine of two blocks, the second at `boundary`, where a page starts. r5 is 5 and what the second adds.
constexpr uint32_t entry_before(uint32_t boundary) {
    return boundary - 4;
}
std::vector<uint16_t> routine_over(uint32_t boundary) {
    return {movi(5, 5), br(boundary - 2, boundary), addi(5, 1), jmp(15)};
}

void run_from(Bench& b, uint32_t pc) {
    b.machine.cpu.pc = pc;
    b.machine.run_until(b.machine.now() + 100'000);
}

bool in_loop_at(const Bench& b, uint32_t pc) {
    return b.machine.cpu.pc == pc || b.machine.cpu.pc == pc + 2;
}

void put_ram(Bench& b, uint32_t address, const std::vector<uint16_t>& words) {
    for (const uint16_t word : words) {
        b.machine.mem.write(address, 2, word);
        address += 2;
    }
}

}  // namespace

// The RAM of a snapshot is loaded, not written.
TEST(restore_with_other_code_in_ram) {
    for (const Engine engine : kEngines) {
        Bench b(engine);
        b.start(call_three_times(), psr::kS);
        b.r(6) = kRam;
        put_ram(b, kRam, {movi(5, 9), jmp(15)});
        const Machine::Snapshot with_nine = b.machine.snapshot();
        put_ram(b, kRam, {movi(5, 5), jmp(15)});
        run_from(b, kCode);
        CHECK_EQ(b.r(5), 5u);
        b.machine.restore(with_nine);
        run_from(b, kCode);
        CHECK(in_loop_at(b, kCallsEnd));
        CHECK_EQ(b.r(5), 9u);
    }
}

// A run that ends inside a block ends where the interpreter's does.
TEST(run_ends_inside_a_block) {
    for (uint64_t until = 1; until <= 120; ++until) {
        std::optional<CpuState> first;
        for (const Engine engine : kEngines) {
            Bench b(engine);
            b.put(kRoutine, {movi(5, 5), jmp(15)});
            b.start(call_three_times(), psr::kS);
            b.r(6) = kRoutine;
            b.machine.run_until(until);
            if (!first) {
                first = b.machine.cpu;
            }
            CHECK_EQ(b.machine.cpu.cycles, first->cycles);
            CHECK_EQ(b.machine.cpu.pc, first->pc);
            CHECK(b.machine.cpu.r == first->r);
        }
    }
}

// The block that leads to the changed one stays as it was. Only its way on must not.
TEST(block_that_leads_into_rewritten_ram) {
    constexpr uint32_t kBoundary = kRam + 0x1000;
    constexpr uint32_t kRewrite = kCode + 0x100;
    for (const Engine engine : kEngines) {
        Bench b(engine);
        b.put(kRewrite, {sth(8, 9, 0), jsr(6), br(4, 6), br(6, 4)});
        b.start(call_three_times(), psr::kS);
        put_ram(b, entry_before(kBoundary), routine_over(kBoundary));
        b.r(6) = entry_before(kBoundary);
        b.r(8) = addi(5, 7);
        b.r(9) = kBoundary;
        run_from(b, kCode);
        CHECK(in_loop_at(b, kCallsEnd));
        CHECK_EQ(b.r(5), 6u);
        run_from(b, kRewrite);
        CHECK(in_loop_at(b, kRewrite + 4));
        CHECK_EQ(b.r(5), 12u);
    }
}

TEST(block_that_leads_into_patched_code) {
    for (const Engine engine : kEngines) {
        Bench b(engine);
        b.put(entry_before(kRoutine), routine_over(kRoutine));
        b.start(call_three_times(), psr::kS);
        b.r(6) = entry_before(kRoutine);
        run_from(b, kCode);
        CHECK_EQ(b.r(5), 6u);
        b.machine.patch_code(kRoutine, addi(5, 7));
        run_from(b, kCode);
        CHECK(in_loop_at(b, kCallsEnd));
        CHECK_EQ(b.r(5), 12u);
    }
}

// The MPU takes only the second block's page away, from a user: the first still runs.
TEST(block_that_leads_into_a_page_taken_away) {
    constexpr uint32_t kBoundary = kRam + 0x400;
    constexpr uint32_t k1K = 0x300;
    constexpr uint32_t kReadExecute = 0x16;
    constexpr uint32_t kAny = 0x1C;
    for (const Engine engine : kEngines) {
        Bench b(engine);
        b.start(call_three_times(), psr::kEe);
        put_ram(b, entry_before(kBoundary), routine_over(kBoundary));
        b.r(6) = entry_before(kBoundary);
        b.machine.add(std::make_shared<Mpu>(), {Mpu::kBase, Mpu::kSize});
        const auto set_region = [&](uint32_t index, uint32_t descriptor, uint32_t permissions) {
            b.machine.mem.write(Mpu::kBase + 0x204 + 8 * index, 4, permissions);
            b.machine.mem.write(Mpu::kBase + 0x200 + 8 * index, 4, descriptor | 1);
        };
        set_region(0, 0, kReadExecute);
        set_region(1, kRam | k1K, kAny);
        set_region(2, kBoundary | k1K, kAny);
        b.machine.mem.write(Mpu::kBase, 4, 1);
        run_from(b, kCode);
        CHECK(in_loop_at(b, kCallsEnd));
        CHECK_EQ(b.r(5), 6u);

        set_region(2, kBoundary | k1K, 0);
        run_from(b, kCode);
        CHECK_EQ(b.machine.cpu.pc, kHandlers + kHandlerSize * vector::kAccessError);
        CHECK_EQ(b.epc(), kBoundary);
        CHECK_EQ(b.r(5), 5u);
    }
}

// More blocks than a small store of native code holds, each a loop that leads to the next.
TEST(many_blocks) {
    constexpr uint32_t kBlocks = 150;
    std::vector<uint16_t> program = {movi(7, 3), movi(5, 0), movi(9, 3)};
    const auto here = [&] { return uint32_t(2 * program.size()); };
    const uint32_t start = here();
    for (uint32_t i = 0; i < kBlocks; ++i) {
        const uint32_t at = here();
        program.insert(program.end(), {addi(5, 1), decne(9), bt(at + 4, at), movi(9, 3), br(at + 8, at + 10)});
    }
    const uint32_t end = here();
    program.insert(program.end(), {decne(7), bt(end + 2, start), br(0, 0)});
    for (const Engine engine : kEngines) {
        Bench b(engine);
        b.start(program, psr::kS);
        b.run();
        CHECK_EQ(b.machine.cpu.pc, kCode + end + 4);
        CHECK_EQ(b.r(5), 3 * 3 * kBlocks);
    }
}

// A device that asks for the end of the run, which comes at an instruction's end and long before the limit.
TEST(exit_from_within_a_loop) {
    struct Button final : Silent {
        Button() : Silent("button") {
        }
        void write(uint32_t, unsigned, uint32_t) override {
            if (++writes % 5 == 0) {
                machine_->request_exit();
            }
        }
        uint32_t writes = 0;
    };
    constexpr uint64_t kLimit = uint64_t{1} << 40;
    for (const Engine engine : kEngines) {
        Bench b(engine);
        b.start({st(2, 3, 0), addi(4, 1), br(4, 0)}, psr::kS);
        auto button = std::make_shared<Button>();
        b.machine.add(button, {kDevice, 0x10});
        b.r(3) = kDevice;
        for (int press = 0; press < 2; ++press) {
            const uint32_t before = button->writes;
            const sim::common::Stop stop = b.machine.run_until(kLimit);
            CHECK(stop.kind == sim::common::StopKind::Exit);
            CHECK(button->writes >= before + 5);
            CHECK(b.machine.now() < kLimit / 1000);
            CHECK(b.machine.cpu.pc >= kCode && b.machine.cpu.pc <= kCode + 4);
            CHECK_EQ(b.r(4), b.machine.cpu.pc == kCode + 2 ? button->writes - 1 : button->writes);
            b.machine.clear_exit();
        }
    }
}

// Each word of a register list, in order: in the flash, over a boundary of its pages, and in the RAM.
TEST(snoop_sees_a_register_list) {
    constexpr uint32_t kWords = 8;
    for (const Engine engine : kEngines) {
        for (const uint32_t address : {0x5000u, 0x6000u - 12, kRam + 0x300}) {
            Bench b(engine);
            std::vector<std::pair<uint32_t, uint32_t>> expected;
            for (uint32_t i = 0; i < kWords; ++i) {
                expected.emplace_back(address + 4 * i, 0x1020'3040 * (i + 1) + address);
                if (address < kRam) {
                    b.put32(expected[i].first, expected[i].second);
                }
            }
            b.start({ldm(8), br(2, 2)}, psr::kS);
            if (address >= kRam) {
                for (const auto& [at, word] : expected) {
                    b.machine.mem.write(at, 4, word);
                }
            }
            std::vector<std::pair<uint32_t, uint32_t>> seen;
            b.machine.set_snoop([&](uint32_t at, unsigned size, uint32_t value) {
                CHECK_EQ(size, 4u);
                seen.emplace_back(at, value);
            });
            b.r(0) = address;
            b.run();
            CHECK(seen == expected);
            for (uint32_t i = 0; i < kWords; ++i) {
                CHECK_EQ(b.r(8 + i), expected[i].second);
            }
        }
    }
}

// Hooks that are set once the code has run see every access from then on, and none when they are gone.
TEST(hooks_set_after_the_code_has_run) {
    constexpr uint32_t kAt = kRam + 0x200;
    for (const Engine engine : kEngines) {
        Bench b(engine);
        b.start({movi(7, 3), ld(2, 3, 0), addi(2, 1), st(2, 3, 0), ldh(5, 3, 4), sth(5, 3, 6), decne(7), bt(14, 2),
                 br(16, 18), br(18, 16)},
                psr::kS);
        b.machine.mem.write(kAt, 4, 40);
        b.machine.mem.write(kAt + 4, 2, 0xBEEF);
        b.r(3) = kAt;
        run_from(b, kCode);
        CHECK_EQ(b.machine.mem.read(kAt, 4), 43u);
        CHECK_EQ(b.machine.mem.read(kAt + 6, 2), 0xBEEFu);

        uint32_t reads = 0;
        uint32_t writes = 0;
        uint32_t snooped = 0;
        b.machine.on_read = [&](uint32_t, unsigned, uint32_t) { ++reads; };
        b.machine.on_write = [&](uint32_t, unsigned, uint32_t, uint32_t) { ++writes; };
        b.machine.set_snoop([&](uint32_t, unsigned, uint32_t) { ++snooped; });
        run_from(b, kCode);
        CHECK_EQ(reads, 6u);
        CHECK_EQ(writes, 6u);
        CHECK_EQ(snooped, 6u);

        b.machine.on_read = nullptr;
        b.machine.on_write = nullptr;
        b.machine.set_snoop(nullptr);
        run_from(b, kCode);
        CHECK_EQ(reads + writes + snooped, 18u);
        CHECK_EQ(b.machine.mem.read(kAt, 4), 49u);
    }
}
