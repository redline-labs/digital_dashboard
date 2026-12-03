// The 16550 through its registers, on a host whose clock the test moves: a driver's loopback self-test, receive
// paced by the divisor, the FIFO trigger and character timeout in IIR, overrun, and the THRE interrupt's clearing.
#include <cstdint>
#include <string>
#include <vector>

#include "mctest/test.h"
#include "ns16550/ns16550.h"

using sim::peripherals::Ns16550;

namespace {

struct Host final : sim::common::BusHost {
    uint64_t t = 0;
    uint64_t now() const override {
        return t;
    }
    uint64_t hz() const override {
        return 100'000'000;
    }
    void reschedule(uint64_t) override {
    }
};

enum Reg : uint32_t { kRbr = 0x00, kIer = 0x04, kIir = 0x08, kLcr = 0x0C, kMcr = 0x10, kLsr = 0x14, kMsr = 0x18 };

struct Rig {
    Host host;
    Ns16550 uart{"uart", 100'000'000};
    std::string sent;
    Rig() {
        uart.host = &host;
        uart.on_transmit = [this](uint8_t b) { sent.push_back(static_cast<char>(b)); };
        // 115200-ish: divisor 54 at 100 MHz
        uart.write(kLcr, 1, 0x80);
        uart.write(kRbr, 1, 54);
        uart.write(kIer, 1, 0);
        uart.write(kLcr, 1, 0x03);
    }
    void run_to(uint64_t t) {
        while (uart.next_event() <= t) {
            host.t = uart.next_event();
            uart.sync(host.t);
        }
        host.t = t;
    }
};

}  // namespace

TEST(ns16550_divisor_latch_and_transmit) {
    Rig r;
    r.uart.write(kLcr, 1, 0x83);
    CHECK_EQ(r.uart.read(kRbr, 1), 54u);
    CHECK_EQ(r.uart.read(kIer, 1), 0u);  // DLM
    r.uart.write(kLcr, 1, 0x03);
    r.uart.write(kRbr, 1, 'h');
    r.uart.write(kRbr, 1, 'i');
    CHECK_EQ(r.sent, std::string("hi"));
    CHECK_EQ(r.uart.read(kLsr, 1) & 0x60u, 0x60u);  // THR and the shifter empty
}

TEST(ns16550_loopback_self_test) {
    // what a driver's probe does: FIFOs on, loopback, a byte out, the same byte back, nothing on the wire
    Rig r;
    r.uart.write(kIir, 1, 0xC7);
    r.uart.write(kMcr, 1, 0x10);
    r.uart.write(kRbr, 1, 0x5A);
    CHECK((r.uart.read(kLsr, 1) & 1) == 1);
    CHECK_EQ(r.uart.read(kRbr, 1), 0x5Au);
    CHECK(r.sent.empty());
    // the modem lines loop too: RTS -> CTS, DTR -> DSR, OUT1 -> RI, OUT2 -> DCD
    r.uart.write(kMcr, 1, 0x10 | 0x0F);
    CHECK_EQ(r.uart.read(kMsr, 1) & 0xF0u, 0xF0u);
    r.uart.write(kMcr, 1, 0x10);
    CHECK_EQ(r.uart.read(kMsr, 1) & 0xF0u, 0u);
}

TEST(ns16550_receive_is_paced_by_the_divisor) {
    Rig r;
    const uint64_t c = r.uart.char_ticks();
    CHECK_EQ(c, uint64_t(160 * 54));  // ten bits of sixteen reference clocks per count
    r.uart.receive({'a', 'b'});
    r.run_to(c - 1);
    CHECK((r.uart.read(kLsr, 1) & 1) == 0);
    r.run_to(c);
    CHECK((r.uart.read(kLsr, 1) & 1) == 1);
    CHECK_EQ(r.uart.read(kRbr, 1), uint32_t('a'));
    CHECK((r.uart.read(kLsr, 1) & 1) == 0);
    r.run_to(2 * c);
    CHECK_EQ(r.uart.read(kRbr, 1), uint32_t('b'));
}

TEST(ns16550_fifo_trigger_then_character_timeout) {
    Rig r;
    const uint64_t c = r.uart.char_ticks();
    r.uart.write(kIir, 1, 0x81);  // FIFO on, trigger at 8
    r.uart.write(kIer, 1, 0x01);
    r.uart.receive(std::vector<uint8_t>(10, 'x'));
    r.run_to(7 * c);
    CHECK_EQ(r.uart.read(kIir, 1), 0xC1u);  // seven: below the trigger, no interrupt
    r.run_to(8 * c);
    CHECK_EQ(r.uart.read(kIir, 1), 0xC4u);  // received data available
    for (int i = 0; i < 8; ++i) r.uart.read(kRbr, 1);
    r.run_to(10 * c);  // two more, below the trigger
    CHECK_EQ(r.uart.read(kIir, 1), 0xC1u);
    r.run_to(14 * c);  // four character times after the last arrived
    CHECK_EQ(r.uart.read(kIir, 1), 0xCCu);
    r.uart.read(kRbr, 1);
    r.uart.read(kRbr, 1);
    CHECK_EQ(r.uart.read(kIir, 1), 0xC1u);
}

TEST(ns16550_overrun_without_reads) {
    Rig r;
    const uint64_t c = r.uart.char_ticks();
    r.uart.write(kIir, 1, 0x01);
    r.uart.receive(std::vector<uint8_t>(20, 'y'));
    r.run_to(20 * c);
    const uint32_t lsr = r.uart.read(kLsr, 1);
    CHECK((lsr & 0x02) != 0);
    CHECK((r.uart.read(kLsr, 1) & 0x02) == 0);  // reading LSR clears it
    int n = 0;
    while (r.uart.read(kLsr, 1) & 1) {
        r.uart.read(kRbr, 1);
        ++n;
    }
    CHECK_EQ(n, 16);
}

TEST(ns16550_thre_interrupt_cleared_by_reading_iir) {
    Rig r;
    r.uart.write(kIer, 1, 0x02);
    CHECK_EQ(r.uart.read(kIir, 1), 0x02u);  // THR empty when enabled
    CHECK_EQ(r.uart.read(kIir, 1), 0x01u);  // and that read cleared it
    r.uart.write(kRbr, 1, 'z');
    CHECK_EQ(r.uart.read(kIir, 1), 0x02u);
}

TEST(ns16550_fifo_reset_clears_received_bytes) {
    Rig r;
    r.uart.write(kIir, 1, 0x01);
    r.uart.write(kMcr, 1, 0x10);
    r.uart.write(kRbr, 1, 1);
    r.uart.write(kRbr, 1, 2);
    r.uart.write(kIir, 1, 0x03);
    CHECK((r.uart.read(kLsr, 1) & 1) == 0);
}
