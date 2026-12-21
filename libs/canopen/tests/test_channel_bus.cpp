// SPDX-License-Identifier: GPL-3.0-or-later
//
// ChannelBus on a virtual: bus, with a second channel playing the device: an
// SDO round trip through it, a poll that returns within its budget on a quiet
// bus, and a dead channel that throws rather than timing out.
#include "canopen/channel_bus.h"
#include "canopen/sdo.h"

#include "can/backend.h"
#include "can/virtual_backend.h"
#include "mctest/test.h"

#include <thread>

namespace
{

can::Registry virtual_registry()
{
    can::Registry registry;
    registry.add(can::make_virtual_backend());
    return registry;
}

} // namespace

TEST(channel_bus_carries_an_sdo_exchange)
{
    const auto registry = virtual_registry();
    auto ours = registry.open("virtual:cbus_sdo", can::OpenOptions {});
    auto device = registry.open("virtual:cbus_sdo", can::OpenOptions {});
    CHECK(ours.has_value() && device.has_value());
    if (!ours.has_value() || !device.has_value())
    {
        return;
    }

    // The device answers 0x1018:01 with 0x00000307 from its own thread.
    std::thread responder([&] {
        helpers::CanFrame in[4];
        auto count = (*device)->receive(in, can::Duration { 2000 });
        if (!count.has_value() || *count == 0 || in[0].id != 0x60A)
        {
            return;
        }
        helpers::CanFrame reply {};
        reply.id = 0x58A;
        reply.len = 8;
        reply.data = { 0x43, 0x18, 0x10, 0x01, 0x07, 0x03, 0x00, 0x00 };
        (void)(*device)->send(reply);
    });

    canopen::ChannelBus bus(*ours);
    canopen::SdoClient sdo(bus, 0x0A, canopen::Duration { 1000 });
    const auto vendor = sdo.upload_u32(0x1018, 0x01);
    responder.join();
    CHECK(vendor.has_value());
    if (vendor.has_value())
    {
        CHECK_EQ(*vendor, uint32_t { 0x307 });
    }
}

TEST(channel_bus_poll_keeps_to_its_budget_on_a_quiet_bus)
{
    const auto registry = virtual_registry();
    auto ours = registry.open("virtual:cbus_quiet", can::OpenOptions {});
    CHECK(ours.has_value());
    if (!ours.has_value())
    {
        return;
    }
    canopen::ChannelBus bus(*ours);
    const auto started = canopen::Clock::now();
    bus.poll(canopen::Duration { 30 });
    const auto spent = canopen::Clock::now() - started;
    CHECK(spent >= canopen::Duration { 25 });
    CHECK(spent < canopen::Duration { 1000 });
}

TEST(channel_bus_throws_when_the_channel_fails)
{
    const auto registry = virtual_registry();
    auto ours = registry.open("virtual:cbus_dead", can::OpenOptions {});
    CHECK(ours.has_value());
    if (!ours.has_value())
    {
        return;
    }
    (void)(*ours)->stop();
    canopen::ChannelBus bus(*ours);

    helpers::CanFrame frame {};
    frame.id = 0x60A;
    frame.len = 8;
    bool threw = false;
    try
    {
        bus.send(frame);
    }
    catch (const canopen::ChannelBusError&)
    {
        threw = true;
    }
    CHECK(threw);
}
