// What the box's firmware may answer to a ping and to the restart command, and what it may not: scripted, so that the
// malformed and the refused are here too. The firmware itself is in test_firmware.cpp.
#include <deque>
#include <functional>
#include <string>
#include <thread>

#include "blackbox_flash_dump/firmware.h"
#include "mctest/test.h"

using namespace blackbox_flash_dump;
using namespace std::chrono_literals;
using Bytes = std::vector<uint8_t>;

namespace {

// Answers each command with the next of `replies`, and then with nothing.
class Scripted final : public byte_stream::ByteStream {
   public:
    explicit Scripted(std::deque<Bytes> replies) : replies_(std::move(replies)) {
    }
    std::vector<Bytes> sent;

    bool sendAll(std::span<const uint8_t> data) override {
        sent.emplace_back(data.begin(), data.end());
        pending_.clear();
        if (!replies_.empty()) {
            pending_ = replies_.front();
            replies_.pop_front();
        }
        return true;
    }
    ssize_t recvSome(std::span<uint8_t> out, unsigned timeout_ms) override {
        if (pending_.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(timeout_ms));
            return 0;
        }
        out[0] = pending_.front();  // one at a time, as a slow line would
        pending_.erase(pending_.begin());
        return 1;
    }
    bool isOpen() const override {
        return true;
    }
    void close() override {
    }

   private:
    std::deque<Bytes> replies_;
    Bytes pending_;
};

Bytes with_sum(Bytes bytes) {
    unsigned sum = 0;
    for (const uint8_t b : bytes) {
        sum += b;
    }
    bytes.push_back(static_cast<uint8_t>(0u - sum));
    bytes.push_back(static_cast<uint8_t>((0u - sum) >> 8));
    return bytes;
}
Bytes operator+(Bytes a, const Bytes& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

const Bytes kPingEcho{0x50, 0x01};
const Bytes kPong = with_sum({0x50, 0x01, 0x05, 19, 3, 0x22, 0x06});
const Bytes kRestartEcho{0x57, 0x01, 0xFF, 0x00, 0x00, 0xA9, 0xFE};

std::string error_of(const std::function<void()>& fn) {
    try {
        fn();
    } catch (const DumpError& e) {
        return e.what();
    }
    return {};
}
std::string ping_error(std::deque<Bytes> replies) {
    Scripted line(std::move(replies));
    return error_of([&] { (void)ping(line, 2ms, 3); });
}
std::string restart_error(const Bytes& reply) {
    Scripted line({reply});
    return error_of([&] { (void)restart_into_bootloader(line, 2ms); });
}
bool has(const std::string& text, std::string_view part) {
    return text.find(part) != std::string::npos;
}

}  // namespace

TEST(a_ping_reply_is_read_with_and_without_our_echo) {
    for (const bool echo : {false, true}) {
        const auto reply = parse_ping(echo ? kPingEcho + kPong : kPong);
        CHECK(reply.has_value());
        if (reply) {
            CHECK_EQ(reply->firmware, 19);
            CHECK(reply->hardware == uint8_t{3});
            CHECK(reply->serial == uint16_t{1570});
            CHECK(reply->stayed.empty());
            CHECK_EQ(reply->echo, echo);
        }
    }
}

TEST(the_vendor_loader_says_why_it_stayed_and_its_sum_is_not_checked) {
    const auto reply = parse_ping(Bytes{0x50, 0x01, 0x14, 1, 3, 0x22, 0x06, 0xDE, 0xAD});
    CHECK(reply.has_value() && reply->stayed == "no application in flash");
    // The application's own status excuses no bad sum.
    CHECK(!parse_ping(Bytes{0x50, 0x01, 0x05, 1, 3, 0x22, 0x06, 0xDE, 0xAD}));
}

TEST(what_is_no_ping_reply_is_not_taken_for_one) {
    CHECK(!parse_ping(Bytes{}));
    CHECK(!parse_ping(kPingEcho));
    for (size_t n = 0; n < kPong.size(); n++) {
        CHECK(!parse_ping(std::span(kPong).first(n)));
        Bytes wrong = kPong;
        wrong[n] ^= 0x40;
        CHECK(!parse_ping(wrong));
    }
}

TEST(a_ping_is_tried_again_and_then_explained) {
    Bytes bad = kPong;
    bad[3] ^= 1;
    Scripted line({bad, {}, kPong});
    CHECK_EQ(ping(line, 2ms, 3).firmware, 19);
    CHECK_EQ(line.sent.size(), size_t{3});

    CHECK(has(ping_error({}), "(nothing)"));
    CHECK(has(ping_error({kPingEcho, kPingEcho, kPingEcho}), "no 12 V"));
    CHECK(has(ping_error({bad, bad, bad}), "no valid reply"));
}

TEST(the_restart_is_acknowledged) {
    const Bytes ok = with_sum({0x57, 0x01, 0x05});
    for (const Bytes& reply : {ok, kRestartEcho + ok, ok + Bytes{0x00}}) {
        Scripted line({reply});
        CHECK(restart_into_bootloader(line, 2ms).empty());
        // Never another setting: that would be written.
        CHECK(line.sent == std::vector<Bytes>{kRestartEcho});
    }
    Scripted loader({with_sum({0x57, 0x01, 0x14})});
    CHECK_EQ(restart_into_bootloader(loader, 2ms), "no application in flash");
}

TEST(or_it_is_not) {
    CHECK(has(restart_error(with_sum({0x57, 0x01, 0x0B})), "refused the restart: bad checksum"));
    CHECK(has(restart_error(with_sum({0x57, 0x01, 0x0C})), "refused the restart: unknown setting"));
    CHECK(has(restart_error({0x57, 0x01, 0x05, 0xA4, 0xFF}), "did not acknowledge"));
    CHECK(has(restart_error(with_sum({0x50, 0x01, 0x05})), "did not acknowledge"));
    CHECK(has(restart_error(kRestartEcho), "did not acknowledge"));
    CHECK(has(restart_error({}), "(nothing)"));
}
