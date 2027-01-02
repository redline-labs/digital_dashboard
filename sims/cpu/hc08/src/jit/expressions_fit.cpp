// That the scratch registers suffice, checked as this compiles; there is no code here.
//
// In a file of its own because of GCC 15.3: where a file both evaluates perform() over Expressions at compile time and
// calls it, the code of the call is wrong (PSHA wrote to the address in A), at any optimisation level and without a
// warning. hc08_test_core and hc08_engine_diff notice.
#include "expressions.h"

namespace sim::hc08::jit {

namespace {

// Whether the registers suffice for every instruction. (With operands that do not fold: what folds needs fewer.)
consteval bool all_fit() {
    for (const auto* const page : {&kOpcodes, &kOpcodes9E}) {
        for (const OpInfo& info : *page) {
            if (is_helper(info.op)) {
                continue;
            }
            const Insn in{.op = info.op, .mode = info.mode, .length = info.length, .cycles = 1, .bit = 3, .b = {0x92, 0x35, 0x57}};
            Expressions e(0x1234);
            if (!perform(e, in) || !e.finish()) {
                return false;
            }
        }
    }
    return true;
}
static_assert(all_fit());

}  // namespace

}  // namespace sim::hc08::jit
