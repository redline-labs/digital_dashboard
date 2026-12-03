// The firmware's CAN, end to end on the vendor's image. A blank unit leaves the CAN pins on the serial function they
// share; the receiver's own DCOL command (0x48, mux select) on a serial port moves them to CAN, as a user would with
// the configuration tools. Then the firmware opens its CAN port at 250 kbit/s and claims its J1939 address, and it
// must answer a J1939 request for that claim -- a frame received, taken from the controller and acted on. Slow;
// skipped without BD992_TIMG.
#include <cstdlib>
#include <string>
#include <vector>

#include "bd992/board/bd992.h"
#include "mctest/test.h"

using namespace sim;

namespace {

struct Listener final : common::CanNode {
    std::vector<common::CanFrame> frames;
    std::vector<uint64_t> at;
    bool receive(const common::CanFrame& f, const common::CanNode&, uint64_t now) override {
        frames.push_back(f);
        at.push_back(now);
        return true;
    }
};

// DCOL: STX, status, type 0x48, length 3, [0, mux select 0xFE, CAN 1], checksum (status through data), ETX
const std::vector<uint8_t> kSelectCan = {0x02, 0x00, 0x48, 0x03, 0x00, 0xFE, 0x01, 0x4A, 0x03};
constexpr uint8_t kAck = 0x06;
constexpr uint32_t kAddressClaimed = 0x18EEFFDA;  // PGN 0xEE00 to everyone, from the default address 0xDA

}  // namespace

TEST(bd992_can_opens_claims_its_address_and_answers_a_request) {
    const char* path = std::getenv("BD992_TIMG");
    if (!path || !*path) {
        mctest::skip("BD992_TIMG not set");
        return;
    }
    bd992::Board b;
    b.install_file(path);
    CHECK(b.power_on().error == zynq7000::boot::Error::None);
    auto& m = b.soc.machine;
    Listener bus;
    b.soc.can_bus[0].attach(bus);
    std::string replies;
    b.pl_uart[0]->on_transmit = [&replies](uint8_t c) { replies.push_back(static_cast<char>(c)); };
    auto at = [](double s) { return uint64_t(s * double(bd992::kCoreHz)); };

    m.run_until(at(6));
    CHECK(bus.frames.empty());  // a blank unit: the pins are a serial port's
    CHECK_EQ(b.soc.can[0]->bit_rate(), 0u);
    b.pl_uart[0]->receive(kSelectCan);
    m.run_until(at(8.4));
    CHECK(!replies.empty() && replies.front() == static_cast<char>(kAck));
    CHECK_EQ(b.soc.can[0]->bit_rate(), 250'000u);
    size_t claims = 0;
    for (const common::CanFrame& f : bus.frames) {
        claims += f.isExtended && f.id == kAddressClaimed && f.len == 8;
    }
    CHECK(claims >= 2);  // it repeats the claim while it waits for a contender

    // request PGN 0xEE00 (address claimed) from 0xFE to everyone
    common::CanFrame request{};
    request.id = 0x18EAFFFE;
    request.isExtended = true;
    request.len = 3;
    request.data[1] = 0xEE;
    const size_t before = bus.frames.size();
    const uint64_t sent = m.now();
    CHECK(b.soc.can_bus[0].send(bus, request, sent));
    m.run_until(at(8.6));
    CHECK_EQ(b.soc.can[0]->frames_received(), uint64_t{1});
    bool answered = false;
    for (size_t k = before; k < bus.frames.size(); ++k) {
        answered = answered || (bus.frames[k].id == kAddressClaimed && bus.at[k] - sent < bd992::kCoreHz / 100);
    }
    CHECK(answered);
}
