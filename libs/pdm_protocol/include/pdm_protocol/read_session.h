// SPDX-License-Identifier: GPL-3.0-or-later
//
// A connection to a PDM that can only look. Three requests exist here: connect,
// read, and flow control. A connect changes nothing but the unit's volatile
// communication state, and a read copies bytes out with plain loads.
//
// Changing a unit takes a Programmer (programmer.h).
#ifndef PDM_PROTOCOL_READ_SESSION_H
#define PDM_PROTOCOL_READ_SESSION_H

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pdm_config/model.h"
#include "pdm_protocol/error.h"
#include "pdm_protocol/link.h"
#include "pdm_protocol/wire.h"

namespace pdm_protocol
{

// The units on the bus, by serial number. They announce themselves once a second
// and when asked, which this does all the while. Stops early at `wanted`.
std::vector<wire::Beacon> discover(Link& link, Duration wait, std::optional<uint16_t> wanted = std::nullopt);

struct Range
{
    uint16_t from = 0; // inclusive
    uint32_t to = 0;   // exclusive
    std::string_view name;
};

// RAM, flash and the monitor ROM of the MC68HC908GZ60. Everything else is a
// register window, where reading clears status flags, or nothing.
std::span<const Range> safe_ranges();
// The same without the monitor ROM: what a dump reads unless asked for the ROM.
std::vector<Range> default_ranges();
bool is_safe(uint32_t address, uint32_t length);

// Memory by address; what was not read is absent.
using Image = std::map<uint32_t, uint8_t>;

struct UnitInfo
{
    uint16_t serial = 0;
    std::optional<pdm_config::PdmType> type; // nothing for a model we do not know
    uint8_t revision = 0;
    std::string firmware;
};

class ReadSession
{
public:
    explicit ReadSession(Link& link, Duration timeout = std::chrono::seconds(1)) : link_(link), timeout_(timeout) { }

    // `nodes` is where the unit's beacon says it listens. The usual ones are
    // tried too: it may just have left a session, or still be in one.
    void connect(uint16_t serial, wire::Nodes nodes = wire::kIdleNodes, int attempts = 3);
    // Lets the unit go back to its idle nodes, which it does within a second or two.
    void disconnect();

    // Asked again when a frame gets lost.
    std::vector<uint8_t> read(wire::Region region, uint16_t offset, size_t length);
    // From an absolute address, in large pieces. Refuses anything not in safe_ranges().
    std::vector<uint8_t> read_memory(uint16_t address, size_t length);
    Image read_ranges(std::span<const Range> ranges, const std::function<void(const Range&)>& progress = {});

    UnitInfo info();
    // Why the unit is not running its configuration, or "".
    std::string halt_reason();
    uint16_t halt_code(); // 0: it is running
    bool is_locked();
    // The configuration region up to the end of what is stored there: the image
    // and PDM Manager's copy behind it. Throws if there is no configuration.
    std::vector<uint8_t> read_config();

    uint16_t serial() const { return serial_; }
    // Every request sent, for whoever wants to show that they only looked.
    const std::vector<helpers::CanFrame>& sent() const { return sent_; }
    int retries() const { return retries_; }

private:
    friend class Programmer;

    struct Answer
    {
        wire::Response response;
        std::vector<uint8_t> data;
    };

    void send(uint8_t type, std::span<const uint8_t> payload);
    // Waits for the response to what was sent, collecting the data before it.
    Answer await(uint8_t request, uint8_t tx, Duration timeout, size_t most_data);
    std::vector<uint8_t> read_once(wire::Region region, uint16_t offset, uint16_t length, uint8_t session_seconds);
    std::vector<uint8_t> read_piece(wire::Region region, uint16_t offset, uint16_t length);
    // Drops late answers to a request that was given up.
    void drain();
    // Nothing is expected to arrive meanwhile.
    void wait(Duration period);

    Link& link_;
    Duration timeout_;
    uint16_t serial_ = 0;
    wire::Nodes nodes_ = wire::kIdleNodes;
    std::vector<helpers::CanFrame> sent_;
    int retries_ = 0;
};

} // namespace pdm_protocol

#endif // PDM_PROTOCOL_READ_SESSION_H
