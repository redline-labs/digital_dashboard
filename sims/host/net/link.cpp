#include "net/link.h"

#include <algorithm>
#include <utility>

namespace sim::host::net {

Link::Link(Gateway& gateway, common::BusHost& host, std::function<bool(std::span<const uint8_t>)> to_mac)
    : Timed("eth.link", common::Timing::Timed),
      gw_(gateway),
      host_(host),
      to_mac_(std::move(to_mac)),
      latency_(std::max<uint64_t>(host.hz() / 100'000, 1)),  // 10 us
      tick_period_(std::max<uint64_t>(host.hz() / 100, 1)) {  // 10 ms
    gw_.to_device = [this](std::span<const uint8_t> f) {
        const uint64_t at = host_.now() + latency_;
        pending_.push_back({at, std::vector<uint8_t>(f.begin(), f.end())});
        host_.reschedule(at);
    };
}

double Link::seconds() const {
    return static_cast<double>(host_.now()) / static_cast<double>(host_.hz());
}

void Link::from_mac(std::span<const uint8_t> frame) {
    const bool had = gw_.connections() > 0;
    gw_.from_device(frame, seconds());
    if (!had && gw_.connections() > 0) {
        next_tick_ = host_.now() + tick_period_;
        host_.reschedule(next_tick_);
    }
}

uint64_t Link::next_event() const {
    uint64_t next = sim::kNever;
    if (!pending_.empty()) {
        next = pending_.front().at;
    }
    if (gw_.connections() > 0) {
        next = std::min(next, next_tick_);
    }
    return next;
}

void Link::sync(uint64_t now) {
    while (!pending_.empty() && pending_.front().at <= now) {
        const Pending p = std::move(pending_.front());
        pending_.pop_front();
        if (to_mac_ && to_mac_(p.frame)) {
            ++delivered_;
        } else {
            ++refused_;
        }
    }
    if (gw_.connections() > 0 && now >= next_tick_) {
        gw_.tick(static_cast<double>(now) / static_cast<double>(host_.hz()));
        next_tick_ = now + tick_period_;
    }
}

void Link::reset() {
    pending_.clear();
    next_tick_ = 0;
}

}  // namespace sim::host::net
