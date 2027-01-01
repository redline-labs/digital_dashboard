// SPDX-License-Identifier: GPL-3.0-or-later
//
// A PDM from the bus side, by the real one's rules: what it checks and in which
// order, flash that an erase sets and a write can only clear, flow control it
// stops waiting for after 50 ms, sessions, and a restart that looks at the
// configuration. Time is virtual: it passes while the host waits.
#ifndef PDM_PROTOCOL_TESTS_FAKE_UNIT_H
#define PDM_PROTOCOL_TESTS_FAKE_UNIT_H

#include <algorithm>
#include <array>
#include <deque>
#include <functional>
#include <string_view>
#include <vector>

#include "crc/crc.h"
#include "pdm_config/compiler.h"
#include "pdm_config/current_cal.h"
#include "pdm_config/image.h"
#include "pdm_config/layout.h"
#include "pdm_protocol/link.h"
#include "pdm_protocol/wire.h"

namespace pdm_protocol::fake
{

using namespace std::chrono_literals;
namespace layout = pdm_config::layout;

inline helpers::CanFrame frame(uint32_t id, std::span<const uint8_t> data, bool extended = false)
{
    helpers::CanFrame f;
    f.id = id;
    f.isExtended = extended;
    f.len = static_cast<uint8_t>(data.size());
    std::ranges::copy(data, f.data.begin());
    return f;
}

class Unit : public Link
{
public:
    std::array<uint8_t, 0x10000> memory {};
    uint16_t serial = 1717;
    wire::Nodes nodes = wire::kIdleNodes;
    uint8_t unlock_flags = wire::kUnlocked;
    uint16_t reason = 0; // why it is halted
    bool beacons = true; // false: only when probed
    bool chatter = false; // unrelated traffic before every frame

    // What the bus does to a frame: change it, or return false to lose it.
    std::function<bool(helpers::CanFrame&)> to_unit;
    std::function<bool(helpers::CanFrame&)> from_unit;
    // After how much flash a cell stops taking writes; for a worn one.
    std::function<void(uint16_t address)> programmed;

    std::vector<helpers::CanFrame> heard; // everything sent to the bus
    size_t erases = 0;
    size_t bytes_programmed = 0;
    uint32_t erased_from = 0x10000;
    uint32_t erased_to = 0;

    Unit()
    {
        memory.fill(0xFF);
        put(kVersionText, "(C) somebody\nPDM V1.91U");
        memory[kVersionText + 23] = 0;
        // Serial, a model number of 0 (PDM32), a hardware revision of 3.
        for (const auto& [offset, value] : { std::pair { 1, 0 }, std::pair { 3, 3 } })
        {
            memory[static_cast<size_t>(layout::kFactory + offset)] = static_cast<uint8_t>(value);
        }
        put(layout::kConfig, pdm_config::compile(pdm_config::Configuration {}).image);
        put(layout::kUnlockB, std::array<uint8_t, 4> { 1, 2, 3, 4 });
        put(layout::kCurrentCal, pdm_config::encode_current_cal(pdm_config::unity_current_cal()));
        for (size_t a = 0x8000; a < 0xFE00; ++a)
        {
            if (a < kVersionText || a >= kVersionText + 64)
            {
                memory[a] = static_cast<uint8_t>(a * 7 + (a >> 8));
            }
        }
    }

    void put(size_t address, const auto& bytes)
    {
        std::ranges::transform(bytes, memory.begin() + static_cast<std::ptrdiff_t>(address),
            [](auto b) { return static_cast<uint8_t>(b); });
    }
    std::vector<uint8_t> copy(size_t from, size_t to) const
    {
        return { memory.begin() + static_cast<std::ptrdiff_t>(from), memory.begin() + static_cast<std::ptrdiff_t>(to) };
    }

    void send(const helpers::CanFrame& sent) override
    {
        heard.push_back(sent);
        time_ += 100us;
        helpers::CanFrame f = sent;
        if (!to_unit || to_unit(f))
        {
            on_frame(f);
        }
    }

    std::optional<helpers::CanFrame> receive(Duration wait) override
    {
        const Duration end = time_ + wait;
        for (;;)
        {
            if (!out_.empty() && out_.front().at <= end)
            {
                const Queued next = out_.front();
                out_.pop_front();
                time_ = std::max(time_, next.at);
                return next.frame;
            }
            if (next_beacon_ > end)
            {
                time_ = end;
                return std::nullopt;
            }
            time_ = std::max(time_, next_beacon_);
            next_beacon_ = time_ + 1s;
            if (beacons)
            {
                beacon();
            }
        }
    }

    Duration now() override { return time_; }

private:
    static constexpr size_t kVersionText = 0xF000;

    struct Queued
    {
        Duration at;
        helpers::CanFrame frame;
    };

    void say(helpers::CanFrame f, Duration after = 100us)
    {
        const Duration at = (out_.empty() ? time_ : std::max(time_, out_.back().at)) + after;
        if (chatter)
        {
            out_.push_back({ at, frame(0x100, std::array<uint8_t, 3> { 1, 2, 3 }) });
            out_.push_back({ at, frame(0x18FF0000, std::array<uint8_t, 1> { 9 }, true) });
        }
        if (!from_unit || from_unit(f))
        {
            out_.push_back({ at, f });
        }
    }

    void beacon()
    {
        const std::array<uint8_t, 7> data { 0x03, 0x11, wire::high(serial), wire::low(serial), nodes.rx, nodes.tx,
            counter_++ };
        say(frame(wire::discovery_identifier(data), data, true));
    }

    void respond(uint8_t request, uint8_t status, uint16_t a = 0, uint16_t b = 0, Duration after = 100us)
    {
        waiting_ = false;
        const std::array<uint8_t, 8> data { request, 0, status, 0, wire::high(a), wire::low(a), wire::high(b), wire::low(b) };
        say(frame(wire::identifier(nodes.tx, wire::kResponse), data), after);
    }

    void on_frame(const helpers::CanFrame& f)
    {
        if (f.isExtended)
        {
            if (f.id == wire::discovery_identifier(wire::kProbe) && std::ranges::equal(f.data_span(), wire::kProbe))
            {
                beacon();
            }
            return;
        }
        const uint8_t type = f.id & 15;
        if (f.id >> 4 != nodes.rx || (type != wire::kConnect && nodes == wire::kIdleNodes))
        {
            return;
        }
        const auto data = f.data_span();
        if (type < 8)
        {
            if (buffer_.size() + 8 <= 128)
            {
                buffer_.insert(buffer_.end(), data.begin(), data.end());
            }
            return;
        }
        if (type == wire::kContinue)
        {
            if (std::exchange(waiting_, false) && time_ - waiting_since_ <= 50ms)
            {
                send_block();
            }
            return;
        }
        waiting_ = false;
        std::array<uint8_t, 8> r {};
        std::ranges::copy(data, r.begin());
        const std::vector<uint8_t> written = std::exchange(buffer_, {});
        switch (type)
        {
        case wire::kConnect:
            return on_connect(r);
        case 10:
            return on_erase(r);
        case 13:
            return on_write(r, written);
        case wire::kRead:
            return on_read(r);
        default:
            return;
        }
    }

    void on_connect(const std::array<uint8_t, 8>& r)
    {
        if (r[1] != 0x11 || wire::word(r[2], r[3]) != serial
            || crc::compute<crc::kCrc16CcittFalse>(std::span(r).first(6)) != wire::word(r[6], r[7]))
        {
            return; // not for this unit: the real one says nothing
        }
        respond(wire::kConnect, 0);
        nodes = { r[4], r[5] };
    }

    // Where a region starts, or 0.
    static uint16_t base(uint8_t region)
    {
        switch (static_cast<wire::Region>(region))
        {
        case wire::Region::Memory:
            return 0;
        case wire::Region::Version:
            return kVersionText;
        case wire::Region::Factory:
            return layout::kFactory;
        case wire::Region::Control:
            return 0x0600;
        case wire::Region::Config:
            return layout::kConfig;
        case wire::Region::Unlock:
            return 0x0620;
        }
        return 0;
    }
    bool locked(uint8_t region) const
    {
        return (unlock_flags & wire::kUnlocked) == 0 && region != 3 && region != 4 && region != 12;
    }

    void on_read(const std::array<uint8_t, 8>& r)
    {
        const uint16_t length = wire::word(r[4], r[5]);
        if (locked(r[0]))
        {
            return respond(wire::kRead, 9);
        }
        if (length == 0)
        {
            return respond(wire::kRead, 7);
        }
        memory[0x0604] = wire::high(reason);
        memory[0x0605] = wire::low(reason);
        memory[0x0626] = unlock_flags;
        address_ = static_cast<uint16_t>(base(r[0]) + wire::word(r[2], r[3]));
        if (length < 3)
        {
            return respond(wire::kRead, 0, length, wire::word(memory[address_], memory[address_ + 1]));
        }
        total_ = left_ = length;
        sequence_ = 0;
        send_block();
    }

    // Eight frames, then it waits -- also when the eighth was the last.
    void send_block()
    {
        for (size_t k = 0; k < wire::kBlockFrames; ++k)
        {
            if (left_ == 0)
            {
                return respond(wire::kRead, 0, total_);
            }
            const size_t n = std::min<size_t>(8, left_);
            say(frame(wire::identifier(nodes.tx, sequence_), std::span(memory).subspan(address_, n)));
            address_ = static_cast<uint16_t>(address_ + n);
            left_ = static_cast<uint16_t>(left_ - n);
            sequence_ = (sequence_ + 1) & 7;
        }
        waiting_ = true;
        waiting_since_ = out_.empty() ? time_ : out_.back().at;
    }

    void on_erase(const std::array<uint8_t, 8>& r)
    {
        const uint32_t from = base(r[0]) + uint32_t { wire::word(r[2], r[3]) };
        const uint32_t to = from + wire::word(r[6], r[7]);
        if (locked(r[0]))
        {
            return respond(10, 9);
        }
        if (to == from)
        {
            return respond(10, 7);
        }
        // Up to the end of the flash, whatever is there: as the real one.
        if (from < 0x1E20 || to > 0x8000)
        {
            return respond(10, 5);
        }
        const uint32_t first = from / 128 * 128;
        const uint32_t last = (to + 127) / 128 * 128;
        std::fill(memory.begin() + std::max<std::ptrdiff_t>(first, 0x1E00), memory.begin() + last, uint8_t { 0xFF });
        ++erases;
        erased_from = std::min(erased_from, from);
        erased_to = std::max(erased_to, to);
        respond(10, 0, 0, 0, 900ms);
    }

    void on_write(const std::array<uint8_t, 8>& r, std::vector<uint8_t> data)
    {
        const size_t length = r[5];
        if (length == 0)
        {
            return respond(13, 7);
        }
        if (length < 3)
        {
            data = { r[6], r[7] };
            data.resize(length);
        }
        if (length != data.size())
        {
            return respond(13, 3);
        }
        if (locked(r[0]))
        {
            return respond(13, 9);
        }
        const size_t address = base(r[0]) + size_t { wire::word(r[2], r[3]) };
        if (r[0] == 6 && length == 2)
        {
            return on_control(wire::word(r[2], r[3]), wire::word(data[0], data[1]));
        }
        if (address < 0x1E20 || address > 0x8000 - length)
        {
            return respond(13, 5);
        }
        for (size_t i = 0; i < length; ++i)
        {
            memory[address + i] &= data[i];
            ++bytes_programmed;
            if (programmed)
            {
                programmed(static_cast<uint16_t>(address + i));
            }
        }
        const bool stored = std::ranges::equal(data, std::span(memory).subspan(address, length));
        respond(13, stored ? 0 : 5, stored ? 0 : 1);
    }

    void on_control(uint16_t offset, uint16_t key)
    {
        if (offset == 2 && key == 0x4526)
        {
            reason = 1;
            respond(13, 0);
        }
        else if (offset == 0 && key == 0x5A69)
        {
            // Gone before it answers.
            nodes = wire::kIdleNodes;
            out_.clear();
            const auto head = std::span<const uint8_t>(memory).subspan(layout::kConfig);
            const size_t length = pdm_config::image_length(head.first(4));
            const bool good = length != 0 && crc::compute<crc::kCrc16CcittFalse>(head.first(length)) == 0;
            reason = good ? 0 : 4;
        }
    }

    Duration time_ { 1s };
    Duration next_beacon_ { 1500ms };
    std::deque<Queued> out_;
    std::vector<uint8_t> buffer_;
    uint8_t counter_ = 0;
    bool waiting_ = false;
    Duration waiting_since_ {};
    uint16_t address_ = 0;
    uint16_t total_ = 0;
    uint16_t left_ = 0;
    uint8_t sequence_ = 0;
};

// What a call complains about, or "".
inline std::string error_of(const std::function<void()>& call)
{
    try
    {
        call();
    }
    catch (const std::exception& e)
    {
        return e.what();
    }
    return "";
}

} // namespace pdm_protocol::fake

#endif // PDM_PROTOCOL_TESTS_FAKE_UNIT_H
