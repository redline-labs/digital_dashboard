#include "common/recorder.h"

#include <algorithm>
#include <tuple>

namespace sim::common {

void Recorder::clear() {
    std::ranges::fill(sites_, Site{});
    elsewhere_.clear();
    accesses_.clear();
    moves_.clear();
    branches_.clear();
}

uint64_t Recorder::instructions() const {
    const auto ran = std::ranges::count_if(sites_, [](const Site& s) { return s.count != 0; });
    return uint64_t(ran) + elsewhere_.size();
}

Profile Recorder::profile() const {
    Profile out;
    const auto add = [&out](uint32_t at, const Site& s) {
        if (s.count != 0) {
            out.instructions.push_back({at, s.count, s.conditional, s.taken});
        }
    };
    for (size_t k = 0; k < sites_.size(); k++) {
        add(code_ + (uint32_t(k) << shift_), sites_[k]);
    }
    for (const auto& [at, site] : elsewhere_) {
        add(at, site);
    }
    for (const auto& [k, b] : branches_) {
        out.branches.push_back({b.way, uint32_t(k >> 32), uint32_t(k), b.count});
    }
    for (const auto& [k, count] : accesses_) {
        out.accesses.push_back({uint32_t(k >> 32), uint32_t(k >> 8) & 0xFF'FFFF, uint8_t((k >> 1) & 0x7F), (k & 1) != 0, count});
    }
    for (const auto& [k, count] : moves_) {
        out.moves.push_back({uint32_t(k >> 24) & 0xFF'FFFF, uint32_t(k) & 0xFF'FFFF, uint8_t(k >> 48), count});
    }
    std::ranges::sort(out.instructions, {}, &Profile::Instruction::at);
    std::ranges::sort(out.branches, {}, [](const auto& b) { return std::tuple(b.from, b.to); });
    std::ranges::sort(out.accesses, {}, [](const auto& a) { return std::tuple(a.from, a.to, a.size, a.write); });
    std::ranges::sort(out.moves, {}, [](const auto& m) { return std::tuple(m.from, m.to, m.size); });
    return out;
}

}  // namespace sim::common
