// SPDX-License-Identifier: GPL-3.0-or-later

#include "canopen/channel_bus.h"

#include <algorithm>
#include <array>

namespace canopen
{

ChannelBus::ChannelBus(std::shared_ptr<can::Channel> channel)
    : channel_(std::move(channel))
{
}

void ChannelBus::send(const helpers::CanFrame& frame)
{
    if (auto sent = channel_->send(frame); !sent.has_value())
    {
        throw ChannelBusError("cannot send: " + sent.error().message);
    }
}

void ChannelBus::poll(Duration budget)
{
    const Clock::time_point deadline = Clock::now() + budget;
    std::array<helpers::CanFrame, 32> batch;

    // Waits for the first batch only; whatever arrived alongside it is taken
    // without waiting, so a predicate is checked as soon as its frame is in.
    Duration wait = std::max(budget, Duration { 1 });
    for (;;)
    {
        auto count = channel_->receive(batch, wait);
        if (!count.has_value())
        {
            throw ChannelBusError("cannot receive: " + count.error().message);
        }
        for (size_t i = 0; i < *count; ++i)
        {
            deliver(batch[i]);
        }
        if (*count < batch.size() || Clock::now() >= deadline)
        {
            return;
        }
        wait = Duration { 0 };
    }
}

Clock::time_point ChannelBus::now() const
{
    return Clock::now();
}

} // namespace canopen
