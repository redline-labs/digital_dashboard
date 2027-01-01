// SPDX-License-Identifier: GPL-3.0-or-later
#include "pdm_protocol/link.h"

#include <algorithm>
#include <array>

#include "pdm_protocol/error.h"

namespace pdm_protocol
{

void ChannelLink::send(const helpers::CanFrame& frame)
{
    if (auto sent = channel_->send(frame); !sent)
    {
        throw ProtocolError("cannot send: " + sent.error().message);
    }
}

std::optional<helpers::CanFrame> ChannelLink::receive(Duration wait)
{
    const Duration deadline = now() + wait;
    while (pending_.empty())
    {
        const Duration left = deadline - now();
        if (left <= Duration::zero())
        {
            return std::nullopt;
        }
        std::array<helpers::CanFrame, 32> batch;
        auto count = channel_->receive(batch, std::max(std::chrono::duration_cast<can::Duration>(left), can::Duration { 1 }));
        if (!count)
        {
            throw ProtocolError("cannot receive: " + count.error().message);
        }
        pending_.insert(pending_.end(), batch.begin(), batch.begin() + static_cast<std::ptrdiff_t>(*count));
    }
    const helpers::CanFrame frame = pending_.front();
    pending_.pop_front();
    return frame;
}

Duration ChannelLink::now()
{
    return std::chrono::duration_cast<Duration>(std::chrono::steady_clock::now().time_since_epoch());
}

} // namespace pdm_protocol
