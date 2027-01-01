// SPDX-License-Identifier: GPL-3.0-or-later
#include "pdm_protocol/programmer.h"

#include <algorithm>
#include <array>

#include <spdlog/fmt/fmt.h>

#include "pdm_config/image.h"
#include "pdm_config/layout.h"

namespace pdm_protocol
{

namespace
{

using namespace std::chrono_literals;
namespace layout = pdm_config::layout;

// The requests that change a unit. Nowhere else, so that nowhere else can send them.
constexpr uint8_t kErase = 10;
constexpr uint8_t kWrite = 13;
constexpr std::array<uint8_t, 2> kRestartKey { 0x5A, 0x69 };
constexpr std::array<uint8_t, 2> kHaltKey { 0x45, 0x26 };

constexpr size_t kWriteBytes = 128; // the unit's buffer, and a page of its flash
static_assert(kWriteBytes == layout::kFlashPage);
constexpr Duration kEraseTimeout = 20s;
constexpr Duration kWriteTimeout = 2s;

// Programming has to leave these alone.
constexpr uint32_t kProgrammedEnd = layout::kConfig + layout::kConfigLimit;
static_assert(kProgrammedEnd <= layout::kUnlockB && kProgrammedEnd <= layout::kCurrentCal);

constexpr std::string_view kFirmware = "PDM V1.9";
constexpr uint8_t kLinkedOutputRevision = 3;

constexpr std::array<Range, 2> kBackupRanges { {
    { layout::kFactory, layout::kFactoryEnd, "factory data" },
    { layout::kConfig, layout::kFlash2End, "configuration and calibration" },
} };

std::vector<uint8_t> bytes_of(const Image& image, uint32_t from, uint32_t to)
{
    std::vector<uint8_t> out;
    for (auto it = image.lower_bound(from); it != image.end() && it->first < to; ++it)
    {
        out.push_back(it->second);
    }
    return out;
}

} // namespace

std::span<const Range> Backup::ranges()
{
    return kBackupRanges;
}

Backup Backup::read(ReadSession& session, const std::function<void(const Range&)>& progress)
{
    Backup backup;
    backup.unit_ = session.info();
    backup.image_ = session.read_ranges(kBackupRanges, progress);
    return backup;
}

UnitInfo check_unit(ReadSession& session, pdm_config::PdmType type, std::span<const uint8_t> data)
{
    const pdm_config::SplitImage split = pdm_config::split_image(data);
    if (data.size() > layout::kConfigLimit)
    {
        throw ProtocolError("the configuration is too large for a PDM");
    }
    const UnitInfo unit = session.info();
    if (unit.type != type)
    {
        throw ProtocolError(fmt::format("the configuration is for a {}, but this is a {}", pdm_config::to_string(type),
            unit.type ? pdm_config::to_string(*unit.type) : "model we do not know"));
    }
    if (!unit.firmware.starts_with(kFirmware))
    {
        throw ProtocolError(fmt::format("the configuration is for firmware 1.9x, but the PDM runs \"{}\"", unit.firmware));
    }
    if (split.image[layout::kOutput9Interlock - layout::kConfig] != 0 && unit.revision < kLinkedOutputRevision)
    {
        throw ProtocolError("this PDM is too old to link an output to output 9");
    }
    if (session.is_locked())
    {
        throw Locked("the PDM is locked with a password");
    }
    return unit;
}

void Programmer::write_block(wire::Region region, uint16_t offset, std::span<const uint8_t> data)
{
    wire::Payload request { static_cast<uint8_t>(region), 0, wire::high(offset), wire::low(offset), 0,
        static_cast<uint8_t>(data.size()) };
    if (data.size() <= wire::kInlineBytes)
    {
        std::ranges::copy(data, request.begin() + 6);
    }
    else
    {
        for (size_t at = 0; at < data.size(); at += 8)
        {
            session_.send(static_cast<uint8_t>(at / 8 % 8), data.subspan(at, std::min<size_t>(8, data.size() - at)));
        }
    }
    session_.send(kWrite, request);
    (void)session_.await(kWrite, session_.nodes_.tx, kWriteTimeout, 0);
}

void Programmer::control(uint16_t offset, std::span<const uint8_t> key)
{
    write_block(wire::Region::Control, offset, key);
}

void Programmer::erase_config()
{
    // Region, 0, offset, 0, 0, length. All of it always, and never more.
    constexpr uint16_t kLength = layout::kConfigLimit;
    constexpr wire::Payload kRequest { static_cast<uint8_t>(wire::Region::Config), 0, 0, 0, 0, 0, wire::high(kLength),
        wire::low(kLength) };
    for (int attempt = 0;; ++attempt)
    {
        try
        {
            session_.send(kErase, kRequest);
            (void)session_.await(kErase, session_.nodes_.tx, kEraseTimeout, 0);
            return;
        }
        catch (const NoAnswer&)
        {
            if (attempt == 1)
            {
                throw;
            }
            session_.drain();
        }
    }
}

void Programmer::program_block(uint16_t offset, std::span<const uint8_t> data)
{
    // Erased flash can only be written once: what has arrived wrongly cannot be
    // put right, but what has not arrived at all can be sent again.
    for (int attempt = 0; attempt < 3; ++attempt)
    {
        try
        {
            write_block(wire::Region::Config, offset, data);
        }
        catch (const Locked&)
        {
            throw;
        }
        catch (const ProtocolError&)
        {
            // The answer may be all that was lost. Reading it back tells.
            session_.drain();
        }
        const auto found = session_.read(wire::Region::Config, offset, data.size());
        if (std::ranges::equal(found, data))
        {
            return;
        }
        if (!std::ranges::all_of(found, [](uint8_t b) { return b == 0xFF; }))
        {
            throw ProtocolError(fmt::format("the PDM did not store the data at {} correctly", offset));
        }
    }
    throw ProtocolError("cannot write to the PDM");
}

void Programmer::restart()
{
    // It restarts before it answers, so silence says nothing about whether the
    // request arrived. Still being halted does.
    for (int attempt = 0; attempt < 3; ++attempt)
    {
        try
        {
            control(wire::kControlRestart, kRestartKey);
        }
        catch (const NoAnswer&)
        {
        }
        session_.wait(500ms);
        session_.connect(session_.serial_, wire::kIdleNodes, 10);
        if (session_.halt_code() != wire::kHaltedByComputer)
        {
            return;
        }
    }
}

void Programmer::program(
    pdm_config::PdmType type, std::span<const uint8_t> data, const Backup& backup, const Report& report)
{
    const auto say = [&](std::string_view text) {
        if (report)
        {
            report(text);
        }
    };
    // Whoever had to confirm this may have taken longer than a session lasts.
    session_.connect(session_.serial_, wire::kSessionNodes);
    (void)check_unit(session_, type, data);
    if (backup.unit().serial != session_.serial_)
    {
        throw ProtocolError("the backup is of another PDM");
    }

    say("Stopping the PDM: its outputs are off");
    for (int attempt = 0;; ++attempt)
    {
        try
        {
            control(wire::kControlHalt, kHaltKey);
            break;
        }
        catch (const NoAnswer&)
        {
            if (attempt == 2)
            {
                throw;
            }
            session_.drain();
        }
    }
    session_.wait(100ms);
    say("Erasing");
    erase_config();
    say(fmt::format("Writing {} bytes", data.size()));
    for (size_t at = 0; at < data.size(); at += kWriteBytes)
    {
        program_block(static_cast<uint16_t>(at), data.subspan(at, std::min(kWriteBytes, data.size() - at)));
    }
    say("Restarting");
    restart();
    if (const std::string reason = session_.halt_reason(); !reason.empty())
    {
        throw ProtocolError("the PDM did not start: " + reason);
    }

    say("Checking");
    const auto now = session_.read_memory(layout::kConfig, layout::kFlash2End - layout::kConfig);
    if (!std::ranges::equal(std::span(now).first(data.size()), data))
    {
        throw ProtocolError("the PDM runs, but not with the configuration that was written");
    }
    if (!std::ranges::equal(std::span(now).subspan(kProgrammedEnd - layout::kConfig),
            bytes_of(backup.image(), kProgrammedEnd, layout::kFlash2End)))
    {
        throw ProtocolError("the PDM's calibration or password record changed: restore it from the backup");
    }
}

} // namespace pdm_protocol
