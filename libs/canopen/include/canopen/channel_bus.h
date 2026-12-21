// SPDX-License-Identifier: GPL-3.0-or-later
//
// A canopen::Bus over any can::Channel: an adapter here (pcan:, socketcan:,
// motec:), a remote bus over zenoh:, or virtual: in a test. The same channel
// ids every other CAN tool takes.
//
// Synchronous and single-threaded, as the protocol code on top expects:
// poll() is a blocking receive bounded by its budget, and handlers run on the
// caller's thread.
//
// A channel that fails (unplugged, gone bus-off for good) throws
// ChannelBusError from send() or poll(). Swallowing it would turn every
// remaining exchange into a timeout that blames the device.
#ifndef CANOPEN_CHANNEL_BUS_H
#define CANOPEN_CHANNEL_BUS_H

#include "canopen/bus.h"

#include "can/channel.h"

#include <memory>
#include <stdexcept>

namespace canopen
{

class ChannelBusError : public std::runtime_error
{
public:
    using std::runtime_error::runtime_error;
};

class ChannelBus : public Bus
{
public:
    explicit ChannelBus(std::shared_ptr<can::Channel> channel);

    void send(const helpers::CanFrame& frame) override;
    void poll(Duration budget) override;
    Clock::time_point now() const override;

private:
    std::shared_ptr<can::Channel> channel_;
};

} // namespace canopen

#endif // CANOPEN_CHANNEL_BUS_H
