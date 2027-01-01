#include "mk60e5/board/valve_latch.h"

#include "common/model_gap.h"
#include "common/snapshot_io.h"

namespace sim::mk60e5 {

using common::get_value;
using common::put_value;

namespace {

constexpr uint32_t kDriverBits = 0x0FFF;
constexpr uint32_t kAlwaysSet = 1u << 12;
constexpr uint32_t kIdle = 1u << 13;

}  // namespace

ValveLatch::ValveLatch(const common::FaultSite& site)
    : readback_fault_(site, "readback",
                      "bits of the read-back of the valve driver outputs stuck at a level or inverted (the outputs "
                      "themselves unaffected)",
                      "stuck, flip", common::BitForce{}, [this](int, const common::BitForce& forced) {
                          rb_stuck_mask = uint16_t(forced.stuck_mask);
                          rb_stuck_val = uint16_t(forced.stuck_value);
                          rb_flip = uint16_t(forced.flip);
                      }) {
}

uint32_t ValveLatch::xfer(uint32_t word, unsigned) {
    if ((word & ~kDriverBits) != 0) {
        static model_gap::Once<1> other_bits;
        model_gap::warn(other_bits,
                        "valves: latch word 0x{:04x} sets bits outside the twelve driver bits, not modelled", word);
    }

    const auto latched = uint16_t(last() & kDriverBits);
    const Valves::OutputFeedback outputs =
        feedback ? feedback() : Valves::OutputFeedback{.rail_up = true, .conducting = latched};
    active_ = outputs.rail_up && (active_ || latched != 0);

    uint32_t reply = kAlwaysSet | (active_ ? 0 : kIdle);
    if (outputs.rail_up) {
        reply |= ~uint32_t(outputs.conducting) & kDriverBits;
        active_ = true;
    }
    reply = ((reply ^ rb_flip) & ~uint32_t(rb_stuck_mask)) | (rb_stuck_val & rb_stuck_mask);

    pattern.set(uint16_t(word), 0);
    return reply;
}

void ValveLatch::save(std::vector<uint8_t>& out) const {
    put_value(out, last());
    put_value(out, rb_stuck_mask);
    put_value(out, rb_stuck_val);
    put_value(out, rb_flip);
    put_value(out, active_);
}

void ValveLatch::load(const uint8_t*& in) {
    uint16_t saved = 0;
    get_value(in, saved);
    pattern.restore(saved);
    get_value(in, rb_stuck_mask);
    get_value(in, rb_stuck_val);
    get_value(in, rb_flip);
    get_value(in, active_);
}

}  // namespace sim::mk60e5
