// SPDX-License-Identifier: GPL-3.0-or-later
//
// The PCAN-USB FD wire protocol, checked without a PCAN-USB FD.
//
// Everything here is byte-level: build a command and inspect what came out,
// hand-assemble a record and see what comes back. That covers the parts of a
// USB driver that are wrong silently -- a flag in the wrong bit, a length field
// counted from the wrong place, a DLC treated as a byte count -- and leaves only
// the transfers themselves needing hardware.
//
// A note on what a green run here does and does not mean. It means the codec
// does what this file says it should. It does not mean the opcodes match a real
// device: those come from the mainline Linux peak_usb driver's description of
// the protocol and have not been confirmed against hardware. If a dongle
// arrives and says nothing, suspect the constants before suspecting the
// framing.

#include "can_pcan/pucan.h"

#include "can/dlc.h"

#include <spdlog/spdlog.h>

#include <string>

namespace
{

int failures = 0;

void check(bool condition, const std::string& what)
{
    if (!condition)
    {
        SPDLOG_ERROR("FAIL: {}", what);
        ++failures;
    }
}

std::string hex(std::span<const uint8_t> bytes)
{
    std::string out;
    for (size_t i = 0; i < bytes.size(); ++i)
    {
        out += fmt::format("{}{:02X}", i == 0 ? "" : " ", bytes[i]);
    }
    return out;
}

void put_u16(std::vector<uint8_t>& buffer, uint16_t value)
{
    buffer.push_back(static_cast<uint8_t>(value & 0xFF));
    buffer.push_back(static_cast<uint8_t>(value >> 8));
}

void put_u32(std::vector<uint8_t>& buffer, uint32_t value)
{
    put_u16(buffer, static_cast<uint16_t>(value & 0xFFFF));
    put_u16(buffer, static_cast<uint16_t>(value >> 16));
}

// ============================================================================
// Device identity
// ============================================================================

void test_product_table()
{
    check(can::pcan::channel_count_for_product(0x0012) == 1, "PCAN-USB FD has one channel");
    check(can::pcan::channel_count_for_product(0x0011) == 2, "PCAN-USB Pro FD has two");
    check(can::pcan::channel_count_for_product(0x0014) == 6, "PCAN-USB X6 has six");
    check(can::pcan::channel_count_for_product(0x000c) == 0,
          "the classic PCAN-USB is not one this backend drives, and says so rather than "
          "pretending it is a one-channel FD device");
    check(can::pcan::channel_count_for_product(0x9999) == 0, "an unknown product is not claimed");
}

// ============================================================================
// Commands
// ============================================================================

void test_opcode_channel_packing()
{
    using can::pcan::Opcode;

    // Opcode in the low ten bits, channel in bits 12..15. This is the field
    // that routes a command to one controller of a six-channel device, so a
    // shift in the wrong direction means every command lands on channel 0.
    check(can::pcan::opcode_channel(0, Opcode::NormalMode) == 0x0002,
          "channel 0 normal-mode is 0x0002");
    check(can::pcan::opcode_channel(1, Opcode::NormalMode) == 0x1002,
          "channel 1 normal-mode is 0x1002");
    check(can::pcan::opcode_channel(5, Opcode::ResetMode) == 0x5001,
          "channel 5 reset-mode is 0x5001");
    check(can::pcan::opcode_channel(0, Opcode::EndOfCollection) == 0x03FF,
          "end-of-collection is 0x03FF and does not overflow into the channel field");
}

void test_command_framing()
{
    using can::pcan::Opcode;

    std::vector<uint8_t> buffer;
    can::pcan::append_command(buffer, 1, Opcode::NormalMode);
    check(buffer.size() == can::pcan::kCommandSize, "a command is eight bytes");
    check(buffer[0] == 0x02 && buffer[1] == 0x10,
          fmt::format("little-endian opcode-and-channel: got {}", hex(buffer)));

    // Several commands pack into one buffer, then an end marker, then padding.
    std::vector<uint8_t> batch;
    can::pcan::append_command(batch, 0, Opcode::ResetMode);
    can::pcan::append_command(batch, 0, Opcode::NormalMode);
    check(batch.size() == 16, "two commands are sixteen bytes");

    can::pcan::finish_command_buffer(batch);
    // Eight 0xFF bytes and then nothing. The buffer is NOT padded out to the
    // full 512: the reference driver sends only the commands and their
    // terminator, and padding put four hundred zero bytes on the wire for the
    // device to read as no-op commands.
    check(batch.size() == 24, fmt::format("two commands plus an eight-byte terminator, got {}",
                                          batch.size()));
    check(std::all_of(batch.begin() + 16, batch.end(), [](uint8_t b) { return b == 0xFF; }),
          fmt::format("terminated with eight 0xFF bytes: {}",
                      hex(std::span(batch).subspan(16))));

    // A buffer with no room left for a terminator goes as it is rather than
    // overflowing the size the device reads.
    std::vector<uint8_t> full;
    while (full.size() + 8 <= can::pcan::kCommandBufferSize)
    {
        can::pcan::append_command(full, 0, Opcode::Nop);
    }
    const size_t before = full.size();
    can::pcan::finish_command_buffer(full);
    check(full.size() == before && full.size() <= can::pcan::kCommandBufferSize,
          "a full buffer is not grown past what the device reads");
}

// The error generator. Layouts are PEAK's own field table for these opcodes;
// none has been sent to a device yet, so these pin what we send, not that the
// device agrees.
void test_error_injection_commands()
{
    using can::ErrorInjection;
    using can::pcan::build_error_injection_groups;

    auto off = build_error_injection_groups(1, ErrorInjection::off());
    check(off.has_value() && off->size() == 1, "turning it off is one command");
    if (off.has_value() && off->size() == 1)
    {
        check(hex((*off)[0]) == "0F 10 00 00 00 00 00 00",
              fmt::format("off is opcode 0x00F on channel 1: {}", hex((*off)[0])));
    }

    auto single = build_error_injection_groups(0, ErrorInjection::next_frame(0x2AB));
    check(single.has_value() && single->size() == 1, "destroying the next frame is one command");
    if (single.has_value() && single->size() == 1)
    {
        check(hex((*single)[0]) == "11 00 AB 02 00 00 00 00",
              fmt::format("single shot is 0x011 with the bit position in bytes 2..3: {}",
                          hex((*single)[0])));
    }

    auto targeted = build_error_injection_groups(
        1, ErrorInjection::targeted(0x18DAF110, 0x155, 3, 0x1234, 7));
    check(targeted.has_value() && targeted->size() == 2,
          "a targeted injection is two groups, so part 1 lands before part 2");
    if (targeted.has_value() && targeted->size() == 2)
    {
        check(hex((*targeted)[0]) == "0D 10 55 01 10 F1 DA 18",
              fmt::format("part 1: bit position, then the 29-bit identifier: {}",
                          hex((*targeted)[0])));
        check(hex((*targeted)[1]) == "0E 10 07 00 03 00 34 12",
              fmt::format("part 2: repeat, then destroyed, then passed: {}",
                          hex((*targeted)[1])));
        for (const auto& group : *targeted)
        {
            check(can::pcan::check_command_group(group).has_value(),
                  "each part is a valid group on its own");
        }
    }

    // Refused rather than masked: a masked bit position or identifier is a
    // different, plausible request that the adapter would carry out.
    check(!build_error_injection_groups(0, ErrorInjection::next_frame(0x400)).has_value(),
          "a bit position past ten bits is refused");
    check(!build_error_injection_groups(0, ErrorInjection::targeted(0x20000000, 0, 1))
               .has_value(),
          "an identifier past 29 bits is refused");
    check(!build_error_injection_groups(0, ErrorInjection::targeted(0x123, 0, 0)).has_value(),
          "a cycle that destroys nothing is refused");
}

// Controller options map onto the uCAN option bits PEAK's driver names, and
// are set in the last start group, before the mode leaves reset.
void test_controller_options()
{
    using can::ControllerOptions;
    using can::pcan::option_masks;

    check(option_masks({}).ucan == 0 && option_masks({}).usb == 0,
          "the default options set no bits");
    check(option_masks({ .selfAcknowledge = true }).ucan == can::pcan::kOptionSelfAck,
          "self-acknowledge is uCAN 0x0040");
    check(option_masks({ .classicFramesOnly = true }).ucan
              == can::pcan::kOptionForceClassicFormat,
          "classic frames only is uCAN 0x0010");
    check(option_masks({ .ignoreBitrateSwitchFrames = true }).ucan == can::pcan::kOptionIgnoreBrs,
          "ignoring BRS frames is uCAN 0x0080");
    check(option_masks({ .timestampAtStartOfFrame = true }).ucan
              == can::pcan::kOptionTimestampAtSof,
          "start-of-frame timestamps are uCAN 0x0020");
    check(option_masks({ .lowLatencyReceive = true }).usb == can::pcan::kOptionFastForward
              && option_masks({ .lowLatencyReceive = true }).ucan == 0,
          "low latency is the USB mask's fast-forward bit, 0x2000");

    // Every bit an option can set is one a start clears, or an option turned
    // off would stay on in the adapter.
    const ControllerOptions all { true, true, true, true, true };
    check((option_masks(all).ucan & ~can::pcan::kManagedOptionMasks.ucan) == 0
              && (option_masks(all).usb & ~can::pcan::kManagedOptionMasks.usb) == 0,
          "every option bit is one a start resets");

    const auto plain = can::pcan::build_start_groups(0, false);
    const auto chosen = can::pcan::build_start_groups(
        0, false, ControllerOptions { .selfAcknowledge = true, .lowLatencyReceive = true });
    check(plain[1] == chosen[1], "options leave the filter group alone");
    check(chosen[2].size() == plain[2].size() + can::pcan::kCommandSize,
          "requested options are one more command in the last group");
    if (chosen[2].size() >= 16)
    {
        const std::span<const uint8_t> last(chosen[2]);
        check(hex(last.subspan(last.size() - 16, 8)) == "0B 00 40 00 00 00 00 20",
              fmt::format("set just before the mode: {}", hex(chosen[2])));
        check(last[last.size() - 8] == 0x02, "and the mode is still last");
    }
}

void test_command_groups()
{
    using can::pcan::check_command_group;

    // Every group starting a channel sends must fit ONE transfer: a group cut
    // across two (the 64-row filter with the options and mode behind it) left
    // a Pro FD in reset, silent and unacknowledged.
    for (const bool listenOnly : { false, true })
    {
        const auto groups = can::pcan::build_start_groups(1, listenOnly);
        check(groups.size() == 3, "starting a channel is three groups");
        for (const auto& group : groups)
        {
            check(check_command_group(group).has_value(),
                  fmt::format("a start group of {} bytes is one valid group", group.size()));
        }
        // Back to known defaults first and alone: the generator off, every
        // option this backend manages cleared, both error counters zeroed.
        check(hex(groups[0]) == "0F 10 00 00 00 00 00 00 0C 10 F0 00 00 00 00 20 "
                                "0A 10 00 C0 00 00 00 00",
              fmt::format("a start turns off the generator and resets the managed options "
                          "and error counters a dead session may have left set: {}",
                          hex(groups[0])));
        check(groups[1].size() == can::pcan::kCommandBufferSize,
              "the pass-all filter fills a command buffer exactly");

        // Calibration is ENABLED in the USB mask, bytes 6..7: with it off a
        // Pro FD stamps every record 0. And nothing later clears it again.
        bool enablesCalibration = false;
        bool clearsCalibration = false;
        for (size_t at = 0; at + 8 <= groups[2].size(); at += 8)
        {
            const auto* c = &groups[2][at];
            const bool calibrationBit = (c[7] & 0x80) != 0;
            if (c[0] == 0x0B && c[4] == 0 && c[5] == 0 && c[6] == 0x00 && c[7] == 0x80)
            {
                enablesCalibration = true;
            }
            if (c[0] == 0x0C && calibrationBit)
            {
                clearsCalibration = true;
            }
        }
        check(enablesCalibration && !clearsCalibration,
              fmt::format("calibration is enabled with 0x8000 in bytes 6..7: {}", hex(groups[2])));

        // The mode command is last, so the controller leaves reset only after
        // everything else has been taken.
        const auto& start = groups.back();
        const uint16_t last = static_cast<uint16_t>(start[start.size() - 8]
                                                    | (start[start.size() - 7] << 8));
        const auto expected = can::pcan::opcode_channel(
            1, listenOnly ? can::pcan::Opcode::ListenOnlyMode : can::pcan::Opcode::NormalMode);
        check(last == expected, "the start groups end with the mode that leaves reset");
    }

    // Everything at once is exactly what the device does not take.
    std::vector<uint8_t> merged;
    for (const auto& group : can::pcan::build_start_groups(0, false))
    {
        merged.insert(merged.end(), group.begin(), group.end());
    }
    check(!check_command_group(merged).has_value(), "a group over one buffer is refused");

    std::vector<uint8_t> partial(can::pcan::kCommandSize + 3, 0);
    check(!check_command_group(partial).has_value(), "a part-command group is refused");
    check(!check_command_group({}).has_value(), "an empty group is refused");
    std::vector<uint8_t> full(can::pcan::kCommandBufferSize, 0);
    check(check_command_group(full).has_value(), "a full buffer is one group");
}

void test_timing_slow_encoding()
{
    // EVERY segment is counted from zero, not just the prescaler. This was
    // wrong for sjw, tseg1 and tseg2, and the consequence was not a slightly
    // off bit rate -- it was a channel that transmitted nothing, received
    // nothing and reported no error, because a controller 4.8% off cannot hold
    // sync with anything on the bus. Confirmed against the mainline peak_usb
    // driver, which encodes sjw-1, phase_seg2-1, prop_seg+phase_seg1-1 and
    // brp-1, and then against a real PCAN-USB Pro FD.
    auto timing = can::solve_bit_timing(500000, 875, can::pcan::nominal_bit_timing_limits());
    check(timing.has_value(), "500 kbit/s solves for the PCAN FD controller");
    if (!timing.has_value())
    {
        return;
    }

    std::vector<uint8_t> buffer;
    can::pcan::append_timing_slow(buffer, 1, *timing, 96, false);
    check(buffer.size() == 8, "a timing command is eight bytes");

    check(buffer[0] == 0x04 && buffer[1] == 0x10, "addressed to channel 1, opcode TimingSlow");
    check(buffer[2] == 96, "the error warning limit is carried verbatim");
    check((buffer[3] & 0x7F) == ((timing->sjw - 1) & 0x7F),
          fmt::format("the jump width goes out one less than it is: sjw {} -> {}", timing->sjw,
                      buffer[3] & 0x7F));
    check((buffer[3] & 0x80) == 0, "and triple sampling is off");
    check(buffer[4] == ((timing->tseg2 - 1) & 0x7F),
          fmt::format("tseg2 one less: {} -> {}", timing->tseg2, buffer[4]));
    check(buffer[5] == ((timing->tseg1 - 1) & 0xFF),
          fmt::format("tseg1 one less: {} -> {}", timing->tseg1, buffer[5]));

    const uint16_t encodedBrp = static_cast<uint16_t>(buffer[6] | (buffer[7] << 8));
    check(encodedBrp == timing->brp - 1,
          fmt::format("the prescaler is encoded one less than it is: brp {} -> {}", timing->brp,
                      encodedBrp));

    std::vector<uint8_t> sampled;
    can::pcan::append_timing_slow(sampled, 0, *timing, 96, true);
    check((sampled[3] & 0x80) != 0, "triple sampling sets the top bit of the jump-width byte");

    // The exact case that failed on hardware: 1 Mbit/s at 80 MHz solves to
    // brp 2, tseg1 29, tseg2 10. Encoded without the decrement the controller
    // reads 30 and 11 and runs at 952 kbit/s. These are the bytes a working
    // adapter accepts.
    auto mbit = can::solve_bit_timing(1000000, 0, can::pcan::nominal_bit_timing_limits());
    check(mbit.has_value(), "1 Mbit/s solves");
    if (mbit.has_value())
    {
        std::vector<uint8_t> fast;
        can::pcan::append_timing_slow(fast, 0, *mbit, 96, false);
        const unsigned tq = 1u + (fast[5] + 1u) + (fast[4] + 1u);
        const unsigned brp = static_cast<unsigned>(fast[6] | (fast[7] << 8)) + 1u;
        const unsigned rate = 80000000u / (brp * tq);
        check(rate == 1000000,
              fmt::format("the encoded bytes decode back to 1 Mbit/s, not {}", rate));
    }
}

// The field widths are the device's, and they were all too narrow. tseg1 in
// particular was masked to six bits where the device has eight, so any bit
// rate whose solver output exceeded 63 quanta was truncated into a completely
// different rate -- silently, and only at the slower bus speeds.
void test_timing_field_widths()
{
    can::BitTiming wide;
    wide.brp = 1;
    wide.tseg1 = 200; // needs eight bits once decremented
    wide.tseg2 = 100; // needs seven
    wide.sjw = 100;

    std::vector<uint8_t> buffer;
    can::pcan::append_timing_slow(buffer, 0, wide, 96, false);
    check(buffer[3] == 99, fmt::format("a jump width of 100 survives seven bits, got {}",
                                       buffer[3]));
    check(buffer[4] == 99, fmt::format("a tseg2 of 100 survives seven bits, got {}", buffer[4]));
    check(buffer[5] == 199, fmt::format("a tseg1 of 200 survives eight bits, got {}", buffer[5]));
}

void test_timing_fast_encoding()
{
    auto timing = can::solve_bit_timing(2000000, 0, can::pcan::data_bit_timing_limits());
    check(timing.has_value(), "2 Mbit/s solves for the FD data phase");
    if (!timing.has_value())
    {
        return;
    }

    std::vector<uint8_t> buffer;
    can::pcan::append_timing_fast(buffer, 0, *timing);
    check(buffer.size() == 8, "a fast timing command is eight bytes");
    check(buffer[0] == 0x05 && buffer[1] == 0x00, "opcode TimingFast on channel 0");
    check(buffer[2] == 0, "the byte the nominal phase uses for the warning limit is unused");

    // Counted from zero here too, and to the data phase's own widths: four
    // bits for the jump width and tseg2, five for tseg1.
    check((buffer[3] & 0x0F) == ((timing->sjw - 1) & 0x0F),
          fmt::format("the jump width goes out one less: {} -> {}", timing->sjw, buffer[3]));
    check(buffer[4] == ((timing->tseg2 - 1) & 0x0F),
          fmt::format("tseg2 one less: {} -> {}", timing->tseg2, buffer[4]));
    check(buffer[5] == ((timing->tseg1 - 1) & 0x1F),
          fmt::format("tseg1 one less: {} -> {}", timing->tseg1, buffer[5]));

    const uint16_t encodedBrp = static_cast<uint16_t>(buffer[6] | (buffer[7] << 8));
    check(encodedBrp == timing->brp - 1, "and so is the prescaler");
}

void test_option_and_filter_commands()
{
    std::vector<uint8_t> buffer;
    can::pcan::append_options(buffer, 0, false, 0, can::pcan::kOptionCalibrationMessages);
    check(buffer.size() == 8, "an option command is eight bytes");
    check(buffer[0] == 0x0C && buffer[1] == 0x00, "clearing options uses ClearDisableOption");
    check(buffer[6] == 0x00 && buffer[7] == 0x80,
          fmt::format("with the calibration bit in the USB mask: {}", hex(buffer)));

    // Both enables, then transmit before receive. Distinct values, so a swap
    // shows: swapped, a start would still zero both and hide it.
    std::vector<uint8_t> counters;
    can::pcan::append_write_error_counters(counters, 1, 0x12, 0x34);
    check(hex(counters) == "0A 10 00 C0 12 34 00 00",
          fmt::format("writing error counters: {}", hex(counters)));

    std::vector<uint8_t> enabling;
    can::pcan::append_options(enabling, 1, true, 0, can::pcan::kOptionCalibrationMessages);
    check(enabling[0] == 0x0B && enabling[1] == 0x10, "enabling uses SetEnableOption on channel 1");

    // The acceptance filter is addressed a ROW at a time: 64 rows of 32
    // identifiers. One command with an all-ones mask passes 0x000..0x01F and
    // drops the other 2016 -- which presents as a bus that carries only the
    // handful of low identifiers and looks, for any real traffic, completely
    // dead.
    std::vector<uint8_t> filter;
    can::pcan::append_std_filter_pass_all(filter, 0);
    check(filter.size() == 8u * can::pcan::kStdFilterRowCount,
          fmt::format("passing everything is {} commands, got {} bytes",
                      can::pcan::kStdFilterRowCount, filter.size()));

    for (uint16_t row = 0; row < can::pcan::kStdFilterRowCount; ++row)
    {
        const size_t at = row * 8u;
        const uint16_t idx = static_cast<uint16_t>(filter[at + 2] | (filter[at + 3] << 8));
        const bool allOnes = filter[at + 4] == 0xFF && filter[at + 5] == 0xFF
            && filter[at + 6] == 0xFF && filter[at + 7] == 0xFF;
        if (idx != row || !allOnes)
        {
            check(false, fmt::format("row {} is addressed as {} with mask {}", row, idx,
                                     allOnes ? "all ones" : "something else"));
            break;
        }
    }
    check(true, "every acceptance row is addressed with an all-ones mask");
}

// ============================================================================
// Firmware info
// ============================================================================

void test_firmware_info_decoding()
{
    std::vector<uint8_t> bytes;
    put_u16(bytes, 36);   // size
    put_u16(bytes, 2);    // extended record
    bytes.push_back(9);   // hardware type
    bytes.push_back(1);   // bootloader major
    bytes.push_back(2);
    bytes.push_back(3);
    bytes.push_back(4);   // hardware version
    bytes.push_back(3);   // firmware major
    bytes.push_back(2);
    bytes.push_back(1);
    put_u32(bytes, 0xAABBCCDD); // device id 0
    put_u32(bytes, 0x11223344); // device id 1
    put_u32(bytes, 123456);     // serial
    put_u32(bytes, 0);          // flags
    bytes.push_back(0x01);      // cmd out
    bytes.push_back(0x81);      // cmd in
    bytes.push_back(0x02);      // data out 0
    bytes.push_back(0x03);      // data out 1
    bytes.push_back(0x82);      // data in
    bytes.push_back(0);
    bytes.push_back(0);
    bytes.push_back(0);

    auto info = can::pcan::decode_firmware_info(bytes);
    check(info.has_value(), "the firmware info record decodes");
    if (!info.has_value())
    {
        SPDLOG_ERROR("  {}", can::to_string(info.error()));
        return;
    }

    check(info->serialNumber == 123456, "the serial number is read");
    check(info->firmwareVersionString() == "3.2.1", "so is the firmware version");
    check(info->hasEndpoints, "an extended record carries endpoint numbers");
    check(info->dataOutEndpoint[0] == 0x02 && info->dataOutEndpoint[1] == 0x03,
          "including one data-out endpoint per channel, which is how a two-channel dongle "
          "keeps its transmit queues apart");
    check(info->dataInEndpoint == 0x82, "and a shared data-in endpoint");

    // A base record has no endpoints, and the defaults have to stand.
    std::vector<uint8_t> base(bytes.begin(), bytes.begin() + 36);
    base[2] = 1;
    base[3] = 0;
    auto baseInfo = can::pcan::decode_firmware_info(base);
    check(baseInfo.has_value() && !baseInfo->hasEndpoints,
          "a base record reports no endpoints of its own");
    check(baseInfo.has_value()
              && baseInfo->dataInEndpoint == can::pcan::kDefaultDataInEndpoint,
          "so the family defaults stand");

    // A short transfer is a protocol error, not something to read past.
    auto truncated = can::pcan::decode_firmware_info(std::span(bytes).subspan(0, 20));
    check(!truncated.has_value(), "a short firmware info record is rejected");
    check(!truncated.has_value() && truncated.error().kind == can::Error::Kind::Protocol,
          "as a protocol error");
}

// ============================================================================
// Received records
// ============================================================================

// Builds a CanRx record the way the device would.
std::vector<uint8_t> make_rx_record(uint8_t channel, uint32_t id, std::vector<uint8_t> payload,
                                    uint16_t flags, uint64_t timestamp, bool fd)
{
    const uint8_t dlc = can::length_to_dlc(static_cast<uint8_t>(payload.size()), fd);
    const uint8_t onWire = can::dlc_to_length(dlc, fd);
    payload.resize(onWire, 0);

    std::vector<uint8_t> record;
    const size_t padded = (onWire + 3) & ~size_t { 3 };
    put_u16(record, static_cast<uint16_t>(28 + padded));
    put_u16(record, static_cast<uint16_t>(can::pcan::RecordType::CanRx));
    put_u32(record, static_cast<uint32_t>(timestamp & 0xFFFFFFFF));
    put_u32(record, static_cast<uint32_t>(timestamp >> 32));
    put_u32(record, 0); // tag low
    put_u32(record, 0); // tag high
    record.push_back(static_cast<uint8_t>((channel & 0x0F) | (dlc << 4)));
    record.push_back(0); // client
    put_u16(record, flags);
    put_u32(record, id);
    for (size_t i = 0; i < padded; ++i)
    {
        record.push_back(i < payload.size() ? payload[i] : 0);
    }
    return record;
}

void test_rx_decoding()
{
    // A plain 11-bit data frame.
    auto record = make_rx_record(0, 0x123, { 0xDE, 0xAD, 0xBE, 0xEF }, 0, 0x0000000012345678ull,
                                 false);
    auto decoded = can::pcan::decode_records(record);
    check(!decoded.error.has_value(), "a well-formed record decodes without error");
    check(decoded.records.size() == 1, "and yields one record");
    if (decoded.records.size() != 1)
    {
        return;
    }

    const auto& r = decoded.records[0];
    check(r.type == can::pcan::RecordType::CanRx, "typed as a received frame");
    check(r.channel == 0, "on channel 0");
    check(r.frame.id == 0x123, "with the right identifier");
    check(!r.frame.isExtended, "as a standard frame");
    check(r.frame.len == 4, "and four bytes");
    check(r.frame.data[0] == 0xDE && r.frame.data[3] == 0xEF, "of the right payload");
    check(r.timestampUs == 0x12345678ull, "the device timestamp is reassembled from both halves");
    check(r.frame.timestampUs == r.timestampUs, "and reaches the frame");

    // A 29-bit frame on channel 1. The identifier must not be masked to 11
    // bits, and the channel must come from the record rather than be assumed.
    auto extended = make_rx_record(1, 0x1ABCDEF, { 0x01 }, can::pcan::kFlagExtendedId, 0, false);
    auto extendedDecoded = can::pcan::decode_records(extended);
    check(extendedDecoded.records.size() == 1, "an extended frame decodes");
    if (!extendedDecoded.records.empty())
    {
        check(extendedDecoded.records[0].frame.isExtended, "flagged extended");
        check(extendedDecoded.records[0].frame.id == 0x1ABCDEF,
              "with all 29 bits of the identifier");
        check(extendedDecoded.records[0].channel == 1, "on channel 1");
    }

    // An FD frame with bit-rate switching and a length only FD can express.
    auto fd = make_rx_record(
        0, 0x7FF, std::vector<uint8_t>(48, 0xA5),
        can::pcan::kFlagExtendedDataLength | can::pcan::kFlagBitrateSwitch, 0, true);
    auto fdDecoded = can::pcan::decode_records(fd);
    check(fdDecoded.records.size() == 1, "an FD frame decodes");
    if (!fdDecoded.records.empty())
    {
        const auto& f = fdDecoded.records[0].frame;
        check(f.isFD, "flagged as FD");
        check(f.isBRS, "with the bit-rate switch");
        check(f.len == 48, "and 48 bytes, which only the FD length table can express");
        check(f.data[47] == 0xA5, "all of which arrive");
    }

    // A remote frame has a length but no payload.
    auto rtr = make_rx_record(0, 0x100, {}, can::pcan::kFlagRtr, 0, false);
    auto rtrDecoded = can::pcan::decode_records(rtr);
    check(rtrDecoded.records.size() == 1, "a remote frame decodes");
    if (!rtrDecoded.records.empty())
    {
        check(rtrDecoded.records[0].frame.isRTR, "flagged RTR");
    }
}

void test_multiple_records_in_one_transfer()
{
    // A bulk transfer holds however many records fit, which is the normal case
    // on a busy bus -- decoding only the first would drop most of the traffic.
    std::vector<uint8_t> buffer;
    for (uint32_t i = 0; i < 5; ++i)
    {
        auto record = make_rx_record(static_cast<uint8_t>(i % 2), 0x200 + i,
                                     { static_cast<uint8_t>(i) }, 0, i * 1000, false);
        buffer.insert(buffer.end(), record.begin(), record.end());
    }

    auto decoded = can::pcan::decode_records(buffer);
    check(!decoded.error.has_value(), "a multi-record transfer decodes cleanly");
    check(decoded.records.size() == 5, "with every record found");
    for (size_t i = 0; i < decoded.records.size(); ++i)
    {
        check(decoded.records[i].frame.id == 0x200 + i,
              fmt::format("record {} has the right identifier", i));
        check(decoded.records[i].channel == (i % 2),
              fmt::format("record {} is routed to the right channel", i));
    }

    // Trailing zero padding is how the device fills out a transfer, and it
    // ends the walk rather than producing a phantom record.
    buffer.resize(buffer.size() + 16, 0);
    auto padded = can::pcan::decode_records(buffer);
    check(!padded.error.has_value() && padded.records.size() == 5,
          "trailing zero padding ends the walk without an error");
}

void test_malformed_records_stop_the_walk()
{
    // Once the length field is wrong there is no way to find the next record,
    // so the walk has to stop rather than resynchronise on a guess. Everything
    // decoded before the bad record is still good and still returned.
    auto good = make_rx_record(0, 0x111, { 0x01 }, 0, 0, false);
    std::vector<uint8_t> buffer = good;

    // A record claiming more bytes than the transfer holds.
    put_u16(buffer, 200);
    put_u16(buffer, static_cast<uint16_t>(can::pcan::RecordType::CanRx));
    buffer.resize(buffer.size() + 8, 0);

    auto decoded = can::pcan::decode_records(buffer);
    check(decoded.records.size() == 1, "the records before the bad one survive");
    check(decoded.error.has_value(), "and the truncated record is reported");
    check(decoded.error.has_value() && decoded.error->kind == can::Error::Kind::Protocol,
          "as a protocol error");

    // A length smaller than the header cannot be advanced past either.
    std::vector<uint8_t> tiny;
    put_u16(tiny, 2);
    put_u16(tiny, 1);
    auto tinyDecoded = can::pcan::decode_records(tiny);
    check(tinyDecoded.error.has_value(), "a record shorter than its own header is rejected");
    check(tinyDecoded.records.empty(), "and yields nothing");
}

void test_status_and_error_records()
{
    // Bus state. The device reports the bits cumulatively, so a bus-off
    // controller also has the passive and warning bits set; reporting the
    // mildest of those would say the bus is fine when it is not.
    auto status = [](uint8_t channel, uint8_t bits)
    {
        std::vector<uint8_t> record;
        put_u16(record, 16);
        put_u16(record, static_cast<uint16_t>(can::pcan::RecordType::Status));
        put_u32(record, 0);
        put_u32(record, 0);
        record.push_back(static_cast<uint8_t>(channel | bits));
        record.push_back(0);
        record.push_back(0);
        record.push_back(0);
        return record;
    };

    auto active = can::pcan::decode_records(status(0, 0));
    check(active.records.size() == 1 && active.records[0].state == can::BusState::ErrorActive,
          "no status bits means error-active");

    auto warning = can::pcan::decode_records(status(0, can::pcan::kStatusErrorWarning));
    check(warning.records.size() == 1 && warning.records[0].state == can::BusState::ErrorWarning,
          "the warning bit means error-warning");

    auto passive = can::pcan::decode_records(
        status(1, can::pcan::kStatusErrorWarning | can::pcan::kStatusErrorPassive));
    check(passive.records.size() == 1 && passive.records[0].state == can::BusState::ErrorPassive,
          "warning plus passive is error-passive, not warning");
    check(passive.records.size() == 1 && passive.records[0].channel == 1,
          "and the channel is read out of the same byte as the bits");

    auto off = can::pcan::decode_records(status(0, can::pcan::kStatusErrorWarning
                                                    | can::pcan::kStatusErrorPassive
                                                    | can::pcan::kStatusBusOff));
    check(off.records.size() == 1 && off.records[0].state == can::BusState::BusOff,
          "all three bits is bus-off, the most severe of them");

    // Error counters.
    std::vector<uint8_t> errorRecord;
    put_u16(errorRecord, 16);
    put_u16(errorRecord, static_cast<uint16_t>(can::pcan::RecordType::Error));
    put_u32(errorRecord, 0);
    put_u32(errorRecord, 0);
    errorRecord.push_back(0xA1); // channel 1 in the low nibble, the rest uninterpreted
    errorRecord.push_back(0x93);
    errorRecord.push_back(120); // tx errors
    errorRecord.push_back(64);  // rx errors
    auto errors = can::pcan::decode_records(errorRecord);
    check(errors.records.size() == 1, "an error record decodes");
    if (!errors.records.empty())
    {
        check(errors.records[0].txErrorCounter == 120 && errors.records[0].rxErrorCounter == 64,
              "with both counters, which is what says whether a bus is degrading");
        check(errors.records[0].channel == 1, "on the right channel");
        check(errors.records[0].errorTypeByte == 0xA1 && errors.records[0].errorCodeByte == 0x93,
              "and the type and code bytes carried raw, until they are decoded from a capture");
    }

    // Overrun: the device dropped frames. A bridge that ignored this would
    // hand out a trace with silent holes in it.
    std::vector<uint8_t> overrun;
    put_u16(overrun, 16);
    put_u16(overrun, static_cast<uint16_t>(can::pcan::RecordType::Overrun));
    put_u32(overrun, 0);
    put_u32(overrun, 0);
    overrun.push_back(0);
    overrun.push_back(0);
    overrun.push_back(0);
    overrun.push_back(0);
    auto overrunDecoded = can::pcan::decode_records(overrun);
    check(overrunDecoded.records.size() == 1 && overrunDecoded.records[0].overrun,
          "an overrun record is decoded as one");
}

// ============================================================================
// Transmitted frames
// ============================================================================

void test_tx_encoding()
{
    helpers::CanFrame frame {};
    frame.id = 0x1AB;
    frame.len = 3;
    frame.data[0] = 0x11;
    frame.data[1] = 0x22;
    frame.data[2] = 0x33;

    std::vector<uint8_t> buffer;
    auto result = can::pcan::append_tx_frame(buffer, 1, frame, false);
    check(result.has_value(), "a classic frame encodes");
    if (!result.has_value())
    {
        SPDLOG_ERROR("  {}", can::to_string(result.error()));
        return;
    }

    // 20-byte header plus a payload padded to a multiple of four.
    check(buffer.size() == 24, fmt::format("the record is 24 bytes: {}", hex(buffer)));
    const uint16_t size = static_cast<uint16_t>(buffer[0] | (buffer[1] << 8));
    check(size == 24, "and says so in its length field");
    check(buffer[2] == 0x00 && buffer[3] == 0x10, "typed as a transmit record (0x1000)");
    // A transmit record has no timestamp, so the channel/DLC byte sits eight
    // bytes earlier than in a received one: size, type, tag(8), then it.
    check((buffer[12] & 0x0F) == 1, "addressed to channel 1");
    check(((buffer[12] >> 4) & 0x0F) == 3, "with DLC 3");
    check(buffer[20] == 0x11 && buffer[22] == 0x33, "and the payload follows the header");

    const uint32_t encodedId = uint32_t{buffer[16]} | (uint32_t{buffer[17]} << 8u)
        | (uint32_t{buffer[18]} << 16u) | (uint32_t{buffer[19]} << 24u);
    check(encodedId == 0x1AB, "with the identifier little-endian at offset 16");
}

void test_tx_transfer_ends_with_an_empty_record()
{
    // The adapter reads records until one of size 0. Without it, a short frame
    // after an 8-byte one ending FF FF FF FF had it read that tail as a record
    // of size 0xFFFF and stop answering until replugged.
    helpers::CanFrame frame {};
    frame.id = 0x123;
    frame.len = 2;
    frame.data[0] = 0x03;
    frame.data[1] = 0x04;

    std::vector<uint8_t> buffer;
    check(can::pcan::append_tx_frame(buffer, 0, frame, false).has_value(), "a short frame encodes");
    check(buffer.size() == 24, fmt::format("its record is 24 bytes, got {}", buffer.size()));
    can::pcan::finish_frame_buffer(buffer);
    check(hex(std::span<const uint8_t>(buffer).subspan(24)) == "00 00 00 00",
          fmt::format("the transfer ends with a record of size 0 and type 0: {}", hex(buffer)));
}

void test_tx_flags_and_lengths()
{
    // Extended identifier.
    helpers::CanFrame extended {};
    extended.id = 0x1ABCDEF;
    extended.isExtended = true;
    extended.len = 1;
    std::vector<uint8_t> buffer;
    check(can::pcan::append_tx_frame(buffer, 0, extended, false).has_value(),
          "an extended frame encodes");
    const uint16_t flags = static_cast<uint16_t>(buffer[14] | (buffer[15] << 8));
    check((flags & can::pcan::kFlagExtendedId) != 0, "with the extended-id flag set");

    // FD with bit-rate switch.
    helpers::CanFrame fd {};
    fd.isFD = true;
    fd.isBRS = true;
    fd.id = 0x100;
    fd.len = 64;
    std::vector<uint8_t> fdBuffer;
    check(can::pcan::append_tx_frame(fdBuffer, 0, fd, true).has_value(), "a 64-byte FD frame encodes");
    check(fdBuffer.size() == 84, "as a 20-byte header plus 64 bytes");
    const uint16_t fdFlags = static_cast<uint16_t>(fdBuffer[14] | (fdBuffer[15] << 8));
    check((fdFlags & can::pcan::kFlagExtendedDataLength) != 0, "with the FD flag");
    check((fdFlags & can::pcan::kFlagBitrateSwitch) != 0, "and the bit-rate switch flag");
    check(((fdBuffer[12] >> 4) & 0x0F) == 15, "and DLC 15, which is what 64 bytes encodes as");
}

void test_tx_rejections()
{
    std::vector<uint8_t> buffer;

    // An identifier too wide for its format would go out as a different
    // message entirely.
    helpers::CanFrame tooWide {};
    tooWide.id = 0x800;
    tooWide.isExtended = false;
    auto wide = can::pcan::append_tx_frame(buffer, 0, tooWide, false);
    check(!wide.has_value(), "an 11-bit frame cannot carry a 12-bit identifier");
    check(!wide.has_value() && wide.error().kind == can::Error::Kind::InvalidArgument,
          "and the refusal is an invalid argument");

    // An FD frame on a channel opened without a data bit rate.
    helpers::CanFrame fd {};
    fd.isFD = true;
    fd.len = 8;
    auto notEnabled = can::pcan::append_tx_frame(buffer, 0, fd, false);
    check(!notEnabled.has_value(), "an FD frame on a classic channel is refused");

    // A length CAN FD cannot express. Padding it silently would put two bytes
    // of rubbish on the bus that the receiver has no way to identify.
    helpers::CanFrame odd {};
    odd.isFD = true;
    odd.len = 10;
    auto oddResult = can::pcan::append_tx_frame(buffer, 0, odd, true);
    check(!oddResult.has_value(), "a 10-byte FD payload is refused rather than padded silently");
    check(!oddResult.has_value() && oddResult.error().message.find("12") != std::string::npos,
          "and the message says what the next representable size is");

    // Classic CAN stops at eight.
    helpers::CanFrame tooLong {};
    tooLong.len = 9;
    check(!can::pcan::append_tx_frame(buffer, 0, tooLong, false).has_value(),
          "a nine-byte classic frame is refused");

    // FD has no remote frames.
    helpers::CanFrame fdRtr {};
    fdRtr.isFD = true;
    fdRtr.isRTR = true;
    check(!can::pcan::append_tx_frame(buffer, 0, fdRtr, true).has_value(),
          "CAN FD has no remote transmission request");

    check(buffer.empty(), "and nothing was written to the buffer by any of the refusals");
}

} // namespace

int main()
{
    spdlog::set_level(spdlog::level::info);
    spdlog::set_pattern("[%^%l%$] %v");

    test_product_table();
    test_opcode_channel_packing();
    test_command_framing();
    test_command_groups();
    test_error_injection_commands();
    test_controller_options();
    test_timing_slow_encoding();
    test_timing_field_widths();
    test_timing_fast_encoding();
    test_option_and_filter_commands();
    test_firmware_info_decoding();
    test_rx_decoding();
    test_multiple_records_in_one_transfer();
    test_malformed_records_stop_the_walk();
    test_status_and_error_records();
    test_tx_encoding();
    test_tx_transfer_ends_with_an_empty_record();
    test_tx_flags_and_lengths();
    test_tx_rejections();

    if (failures != 0)
    {
        SPDLOG_ERROR("{} check(s) failed", failures);
        return 1;
    }

    SPDLOG_INFO("all PCAN uCAN codec checks passed");
    return 0;
}
