#include "bd992/board/pl.h"

#include <algorithm>
#include <utility>

#include "common/model_gap.h"
#include "common/registers.h"
#include "common/snapshot_io.h"

namespace sim::bd992 {

namespace {

using Word = common::RegisterFile<std::endian::little>;

}  // namespace

PlWindow::PlWindow(std::string name, std::vector<Fixed> fixed) : MmioDevice(std::move(name)) {
    for (const Fixed& f : fixed) {
        fixed_[f.offset & ~3u] = f.value;
    }
}

void PlWindow::touched() {
    if (!logged_) {
        logged_ = true;
        SPDLOG_WARN("model gap: {}: programmable logic accessed, modelled as register storage", name());
    }
}

uint32_t PlWindow::word(uint32_t at) const {
    if (const auto f = fixed_.find(at); f != fixed_.end()) {
        return f->second;
    }
    const auto r = regs_.find(at);
    return r != regs_.end() ? r->second : 0;
}

uint32_t PlWindow::read(uint32_t offset, unsigned size) {
    touched();
    return peek(offset, size);
}

uint32_t PlWindow::peek(uint32_t offset, unsigned size) {
    return Word::slice(word(offset & ~3u), offset, size);
}

void PlWindow::write(uint32_t offset, unsigned size, uint32_t value) {
    touched();
    const uint32_t at = offset & ~3u;
    regs_[at] = Word::merge(word(at), offset, size, value);
}

void PlWindow::reset() {
    regs_.clear();
}

void PlWindow::save(std::vector<uint8_t>& out) const {
    std::vector<std::pair<uint32_t, uint32_t>> sorted(regs_.begin(), regs_.end());
    std::sort(sorted.begin(), sorted.end());  // a snapshot's bytes do not depend on hashing order
    common::put_value(out, static_cast<uint64_t>(sorted.size()));
    for (const auto& [at, v] : sorted) {
        common::put_value(out, at);
        common::put_value(out, v);
    }
}

void PlWindow::load(const uint8_t*& in) {
    regs_.clear();
    uint64_t n = 0;
    common::get_value(in, n);
    for (uint64_t k = 0; k < n; ++k) {
        uint32_t at = 0, v = 0;
        common::get_value(in, at);
        common::get_value(in, v);
        regs_[at] = v;
    }
}

}  // namespace sim::bd992
