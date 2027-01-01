// SPDX-License-Identifier: GPL-3.0-or-later
//
// The bus a unit is on, and its time. A can::Channel through ChannelLink, or in
// a test a fake unit, or a simulated one whose time only moves while somebody
// waits -- which is why waiting is asked of the link and not of the system.
#ifndef PDM_PROTOCOL_LINK_H
#define PDM_PROTOCOL_LINK_H

#include <chrono>
#include <deque>
#include <memory>
#include <optional>

#include "can/channel.h"
#include "helpers/can_frame.h"

namespace pdm_protocol
{

using Duration = std::chrono::microseconds;

class Link
{
public:
    virtual ~Link() = default;
    virtual void send(const helpers::CanFrame& frame) = 0;
    // The next frame, or nothing if none comes within `wait`.
    virtual std::optional<helpers::CanFrame> receive(Duration wait) = 0;
    // Since some moment that stays the same.
    virtual Duration now() = 0;
};

class ChannelLink final : public Link
{
public:
    explicit ChannelLink(std::shared_ptr<can::Channel> channel) : channel_(std::move(channel)) { }
    void send(const helpers::CanFrame& frame) override;
    std::optional<helpers::CanFrame> receive(Duration wait) override;
    Duration now() override;

private:
    std::shared_ptr<can::Channel> channel_;
    std::deque<helpers::CanFrame> pending_;
};

} // namespace pdm_protocol

#endif // PDM_PROTOCOL_LINK_H
