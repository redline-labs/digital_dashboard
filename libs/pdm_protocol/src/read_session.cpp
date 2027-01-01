// SPDX-License-Identifier: GPL-3.0-or-later
#include "pdm_protocol/read_session.h"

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

constexpr std::array<Range, 9> kSafeRanges { {
    { 0x0040, 0x0440, "RAM-1" },
    { 0x0462, 0x0500, "FLASH-2 (factory)" },
    { 0x0580, 0x0980, "RAM-2" },
    { 0x0980, 0x1B80, "FLASH-2" },
    { 0x1E20, 0x8000, "FLASH-2 (config, cal)" },
    { 0x8000, 0xFE00, "FLASH-1 (application, bootloader)" },
    { 0xFE20, 0xFF80, "monitor ROM" },
    { 0xFF80, 0xFF88, "FLASH-1 (block protection)" },
    { 0xFF89, 0x10000, "FLASH-1 (vectors)" },
} };

// A probe can be lost: to a unit that was asleep, or before a zenoh: channel has
// found its peer.
constexpr Duration kProbePeriod = 500ms;
constexpr Duration kConnectTimeout = 300ms;
constexpr int kAttempts = 4;
// Seven frames: short of where the unit waits for flow control, which it gives
// up on after 50 ms.
constexpr size_t kPiece = (wire::kBlockFrames - 1) * 8;
constexpr size_t kMemoryPiece = 0x0800;

std::string status_text(uint8_t status)
{
    switch (status)
    {
    case 2:
        return "no such region";
    case 3:
        return "wrong length";
    case 5:
        return "address not allowed";
    case 6:
        return "bad request";
    case 7:
        return "zero length";
    case 8:
        return "bad node number";
    default:
        return fmt::format("error {}", status);
    }
}

std::string halt_text(uint16_t reason)
{
    switch (reason)
    {
    case 0:
        return "";
    case wire::kHaltedByComputer:
        return "halted by a computer";
    case 2:
        return "start failure";
    case 3:
        return "its configuration is for another firmware version";
    case 4:
        return "configuration checksum error";
    case 6:
        return "not calibrated";
    default:
        return fmt::format("error {}", reason);
    }
}

std::optional<pdm_config::PdmType> model(std::span<const uint8_t> factory)
{
    using pdm_config::PdmType;
    switch (factory[1])
    {
    case 0:
        return PdmType::Pdm32;
    case 1:
        return PdmType::Pdm16;
    case 2:
        return PdmType::Pdm30;
    case 3:
        return PdmType::Pdm15;
    case 0xFF: // newer factory data: the last character of "PDM32" and so on
        if (factory[8] == 'P')
        {
            switch (factory[12])
            {
            case '2':
                return PdmType::Pdm32;
            case '6':
                return PdmType::Pdm16;
            case '0':
                return PdmType::Pdm30;
            case '5':
                return PdmType::Pdm15;
            default:
                break;
            }
        }
        return std::nullopt;
    default:
        return std::nullopt;
    }
}

} // namespace

std::vector<wire::Beacon> discover(Link& link, Duration wait, std::optional<uint16_t> wanted)
{
    helpers::CanFrame probe;
    probe.id = wire::discovery_identifier(wire::kProbe);
    probe.isExtended = true;
    probe.len = wire::kProbe.size();
    std::ranges::copy(wire::kProbe, probe.data.begin());

    std::map<uint16_t, wire::Beacon> found;
    const Duration end = link.now() + wait;
    for (Duration now = link.now(); now < end; now = link.now())
    {
        link.send(probe);
        const Duration next = std::min(now + kProbePeriod, end);
        for (; now < next; now = link.now())
        {
            const auto frame = link.receive(next - now);
            if (!frame)
            {
                break;
            }
            const auto beacon = frame->isExtended ? wire::parse_beacon(frame->id, frame->data_span()) : std::nullopt;
            if (beacon)
            {
                found[beacon->serial] = *beacon;
                if (wanted == beacon->serial)
                {
                    return { *beacon };
                }
            }
        }
    }
    std::vector<wire::Beacon> out;
    for (const auto& [serial, beacon] : found)
    {
        out.push_back(beacon);
    }
    return out;
}

std::span<const Range> safe_ranges()
{
    return kSafeRanges;
}

std::vector<Range> default_ranges()
{
    std::vector<Range> out;
    std::ranges::copy_if(kSafeRanges, std::back_inserter(out), [](const Range& r) { return r.name != "monitor ROM"; });
    return out;
}

bool is_safe(uint32_t address, uint32_t length)
{
    return std::ranges::any_of(
        kSafeRanges, [&](const Range& r) { return r.from <= address && address <= r.to && length <= r.to - address; });
}

// --- requests --------------------------------------------------------------------

void ReadSession::send(uint8_t type, std::span<const uint8_t> payload)
{
    helpers::CanFrame frame;
    frame.id = wire::identifier(nodes_.rx, type);
    frame.len = static_cast<uint8_t>(std::min<size_t>(payload.size(), 8));
    std::copy_n(payload.begin(), frame.len, frame.data.begin());
    sent_.push_back(frame);
    link_.send(frame);
}

ReadSession::Answer ReadSession::await(uint8_t request, uint8_t tx, Duration timeout, size_t most_data)
{
    Answer answer;
    size_t frames = 0;
    Duration deadline = link_.now() + timeout;
    for (;;)
    {
        const Duration left = deadline - link_.now();
        const auto frame = left > Duration::zero() ? link_.receive(left) : std::nullopt;
        if (!frame)
        {
            throw NoAnswer("the PDM does not answer");
        }
        if (frame->isExtended || frame->isError || frame->id >> 4 != tx)
        {
            continue;
        }
        const uint8_t type = frame->id & 0x0F;
        const auto data = frame->data_span();
        if (type < 8)
        {
            if (type != frames % 8)
            {
                throw NoAnswer("lost a frame from the PDM");
            }
            ++frames;
            answer.data.insert(answer.data.end(), data.begin(), data.end());
            if (answer.data.size() > most_data)
            {
                throw ProtocolError(fmt::format("the PDM sent more than the {} bytes asked for", most_data));
            }
            deadline = link_.now() + timeout;
            // After every eighth frame, also when that was the last of the data.
            // At any other time it would leave the unit waiting.
            if (frames % wire::kBlockFrames == 0)
            {
                send(wire::kContinue, std::array<uint8_t, 1> { 0 });
            }
            continue;
        }
        const auto response = type == wire::kResponse ? wire::parse_response(data) : std::nullopt;
        if (!response || response->request != request)
        {
            continue;
        }
        if (response->status == wire::kStatusLocked)
        {
            throw Locked("the PDM is locked with a password");
        }
        if (response->status != 0)
        {
            throw ProtocolError("the PDM refused: " + status_text(response->status));
        }
        answer.response = *response;
        return answer;
    }
}

void ReadSession::drain()
{
    const Duration end = link_.now() + 500ms;
    while (link_.now() < end)
    {
        // Longer than the unit waits for flow control, so it is idle again.
        const auto frame = link_.receive(60ms);
        if (!frame)
        {
            return;
        }
    }
}

void ReadSession::wait(Duration period)
{
    const Duration end = link_.now() + period;
    for (Duration now = link_.now(); now < end; now = link_.now())
    {
        (void)link_.receive(end - now);
    }
}

void ReadSession::connect(uint16_t serial, wire::Nodes nodes, int attempts)
{
    const wire::Payload request = wire::connect_request(serial, wire::kSessionNodes);
    std::vector<wire::Nodes> choices { nodes };
    for (const wire::Nodes other : { wire::kIdleNodes, wire::kSessionNodes })
    {
        if (std::ranges::find(choices, other) == choices.end())
        {
            choices.push_back(other);
        }
    }
    serial_ = serial;
    for (int attempt = 0; attempt < attempts; ++attempt)
    {
        for (const wire::Nodes choice : choices)
        {
            nodes_ = choice;
            send(wire::kConnect, request);
            try
            {
                // Still on the old node; the unit changes after that.
                (void)await(wire::kConnect, choice.tx, kConnectTimeout, 0);
            }
            catch (const NoAnswer&)
            {
                continue;
            }
            nodes_ = wire::kSessionNodes;
            return;
        }
    }
    throw NoAnswer(fmt::format("PDM {} does not answer", serial));
}

void ReadSession::disconnect()
{
    try
    {
        // The first sets the time the session has left, the second applies it.
        (void)read_once(wire::Region::Version, 0, 1, 1);
        (void)read_once(wire::Region::Version, 0, 1, 1);
    }
    catch (const NoAnswer&)
    {
        // It times out by itself, only later.
    }
}

// --- reading ---------------------------------------------------------------------

std::vector<uint8_t> ReadSession::read_once(
    wire::Region region, uint16_t offset, uint16_t length, uint8_t session_seconds)
{
    send(wire::kRead, wire::read_request(region, offset, length, session_seconds));
    Answer answer = await(wire::kRead, nodes_.tx, timeout_, length);
    if (length <= wire::kInlineBytes)
    {
        answer.data = { wire::high(answer.response.b), wire::low(answer.response.b) };
        answer.data.resize(length);
    }
    if (answer.data.size() != length)
    {
        throw NoAnswer(fmt::format("the PDM sent {} bytes of {}", answer.data.size(), length));
    }
    return std::move(answer.data);
}

std::vector<uint8_t> ReadSession::read_piece(wire::Region region, uint16_t offset, uint16_t length)
{
    for (int attempt = 1;; ++attempt)
    {
        try
        {
            return read_once(region, offset, length, 0);
        }
        catch (const NoAnswer&)
        {
            if (attempt == kAttempts)
            {
                throw;
            }
            ++retries_;
            drain();
        }
    }
}

std::vector<uint8_t> ReadSession::read(wire::Region region, uint16_t offset, size_t length)
{
    if (region == wire::Region::Memory)
    {
        return read_memory(offset, length);
    }
    std::vector<uint8_t> out;
    while (out.size() < length)
    {
        const size_t size = std::min(length - out.size(), kPiece);
        const auto piece
            = read_piece(region, static_cast<uint16_t>(offset + out.size()), static_cast<uint16_t>(size));
        out.insert(out.end(), piece.begin(), piece.end());
    }
    return out;
}

std::vector<uint8_t> ReadSession::read_memory(uint16_t address, size_t length)
{
    if (length > 0x10000 || !is_safe(address, static_cast<uint32_t>(length)))
    {
        throw ProtocolError(fmt::format("${:04X}+{} is not RAM, flash or ROM: refused", address, length));
    }
    std::vector<uint8_t> out;
    while (out.size() < length)
    {
        const size_t size = std::min(length - out.size(), kMemoryPiece);
        const auto piece = read_piece(
            wire::Region::Memory, static_cast<uint16_t>(address + out.size()), static_cast<uint16_t>(size));
        out.insert(out.end(), piece.begin(), piece.end());
    }
    return out;
}

Image ReadSession::read_ranges(std::span<const Range> ranges, const std::function<void(const Range&)>& progress)
{
    Image image;
    for (const Range& range : ranges)
    {
        if (progress)
        {
            progress(range);
        }
        uint32_t address = range.from;
        for (const uint8_t byte : read_memory(range.from, range.to - range.from))
        {
            image[address++] = byte;
        }
    }
    return image;
}

UnitInfo ReadSession::info()
{
    const auto factory = read(wire::Region::Factory, 0, 14);
    const auto text = read(wire::Region::Version, 0, 58);
    // Lines; the last is the version.
    std::string version(text.begin(), std::ranges::find(text, uint8_t { 0 }));
    version.erase(0, version.find_last_of('\n') + 1); // npos + 1 is 0
    return { .serial = serial_, .type = model(factory), .revision = factory[3], .firmware = std::move(version) };
}

uint16_t ReadSession::halt_code()
{
    const auto code = read(wire::Region::Control, wire::kControlReason, 2);
    return wire::word(code[0], code[1]);
}

std::string ReadSession::halt_reason()
{
    return halt_text(halt_code());
}

bool ReadSession::is_locked()
{
    return (read(wire::Region::Unlock, wire::kUnlockFlags, 1)[0] & wire::kUnlocked) == 0;
}

std::vector<uint8_t> ReadSession::read_config()
{
    std::vector<uint8_t> out = read(wire::Region::Config, 0, 4);
    const size_t image = pdm_config::image_length(out);
    if (image == 0)
    {
        throw ProtocolError("the PDM holds no configuration");
    }
    const auto extend = [&](size_t to) {
        const auto more = read(wire::Region::Config, static_cast<uint16_t>(out.size()), to - out.size());
        out.insert(out.end(), more.begin(), more.end());
    };
    extend(image);
    if (image + 4 <= layout::kConfigLimit)
    {
        const auto head = read(wire::Region::Config, static_cast<uint16_t>(image), 4);
        const size_t stored = pdm_config::stored_length(head);
        if (stored > 4 && image + stored <= layout::kConfigLimit)
        {
            extend(image + stored);
        }
    }
    return out;
}

} // namespace pdm_protocol
