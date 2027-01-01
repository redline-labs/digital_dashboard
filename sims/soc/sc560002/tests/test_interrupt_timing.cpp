// When a request that the program forces reaches the core, by instructions: with the code uncached and cached, around
// idly4, and behind a line that the cache does not have. Measured on a unit (November and December 2026). And who may
// write the levels. All on every engine.
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <vector>

#include "machine_cases.h"
#include "sc560002/intc.h"
#include "sc560002/map.h"

using namespace sim::mcore;
using namespace sim::mcore::encode;
using namespace sim::mcore::test;
using sim::sc560002::Intc;
namespace map = sim::sc560002::map;

namespace {

constexpr uint32_t kCacheOn = 0xFF27;  // every way for both, invalidated first
constexpr uint32_t kSource = 19;
constexpr uint32_t kLevel = 5;
constexpr uint32_t kFastAutovector = 11;

constexpr uint16_t kAdd = addi(1, 1);
// What forces the request, with r2 at the register.
constexpr uint16_t kLoadForced = ld(3, 2, 0);
constexpr uint16_t kSetSource = bseti(3, kSource);
constexpr uint16_t kForce = st(3, 2, 0);

// The program is 32 instructions, then its literals.
constexpr size_t kInstructions = 32;
constexpr uint32_t kForceRegister = 2 * kInstructions;  // offset of the literal with its address
constexpr uint32_t kTarget = kForceRegister + 4;        // and of a jsri's target
constexpr uint32_t kTargetIndex = 24;

void add_controller(Bench& b) {
    const auto intc = std::make_shared<Intc>();
    b.machine.add(intc, Intc::placement(map::kIntc));
    b.machine.set_interrupt_controller(intc.get());
}

// Runs `body`, filled up with additions, and gives the index of the instruction that the interrupt came before.
uint32_t interrupted_at(Engine engine, bool cached, std::vector<uint16_t> body) {
    body.resize(kInstructions, kAdd);
    const uint32_t target = kCode + 2 * kTargetIndex;
    body.insert(body.end(),
                {uint16_t(map::kIntc >> 16), uint16_t(map::kIntc + 8), uint16_t(target >> 16), uint16_t(target)});
    Bench b(engine);
    b.start(body, psr::kS | psr::kFe);
    add_controller(b);
    b.machine.mem.write(map::kIntc + 0x40 + kSource, 1, kLevel);
    b.machine.mem.write(map::kIntc + 0x18, 4, 1u << kLevel);
    (void)b.machine.mem.read(map::kIntc, 2);
    if (cached) {
        b.machine.cost.write_control(kCacheOn);
    }
    CHECK_EQ(b.run(), kFastAutovector);
    return (b.machine.cpu.cr[control::kFpc] - kCode) / 2;
}

constexpr uint16_t load_address(uint32_t at) {
    return lrw(2, at, kForceRegister);
}

std::vector<uint16_t> concat(std::initializer_list<std::vector<uint16_t>> parts) {
    std::vector<uint16_t> all;
    for (const std::vector<uint16_t>& part : parts) {
        all.insert(all.end(), part.begin(), part.end());
    }
    return all;
}

const std::vector<uint16_t> kForcing = {load_address(0), kLoadForced, kSetSource, kForce};
constexpr uint32_t kAfterForcing = 4;

}  // namespace

TEST(forced_request_comes_some_instructions_later) {
    for (const Engine engine : kEngines) {
        CHECK_EQ(interrupted_at(engine, false, kForcing), kAfterForcing + 2);
        CHECK_EQ(interrupted_at(engine, true, kForcing), kAfterForcing + 5);  // (one of them in a line to be read)
    }
}

// The four instructions after an idly4 run before an interrupt.
TEST(idly4_holds_a_forced_request) {
    for (const Engine engine : kEngines) {
        const auto after = [&](const std::vector<uint16_t>& program) { return interrupted_at(engine, false, program); };
        CHECK_EQ(after(concat({kForcing, {idly4()}})), 5u + 4);
        CHECK_EQ(after({load_address(0), kLoadForced, kSetSource, idly4(), kForce}), 5u + 3);
        // (over by the time of the request)
        CHECK_EQ(after({load_address(0), idly4(), kLoadForced, kSetSource, kForce}), 5u + 2);
    }
}

// Where code runs ahead of its stores, a request that comes while the idly4 runs is taken before it, and a jsri counts
// as two of the four instructions.
TEST(idly4_where_the_code_runs_ahead) {
    for (const Engine engine : kEngines) {
        const auto after = [&](const std::vector<uint16_t>& rest) {
            return interrupted_at(engine, true, concat({kForcing, rest}));
        };
        CHECK_EQ(after({kAdd, kAdd, kAdd, kAdd, idly4()}), 8u);
        CHECK_EQ(after({kAdd, kAdd, kAdd, idly4()}), 8u + 4);
        CHECK_EQ(after({kAdd, kAdd, kAdd, idly4(), kAdd, kAdd, jsri(20, kTarget)}), kTargetIndex);
    }
}

// The fetch of the next line holds up the store and the code alike: as many instructions run as with the line there.
TEST(store_waits_behind_a_cold_line) {
    constexpr uint32_t kWarmer = 15;  // an instruction in the next line, which comes back
    for (const Engine engine : kEngines) {
        const auto after = [&](uint16_t first) {
            std::vector<uint16_t> program = {first, load_address(2), kLoadForced, kSetSource, kAdd, kForce};
            program.resize(kInstructions, kAdd);
            program[kWarmer] = br(2 * kWarmer, 2);
            return interrupted_at(engine, true, program);
        };
        const uint32_t warm = after(br(0, 2 * kWarmer));
        CHECK_EQ(after(kAdd), warm);
        CHECK(warm == 6 + 5 || warm == 6 + 6);
    }
}

// A user's store to a level has no effect and is an access error, and the other registers are for users too.
TEST(levels_are_for_supervisors) {
    constexpr uint32_t kLevels = map::kIntc + Intc::kPriorityLevels;
    constexpr uint32_t kFier = map::kIntc + 0x18;
    constexpr uint32_t kValue = 0x0102'0304;
    constexpr int kAccessError = 2;
    for (const Engine engine : kEngines) {
        const auto store = [&](uint32_t psr, uint32_t address, int exception) {
            Bench b(engine);
            b.start({st(2, 3, 0), br(2, 2)}, psr);
            add_controller(b);
            b.r(2) = kValue;
            b.r(3) = address;
            CHECK_EQ(b.run(), exception);
            CHECK_EQ(b.machine.mem.bad_accesses.count(BadAccessKind::UserToSupervisor),
                     exception == kAccessError ? 1u : 0u);
            return b.machine.mem.read(address, 4);
        };
        CHECK_EQ(store(psr::kEe, kLevels, kAccessError), 0u);
        CHECK_EQ(store(psr::kS, kLevels, kNoException), kValue);
        CHECK_EQ(store(psr::kEe, kFier, kNoException), kValue);
    }
}
