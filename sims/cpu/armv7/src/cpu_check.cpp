// Instantiates the core over a minimal environment, so cpu.h is compiled (and warned about) with the library.
#include "armv7/cpu.h"

namespace sim::armv7 {
namespace {

struct NullEnv {
    Fault fetch16(uint32_t, uint16_t* hw) { *hw = 0; return {}; }
    Fault fetch32(uint32_t, uint32_t* w) { *w = 0; return {}; }
    Fault load(uint32_t, unsigned, uint32_t* v, bool) { *v = 0; return {}; }
    Fault store(uint32_t, unsigned, uint32_t, bool) { return {}; }
    Fault exclusive_mark(uint32_t, unsigned) { return {}; }
    Fault exclusive_check(uint32_t, unsigned, bool* pass) { *pass = true; return {}; }
    void exclusive_clear() {}
    void translation_changed(bool) {}
    void privilege_changed() {}
    void code_changed() {}
    void send_event() {}
    bool read_phys(uint32_t, uint32_t* v) { *v = 0; return true; }
    uint64_t cycle_limit() const { return 0; }
    bool irq_pending() const { return false; }
    bool fiq_pending() const { return false; }
    bool watching() const { return false; }
    bool pc_watched(uint32_t) const { return false; }
    Stop on_exception(Vector, uint32_t) { return {}; }
};

}  // namespace

Stop interpret_null(CpuState& s) {
    NullEnv env;
    return interpret(s, env);
}

}  // namespace sim::armv7
