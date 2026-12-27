// ping and the restart command against the box's own firmware, on the simulated box. Skips without --dump.
//
// The simulated chip has no ROM bootloader: the restart is followed as far as the reset.
#include <algorithm>
#include <vector>

#include "blackbox/board/blackbox.h"
#include "blackbox_flash_dump/firmware.h"
#include "mctest/test.h"

using namespace blackbox_flash_dump;
using namespace std::chrono_literals;

namespace {

const mctest::Option kDump{"dump", "the directory of a unit's flash dump (flash_C00000.bin and the others)"};

#define NEED_DUMP()                 \
    if (kDump.value().empty()) {    \
        mctest::skip("no --dump");  \
        return;                     \
    }

// The box's serial port. Waiting on it is what makes simulated time pass.
class BoxLine final : public byte_stream::ByteStream {
   public:
    explicit BoxLine(bool application) {
        sim::blackbox::load_dump(box, kDump.value());
        if (!application) {  // its marker is at C2'0000
            box.load_flash(0xC2'0000, std::vector<uint8_t>(0x1000, 0xFF));
        }
        box.power_on();
        run(1000);
    }
    sim::blackbox::Blackbox box;

    void run(unsigned ms) {
        box.m().run_until(box.m().now() + ms * (sim::blackbox::kClockHz / 1000));
    }
    bool sendAll(std::span<const uint8_t> data) override {
        box.serial_send(data);
        return true;
    }
    ssize_t recvSome(std::span<uint8_t> out, unsigned timeout_ms) override {
        run(std::min(timeout_ms, 20u));
        const std::vector<uint8_t> got = box.take_serial();
        pending_.insert(pending_.end(), got.begin(), got.end());
        const size_t n = std::min(out.size(), pending_.size());
        std::copy_n(pending_.begin(), n, out.begin());
        pending_.erase(pending_.begin(), pending_.begin() + static_cast<std::ptrdiff_t>(n));
        return static_cast<ssize_t>(n);
    }
    bool isOpen() const override {
        return true;
    }
    void close() override {
    }

   private:
    std::vector<uint8_t> pending_;
};

}  // namespace

TEST(the_application_answers_a_ping_and_restarts) {
    NEED_DUMP();
    BoxLine line(true);
    const PingReply reply = ping(line, 100ms, 3);
    CHECK_EQ(reply.status, 5);
    CHECK(reply.hardware.has_value() && reply.serial.has_value());
    CHECK(reply.stayed.empty() && !reply.echo);

    const uint64_t resets = line.box.m().reset_count();
    CHECK(restart_into_bootloader(line, 100ms).empty());
    line.run(1500);
    CHECK_EQ(line.box.m().reset_count(), resets + 1);
}

TEST(so_does_the_vendor_loader_without_an_application) {
    NEED_DUMP();
    BoxLine line(false);
    CHECK_EQ(ping(line, 100ms, 3).stayed, "no application in flash");

    const uint64_t resets = line.box.m().reset_count();
    CHECK_EQ(restart_into_bootloader(line, 100ms), "no application in flash");
    line.run(1500);
    CHECK_EQ(line.box.m().reset_count(), resets + 1);
}
