// SPDX-License-Identifier: GPL-3.0-or-later

#include "reconfigure_apply.h"

#include "canopen/lss.h"
#include "canopen/nmt.h"
#include "canopen/sdo.h"

#include <spdlog/spdlog.h>

namespace grayhill
{

using namespace exit_code;

namespace
{

// The keypad acknowledges a store at once and then writes its EEPROM a byte at a
// time, 50 ms for a typical plan. Losing power before the end loses settings, and
// the read-back cannot tell: an NMT reset does not reload what is not yet
// written. So nothing goes on, "done" least of all, until this has passed.
constexpr canopen::Duration kStoreTime { 500 };

void wait_for_store(canopen::Bus& bus)
{
    canopen::wait_until(bus, kStoreTime, [] { return false; });
}

} // namespace

int apply_plan(const Plan& plan, canopen::Bus& bus, const ApplyOptions& options)
{
    canopen::NmtMaster nmt(bus);
    canopen::SdoClient sdo(bus, plan.startNodeId);
    canopen::LssMaster lss(bus, options.singleNodeBus);

    auto trace = [](const std::string& line) { SPDLOG_INFO("    {}", line); };
    sdo.on_exchange(trace);
    lss.on_exchange(trace);

    nmt.on_emergency([](const canopen::EmcyMessage& message)
                     { SPDLOG_WARN("{}", canopen::to_string(message)); });

    // Before anything is written, prove the keypad is there and answering.
    // Doing this first means "wrong bit rate" and "wrong node ID" -- by far the
    // most common failures -- are reported as themselves rather than as a
    // failure of whatever write happened to come first.
    SPDLOG_INFO("checking that node {} answers", plan.startNodeId);
    auto identity = sdo.upload_u32(0x1018, 1);
    for (int attempt = 1; attempt < options.findAttempts && !identity.has_value()
         && identity.error().kind == canopen::SdoError::Kind::Timeout;
         ++attempt)
    {
        SPDLOG_INFO("no answer yet; asking again ({} of {})", attempt + 1, options.findAttempts);
        identity = sdo.upload_u32(0x1018, 1);
    }
    if (!identity.has_value())
    {
        SPDLOG_ERROR("no keypad found at node {} on a {} kbit/s bus: {}", plan.startNodeId,
                     plan.startBitrateKbps, canopen::to_string(identity.error()));
        SPDLOG_ERROR("the usual causes are the wrong bit rate, the wrong node ID, or a bus with "
                     "no CAN bridge terminating it");
        return kKeypadNotFound;
    }
    SPDLOG_INFO("found a device with vendor ID 0x{:04X}", *identity);

    size_t number = 0;
    for (const auto& step : plan.steps)
    {
        SPDLOG_INFO("[{}/{}] {}", ++number, plan.steps.size(), step.description);

        switch (step.kind)
        {
        case Step::Kind::NmtCommand:
            nmt.command(step.command, sdo.node_id());
            // NMT is unconfirmed. Give the device a moment to act on it before
            // the next SDO write arrives, or a keypad that is still leaving
            // operational will refuse it.
            //
            // Not after a reset: a keypad is back within that moment, and its
            // boot-up frame would be delivered here, before the wait for it.
            if (step.command != canopen::NmtCommand::ResetNode)
            {
                bus.poll(canopen::Duration { 20 });
            }
            break;

        case Step::Kind::SdoWrite:
        case Step::Kind::SdoStore:
        {
            std::vector<uint8_t> bytes(step.width);
            for (uint8_t i = 0; i < step.width; ++i)
            {
                bytes[i] = step.frames.front().data[4 + i];
            }
            auto result = sdo.download(step.index, step.sub, std::move(bytes));
            if (!result.has_value())
            {
                SPDLOG_ERROR("{}", canopen::to_string(result.error()));
                return kDeviceRefused;
            }
            if (step.kind == Step::Kind::SdoStore)
            {
                wait_for_store(bus);
            }
            break;
        }

        case Step::Kind::NmtResetAndWait:
            if (!nmt.reset_and_wait(sdo.node_id()))
            {
                SPDLOG_ERROR("node {} did not send a boot-up frame after being reset; its state "
                             "is now unknown",
                             sdo.node_id());
                return kDeviceRefused;
            }
            break;

        case Step::Kind::NmtWaitBootup:
            if (!nmt.wait_for_bootup(sdo.node_id()))
            {
                SPDLOG_ERROR("node {} did not announce itself after the LSS reset", sdo.node_id());
                SPDLOG_ERROR("the keypad has been written and reset, so it is most likely now at "
                             "node {} on a {} kbit/s bus -- check the interface is running at "
                             "that rate before assuming the worst",
                             plan.endNodeId, plan.endBitrateKbps);
                return kDeviceRefused;
            }
            break;

        case Step::Kind::Verify:
        {
            auto value = sdo.upload(step.index, step.sub);
            if (!value.has_value())
            {
                SPDLOG_ERROR("could not read 0x{:04X}:{:02X} back: {}", step.index, step.sub,
                             canopen::to_string(value.error()));
                return kDeviceRefused;
            }
            if (value->as_uint() != step.value)
            {
                SPDLOG_ERROR("0x{:04X}:{:02X} reads 0x{:X} but should be 0x{:X}", step.index,
                             step.sub, value->as_uint(), step.value);
                return kVerificationMismatch;
            }
            // The width matters as much as the value: PDM Manager compares the
            // SDO response command byte for exact equality, so an object
            // served at the wrong width fails its check whatever it holds.
            if (value->expedited && value->size() != step.width)
            {
                SPDLOG_ERROR("0x{:04X}:{:02X} came back as {} byte(s) but the EDS declares {}; a "
                             "tool that checks the SDO response command byte will reject this "
                             "keypad",
                             step.index, step.sub, value->size(), step.width);
                return kVerificationMismatch;
            }
            break;
        }

        case Step::Kind::LssEnter:
        {
            auto result = lss.enter_configuration();
            if (!result.has_value())
            {
                SPDLOG_ERROR("{}", canopen::to_string(result.error()));
                SPDLOG_ERROR("pass --single-node-bus once the keypad is the only CANopen device "
                             "on the bus");
                return kUsageError;
            }
            break;
        }

        case Step::Kind::LssNodeId:
        {
            auto result = lss.configure_node_id(step.nodeId);
            if (!result.has_value())
            {
                SPDLOG_ERROR("{}", canopen::to_string(result.error()));
                return kDeviceRefused;
            }
            break;
        }

        case Step::Kind::LssBitrate:
        {
            auto result = lss.configure_bitrate(step.bitrate);
            if (!result.has_value())
            {
                SPDLOG_ERROR("{}", canopen::to_string(result.error()));
                return kDeviceRefused;
            }
            break;
        }

        case Step::Kind::LssStore:
        {
            auto result = lss.store_configuration();
            if (!result.has_value())
            {
                SPDLOG_ERROR("{}", canopen::to_string(result.error()));
                return kDeviceRefused;
            }
            wait_for_store(bus);
            break;
        }

        case Step::Kind::LssExit:
        {
            auto result = lss.exit_configuration();
            if (!result.has_value())
            {
                SPDLOG_ERROR("{}", canopen::to_string(result.error()));
                return kDeviceRefused;
            }
            break;
        }

        case Step::Kind::Readdress:
            sdo.set_node_id(step.nodeId);
            if (step.bitrateKbps == plan.startBitrateKbps)
            {
                break;
            }
            if (options.setBitrateKbps)
            {
                options.setBitrateKbps(step.bitrateKbps);
            }
            else
            {
                SPDLOG_WARN("the keypad is now at {} kbit/s -- reconfigure the CAN interface to "
                            "match before talking to it again",
                            step.bitrateKbps);
            }
            break;
        }
    }

    return kOk;
}

} // namespace grayhill
