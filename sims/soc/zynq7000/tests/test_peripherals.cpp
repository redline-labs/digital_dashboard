// The PS peripherals the boot chain programs, through their registers on the SoC's bus with no program running:
// devcfg's PL-configuration handshake and PCAP DMA, the I2C controller's transfers to parts on its bus, the Quad-SPI
// controller's FIFOs and chip select in I/O mode, the GPIO pins and interrupts, CAN, the DMA controller's programs
// (and what makes them fault), and the SD controller with nothing in its slot.
#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

#include "mctest/test.h"
#include "zynq7000/soc.h"

using namespace sim::zynq7000;

namespace {

uint32_t rd(Zynq7010& soc, uint32_t pa) {
    uint32_t v = 0;
    CHECK(soc.machine.bus_read(pa, 4, &v));
    return v;
}

void wr(Zynq7010& soc, uint32_t pa, uint32_t v) {
    CHECK(soc.machine.bus_write(pa, 4, v));
}

// A part on an I2C bus that records what it was sent and answers reads from a counter.
struct Recorder final : sim::common::I2cTarget {
    std::vector<std::string> log;
    uint8_t next = 0x10;
    bool ack_bytes = true;
    bool start(bool read) override {
        log.push_back(read ? "R" : "W");
        return true;
    }
    bool write(uint8_t b) override {
        log.push_back(std::to_string(b));
        return ack_bytes;
    }
    uint8_t read(bool last) override {
        log.push_back(last ? "last" : "more");
        return next++;
    }
    void stop() override {
        log.push_back("P");
    }
};

// A part on the SPI bus that echoes each byte plus one, and records chip select.
struct Echo final : sim::common::SpiTarget {
    std::vector<std::string> log;
    void select(bool s) override {
        log.push_back(s ? "cs" : "/cs");
    }
    uint8_t exchange(uint8_t out) override {
        log.push_back(std::to_string(out));
        return static_cast<uint8_t>(out + 1);
    }
    void save(std::vector<uint8_t>&) const override {
    }
    void load(const uint8_t*&) override {
    }
};

constexpr uint32_t kDevcfg = map::kDevcfg, kI2c = map::kI2c1, kQspi = map::kQspi, kGpio = map::kGpio;

}  // namespace

// The FSBL's register table writes the SLCR by read-modify-write, so the bits it leaves alone keep their reset value:
// UG585's, not zero.
TEST(zynq7000_slcr_resets_to_the_documented_values) {
    SocConfig cfg;
    Zynq7010 soc(cfg);
    soc.reset();
    const uint32_t slcr = map::kSlcr;
    CHECK_EQ(rd(soc, slcr + 0x100), 0x0001A008u);  // ARM_PLL_CTRL
    CHECK_EQ(rd(soc, slcr + 0x154), 0x00003F03u);  // UART_CLK_CTRL
    CHECK_EQ(rd(soc, slcr + 0x80C), 0xFFFFFFFFu);  // MIO_MST_TRI0
    CHECK_EQ(rd(soc, slcr + 0xB40), 0x00000800u);  // DDRIOB_ADDR0: the pull-up only
    CHECK_EQ(rd(soc, slcr + 0x700), 0x00001601u);  // MIO_PIN_00
    CHECK_EQ(rd(soc, slcr + 0x708), 0x00000601u);  // MIO_PIN_02: no pull-up on pins 2-8
    CHECK_EQ(rd(soc, slcr + 0x720), 0x00000601u);  // MIO_PIN_08
    CHECK_EQ(rd(soc, slcr + 0x724), 0x00001601u);  // MIO_PIN_09
    CHECK_EQ(rd(soc, slcr + 0x7D4), 0x00001601u);  // MIO_PIN_53
    CHECK_EQ(rd(soc, slcr + 0x200), 0u);           // PSS_RST_CTRL: zero
    // a reset after writes puts them back
    wr(soc, slcr + 0x008, 0xDF0D);  // unlock
    wr(soc, slcr + 0xB40, 0);
    CHECK_EQ(rd(soc, slcr + 0xB40), 0u);
    soc.reset();
    CHECK_EQ(rd(soc, slcr + 0xB40), 0x00000800u);
}

TEST(zynq7000_devcfg_pl_clear_and_pcap_configuration) {
    SocConfig cfg;
    Zynq7010 soc(cfg);
    soc.reset();
    // PROG_B low: INIT falls; high: INIT rises (housecleaning at once)
    wr(soc, kDevcfg + 0x00C, 0xFFFFFFFF);
    wr(soc, kDevcfg + 0x000, rd(soc, kDevcfg) & ~(1u << 30));
    CHECK((rd(soc, kDevcfg + 0x014) & (1u << 4)) == 0);
    wr(soc, kDevcfg + 0x000, rd(soc, kDevcfg) | (1u << 30));
    CHECK((rd(soc, kDevcfg + 0x014) & (1u << 4)) != 0);
    CHECK((rd(soc, kDevcfg + 0x00C) & 2u) != 0);  // PCFG_INIT_PE
    // a DMA to the PCAP, the last one (source address with 01 in its low bits): DONE after the transfer's time
    wr(soc, kDevcfg + 0x00C, 0xFFFFFFFF);
    wr(soc, kDevcfg + 0x018, 0x00100001);
    wr(soc, kDevcfg + 0x01C, 0xFFFFFFFF);
    wr(soc, kDevcfg + 0x020, 1000);
    wr(soc, kDevcfg + 0x024, 0);
    CHECK((rd(soc, kDevcfg + 0x014) & (1u << 30)) == 0);  // the command queue is not empty
    CHECK((rd(soc, kDevcfg + 0x00C) & (1u << 13)) == 0);
    soc.machine.run_until(1'000'000);
    const uint32_t sts = rd(soc, kDevcfg + 0x00C);
    CHECK((sts & (1u << 13)) != 0);  // DMA_DONE
    CHECK((sts & (1u << 12)) != 0);  // D_P_DONE
    CHECK((sts & (1u << 2)) != 0);   // PCFG_DONE
    CHECK(soc.devcfg->pl_configured());
    CHECK_EQ(soc.devcfg->bitstream_bytes(), 4000u);
    // PROG_B low again unconfigures the PL
    wr(soc, kDevcfg + 0x000, rd(soc, kDevcfg) & ~(1u << 30));
    CHECK(!soc.devcfg->pl_configured());
}

TEST(zynq7000_devcfg_dma_to_an_unready_pl_configures_nothing) {
    SocConfig cfg;
    Zynq7010 soc(cfg);
    soc.reset();
    wr(soc, kDevcfg + 0x000, rd(soc, kDevcfg) & ~(1u << 30));  // INIT low: housecleaning not done
    wr(soc, kDevcfg + 0x018, 0x00100001);
    wr(soc, kDevcfg + 0x01C, 0xFFFFFFFF);
    wr(soc, kDevcfg + 0x020, 16);
    wr(soc, kDevcfg + 0x024, 0);
    soc.machine.run_until(100'000);
    CHECK((rd(soc, kDevcfg + 0x00C) & (1u << 13)) != 0);  // the DMA completes
    CHECK(!soc.devcfg->pl_configured());                   // but nothing was configured
}

TEST(zynq7000_i2c_write_then_read_with_hold) {
    SocConfig cfg;
    Zynq7010 soc(cfg);
    Recorder part;
    soc.i2c[1]->bus.attach(0x31, part);
    soc.reset();
    // master, normal address, ACK, HOLD; a register pointer, then a read of two across a repeated START
    wr(soc, kI2c + 0x00, 0x1E | 0x40);
    wr(soc, kI2c + 0x0C, 0x08);
    wr(soc, kI2c + 0x08, 0x31);
    CHECK((rd(soc, kI2c + 0x10) & 1u) != 0);  // COMP
    wr(soc, kI2c + 0x10, 0xFFFF);
    wr(soc, kI2c + 0x00, 0x1F);  // read, still held
    wr(soc, kI2c + 0x14, 2);
    wr(soc, kI2c + 0x08, 0x31);
    wr(soc, kI2c + 0x00, 0x0F);  // HOLD off: the STOP goes
    CHECK_EQ(rd(soc, kI2c + 0x0C), 0x10u);
    CHECK_EQ(rd(soc, kI2c + 0x0C), 0x11u);
    const std::vector<std::string> want = {"W", "8", "R", "more", "last", "P"};
    if (part.log != want) {
        for (const auto& e : part.log) std::fprintf(stderr, "%s ", e.c_str());
        std::fprintf(stderr, "\n");
    }
    CHECK(part.log == want);
}

TEST(zynq7000_i2c_nack_for_an_absent_part_and_a_refused_byte) {
    SocConfig cfg;
    Zynq7010 soc(cfg);
    Recorder part;
    part.ack_bytes = false;
    soc.i2c[1]->bus.attach(0x50, part);
    soc.reset();
    wr(soc, kI2c + 0x00, 0x0E);
    wr(soc, kI2c + 0x0C, 0x00);
    wr(soc, kI2c + 0x08, 0x51);  // nobody there
    CHECK((rd(soc, kI2c + 0x10) & 4u) != 0);
    CHECK((rd(soc, kI2c + 0x04) & (1u << 8)) == 0);  // the bus is free again
    wr(soc, kI2c + 0x10, 0xFFFF);
    wr(soc, kI2c + 0x0C, 0x00);
    wr(soc, kI2c + 0x08, 0x50);  // there, but refuses the byte
    CHECK((rd(soc, kI2c + 0x10) & 4u) != 0);
    CHECK(!part.log.empty() && part.log.back() == "P");
}

TEST(zynq7000_qspi_manual_cs_and_partial_words) {
    SocConfig cfg;
    Zynq7010 soc(cfg);
    Echo flash;
    soc.qspi->flash = &flash;
    soc.reset();
    // manual CS, manual start; select, queue one word and one byte, start
    wr(soc, kQspi + 0x00, 0x8000C4D1);
    wr(soc, kQspi + 0x14, 1);
    wr(soc, kQspi + 0x00, 0x8000C0D1);  // PCS low: selected
    wr(soc, kQspi + 0x1C, 0x04030201);
    wr(soc, kQspi + 0x80, 0x09);
    CHECK((rd(soc, kQspi + 0x04) & (1u << 4)) == 0);  // nothing shifted before the start
    wr(soc, kQspi + 0x00, 0x8001C0D1);
    CHECK((rd(soc, kQspi + 0x04) & (1u << 4)) != 0);
    CHECK_EQ(rd(soc, kQspi + 0x20), 0x05040302u);  // a word: bytes in order
    CHECK_EQ(rd(soc, kQspi + 0x20), 0x0A000000u);  // a byte: at the top of the word
    wr(soc, kQspi + 0x00, 0x8000C4D1);              // deselect
    const std::vector<std::string> want = {"cs", "1", "2", "3", "4", "9", "/cs"};
    CHECK(flash.log == want);
}

TEST(zynq7000_qspi_auto_start_and_auto_cs_frame_each_burst) {
    SocConfig cfg;
    Zynq7010 soc(cfg);
    Echo flash;
    soc.qspi->flash = &flash;
    soc.reset();
    wr(soc, kQspi + 0x00, 0x800000D1);  // auto CS, auto start
    wr(soc, kQspi + 0x14, 1);
    wr(soc, kQspi + 0x84, 0x0605);
    CHECK_EQ(rd(soc, kQspi + 0x20), 0x07060000u);
    const std::vector<std::string> want = {"cs", "5", "6", "/cs"};
    CHECK(flash.log == want);
}

TEST(zynq7000_qspi_without_a_flash_reads_ff) {
    SocConfig cfg;
    Zynq7010 soc(cfg);
    soc.reset();
    wr(soc, kQspi + 0x00, 0x800000D1);
    wr(soc, kQspi + 0x14, 1);
    wr(soc, kQspi + 0x1C, 0x9F);
    CHECK_EQ(rd(soc, kQspi + 0x20), 0xFFFFFFFFu);
}

TEST(zynq7000_gpio_reads_what_drives_the_pin) {
    SocConfig cfg;
    Zynq7010 soc(cfg);
    soc.gpio->set_input(9, true);   // a strap the board pulls up
    soc.gpio->set_input(40, true);  // bank 1, bit 8
    soc.reset();
    uint32_t v = 0;
    soc.machine.bus_read(kGpio + 0x060, 4, &v);
    CHECK_EQ(v, 1u << 9);
    soc.machine.bus_read(kGpio + 0x064, 4, &v);
    CHECK_EQ(v, 1u << 8);
    // pin 9 made an output and driven low: the controller wins
    soc.machine.bus_write(kGpio + 0x204, 4, 1u << 9);
    soc.machine.bus_write(kGpio + 0x208, 4, 1u << 9);
    soc.machine.bus_read(kGpio + 0x060, 4, &v);
    CHECK_EQ(v, 0u);
    // MASK_DATA_0_LSW: bit 9 set, every other bit in the low half masked
    std::vector<std::pair<unsigned, bool>> outputs;
    soc.gpio->on_output = [&](unsigned pin, bool level) { outputs.emplace_back(pin, level); };
    soc.machine.bus_write(kGpio + 0x000, 4, (0xFFFFu & ~(1u << 9)) << 16 | 0xFFFF);
    soc.machine.bus_read(kGpio + 0x040, 4, &v);
    CHECK_EQ(v, 1u << 9);
    CHECK(outputs.size() == 1 && outputs[0] == std::make_pair(9u, true));
}

TEST(zynq7000_gpio_edge_and_level_interrupts) {
    SocConfig cfg;
    Zynq7010 soc(cfg);
    soc.reset();
    uint32_t v = 0;
    // pin 3: rising edge (the reset type); pin 4: level, active low
    soc.machine.bus_write(kGpio + 0x21C, 4, ~(1u << 4));
    soc.machine.bus_write(kGpio + 0x220, 4, 1u << 3);
    soc.machine.bus_write(kGpio + 0x214, 4, 0xFFFFFFFF);  // all masked
    soc.machine.bus_write(kGpio + 0x218, 4, 0xFFFFFFFF);  // and clear
    soc.gpio->set_input(4, true);
    soc.machine.bus_write(kGpio + 0x218, 4, 0xFFFFFFFF);
    soc.gpio->set_input(3, true);
    soc.machine.bus_read(kGpio + 0x218, 4, &v);
    CHECK_EQ(v, 1u << 3);
    soc.gpio->set_input(3, false);  // a falling edge is not this pin's
    soc.machine.bus_write(kGpio + 0x218, 4, 1u << 3);
    soc.machine.bus_read(kGpio + 0x218, 4, &v);
    CHECK_EQ(v, 0u);
    soc.gpio->set_input(4, false);  // low: pending, and again after a clear while it holds
    soc.machine.bus_write(kGpio + 0x218, 4, 1u << 4);
    soc.machine.bus_read(kGpio + 0x218, 4, &v);
    CHECK_EQ(v, 1u << 4);
}

// ------------------------------------------------------------------------------------------------ CAN

namespace {

constexpr uint32_t kCan = map::kCan0;

struct Listener final : sim::common::CanNode {
    std::vector<sim::common::CanFrame> frames;
    std::vector<uint64_t> at;
    bool receive(const sim::common::CanFrame& f, const sim::common::CanNode&, uint64_t now) override {
        frames.push_back(f);
        at.push_back(now);
        return true;
    }
};

// 500 kbit/s from the 100 MHz reference: prescaler 10, 1 + 15 + 4 quanta
void can_enable(Zynq7010& soc, uint32_t msr = 0) {
    wr(soc, kCan + can::kSrr, 0);
    wr(soc, kCan + can::kBrpr, 9);
    wr(soc, kCan + can::kBtr, (3u << 4) | 14u);
    wr(soc, kCan + can::kMsr, msr);
    wr(soc, kCan + can::kSrr, can::kCen);
}

void can_queue(Zynq7010& soc, uint32_t base, const sim::common::CanFrame& f) {
    const can::Words w = can::to_words(f);
    wr(soc, kCan + base, w.id);
    wr(soc, kCan + base + 4, w.dlc);
    wr(soc, kCan + base + 8, w.data1);
    wr(soc, kCan + base + 12, w.data2);
}

sim::common::CanFrame frame(uint32_t id, bool ext, std::vector<uint8_t> bytes, bool rtr = false) {
    sim::common::CanFrame f;
    f.id = id;
    f.isExtended = ext;
    f.isRTR = rtr;
    f.len = static_cast<uint8_t>(bytes.size());
    for (size_t k = 0; k < bytes.size(); ++k) f.data[k] = bytes[k];
    return f;
}

bool same(const sim::common::CanFrame& a, const sim::common::CanFrame& b) {
    return a.id == b.id && a.isExtended == b.isExtended && a.isRTR == b.isRTR && a.len == b.len &&
           std::equal(a.data.begin(), a.data.begin() + a.len, b.data.begin());
}

can::Words can_pop(Zynq7010& soc) {
    can::Words w;
    w.id = rd(soc, kCan + can::kRxFifo);
    w.dlc = rd(soc, kCan + can::kRxFifo + 4);
    w.data1 = rd(soc, kCan + can::kRxFifo + 8);
    w.data2 = rd(soc, kCan + can::kRxFifo + 12);
    return w;
}

}  // namespace

TEST(zynq7000_can_words_carry_both_identifier_forms) {
    for (const auto& f : {frame(0x123, false, {1, 2, 3}), frame(0x7FF, false, {}, true),
                          frame(0x18FEF100, true, {9, 8, 7, 6, 5, 4, 3, 2}), frame(0x1FFFFFFF, true, {}, true)}) {
        CHECK(same(can::from_words(can::to_words(f)), f));
    }
    // the layout the registers use, not just a self-consistent one
    CHECK_EQ(can::to_words(frame(0x123, false, {})).id, 0x123u << 21);
    CHECK_EQ(can::to_words(frame(0x18FEF100, true, {})).id,
             (0x18FEF100u >> 18) << 21 | 1u << 20 | 1u << 19 | (0x18FEF100u & 0x3FFFF) << 1);
    can::Words w = can::to_words(frame(1, false, {0xAA, 0xBB, 0xCC, 0xDD, 0xEE}));
    CHECK_EQ(w.data1, 0xAABBCCDDu);
    CHECK_EQ(w.data2, 0xEE000000u);
    w.dlc = 0xF0000000u;  // a DLC of 15 carries eight bytes
    CHECK_EQ(can::from_words(w).len, 8u);
}

TEST(zynq7000_can_transmits_at_the_programmed_rate) {
    SocConfig cfg;
    Zynq7010 soc(cfg);
    Listener bus;
    soc.can_bus[0].attach(bus);
    soc.reset();
    CHECK_EQ(rd(soc, kCan + can::kSr) & can::kSrConfig, can::kSrConfig);
    can_enable(soc);
    CHECK_EQ(soc.can[0]->bit_rate(), 500'000u);
    CHECK((rd(soc, kCan + can::kSr) & can::kSrNormal) != 0);
    wr(soc, kCan + can::kIer, can::kTxok);
    const auto f = frame(0x18FEF100, true, {1, 2, 3, 4, 5, 6, 7, 8});
    can_queue(soc, can::kTxFifo, f);
    CHECK(bus.frames.empty());  // it takes the frame's time on the wire
    CHECK((rd(soc, kCan + can::kSr) & (1u << 5)) != 0);  // BBSY
    soc.machine.run_until(cfg.core_hz / 1000);
    CHECK_EQ(bus.frames.size(), size_t(1));
    CHECK(same(bus.frames.at(0), f));
    // 131 bits at 500 kbit/s
    const uint64_t want = 131 * cfg.core_hz / 500'000;
    CHECK(bus.at.at(0) >= want && bus.at.at(0) <= want + cfg.quantum_cycles);
    CHECK((rd(soc, kCan + can::kIsr) & can::kTxok) != 0);
    // the GIC sees the line: ICDISPR1 bit 28 (interrupt 60)
    CHECK((rd(soc, map::kMpCore + 0x1204) & (1u << (irq::kCan0 - 32))) != 0);
    wr(soc, kCan + can::kIcr, can::kTxok);
    CHECK((rd(soc, map::kMpCore + 0x1204) & (1u << (irq::kCan0 - 32))) == 0);
}

TEST(zynq7000_can_high_priority_buffer_goes_first) {
    SocConfig cfg;
    Zynq7010 soc(cfg);
    Listener bus;
    soc.can_bus[0].attach(bus);
    soc.reset();
    wr(soc, kCan + can::kSrr, 0);
    wr(soc, kCan + can::kBrpr, 9);
    wr(soc, kCan + can::kBtr, (3u << 4) | 14u);
    // queue while in configuration mode: nothing goes until it is enabled
    can_queue(soc, can::kTxFifo, frame(0x100, false, {1}));
    can_queue(soc, can::kTxFifo, frame(0x101, false, {2}));
    can_queue(soc, can::kTxHpb, frame(0x200, false, {3}));
    CHECK((rd(soc, kCan + can::kSr) & can::kSrTxbfll) != 0);
    soc.machine.run_until(cfg.core_hz / 1000);
    CHECK(bus.frames.empty());
    wr(soc, kCan + can::kSrr, can::kCen);
    soc.machine.run_until(cfg.core_hz / 100);
    CHECK_EQ(bus.frames.size(), size_t(3));
    CHECK(bus.frames.size() == 3 && bus.frames[0].id == 0x200 && bus.frames[1].id == 0x100 &&
          bus.frames[2].id == 0x101);
    CHECK((rd(soc, kCan + can::kIsr) & can::kTxfemp) != 0);
}

TEST(zynq7000_can_loopback_receives_its_own_frames_and_not_the_bus) {
    SocConfig cfg;
    Zynq7010 soc(cfg);
    Listener bus;
    soc.can_bus[0].attach(bus);
    soc.reset();
    can_enable(soc, can::kLback);
    CHECK((rd(soc, kCan + can::kSr) & can::kSrLback) != 0);
    const auto f = frame(0x321, false, {0xDE, 0xAD}, false);
    can_queue(soc, can::kTxFifo, f);
    soc.machine.run_until(cfg.core_hz / 1000);
    CHECK(bus.frames.empty());
    CHECK((rd(soc, kCan + can::kIsr) & (can::kRxok | can::kRxnemp)) == (can::kRxok | can::kRxnemp));
    const can::Words w = can_pop(soc);
    CHECK(same(can::from_words(w), f));
    // the frame from the bus is ignored in loopback
    CHECK(!soc.can_bus[0].send(bus, frame(0x1, false, {}), soc.machine.time()));
}

TEST(zynq7000_can_filters_overflow_and_underflow) {
    SocConfig cfg;
    Zynq7010 soc(cfg);
    Listener other;
    soc.can_bus[0].attach(other);
    soc.reset();
    can_enable(soc);
    // filter 2 only: standard id 0x120..0x12F
    wr(soc, kCan + can::kAfmr1 + 8, 0x7F0u << 21 | 1u << 19);
    wr(soc, kCan + can::kAfmr1 + 12, 0x120u << 21);
    wr(soc, kCan + can::kAfr, 0x2);
    const uint64_t t = soc.machine.time();
    CHECK(soc.can_bus[0].send(other, frame(0x125, false, {7}), t));
    soc.can_bus[0].send(other, frame(0x135, false, {8}), t);
    soc.can_bus[0].send(other, frame(0x125, true, {9}), t);  // the same bits, but extended: IDE is in the mask
    CHECK_EQ(soc.can[0]->frames_received(), 1u);
    CHECK_EQ(can::from_words(can_pop(soc)).data[0], 7u);
    // reading an empty FIFO is an underflow, and reads 0
    CHECK_EQ(rd(soc, kCan + can::kRxFifo + 12), 0u);
    CHECK((rd(soc, kCan + can::kIsr) & can::kRxuflw) != 0);
    // no filter: everything, up to 64 frames; the 65th is an overflow and dropped
    wr(soc, kCan + can::kAfr, 0);
    for (unsigned k = 0; k < can::kFifo + 1; ++k) {
        soc.can_bus[0].send(other, frame(k, false, {static_cast<uint8_t>(k)}), t);
    }
    CHECK((rd(soc, kCan + can::kIsr) & can::kRxoflw) != 0);
    for (unsigned k = 0; k < can::kFifo; ++k) {
        CHECK_EQ(can::from_words(can_pop(soc)).id, k);
    }
    CHECK_EQ(rd(soc, kCan + can::kRxFifo), 0u);
}

TEST(zynq7000_can_snoop_listens_only_and_sleep_wakes_on_traffic) {
    SocConfig cfg;
    Zynq7010 soc(cfg);
    Listener other;
    soc.can_bus[0].attach(other);
    soc.reset();
    can_enable(soc, can::kSnoop);
    can_queue(soc, can::kTxFifo, frame(0x10, false, {1}));
    soc.machine.run_until(cfg.core_hz / 1000);
    CHECK(other.frames.empty());
    CHECK(soc.can_bus[0].send(other, frame(0x11, false, {2}), soc.machine.time()));
    // sleep: a frame on the bus wakes it, and is received
    can_enable(soc, can::kSleep);
    CHECK((rd(soc, kCan + can::kSr) & can::kSrSleep) != 0);
    CHECK(soc.can_bus[0].send(other, frame(0x12, false, {3}), soc.machine.time()));
    CHECK((rd(soc, kCan + can::kIsr) & can::kWkup) != 0);
    CHECK((rd(soc, kCan + can::kSr) & can::kSrNormal) != 0);
    // the bit timing cannot change while enabled
    wr(soc, kCan + can::kBrpr, 0);
    CHECK_EQ(soc.can[0]->bit_rate(), 500'000u);
    // a soft reset puts it back in configuration with everything cleared
    wr(soc, kCan + can::kSrr, can::kSrst);
    CHECK_EQ(rd(soc, kCan + can::kSr) & can::kSrConfig, can::kSrConfig);
    CHECK_EQ(rd(soc, kCan + can::kBrpr), 0u);
    CHECK_EQ(rd(soc, kCan + can::kRxFifo), 0u);
}

namespace {

void put_bytes(Zynq7010& soc, uint32_t pa, std::initializer_list<uint8_t> bytes) {
    for (uint8_t b : bytes) {
        CHECK(soc.machine.bus_write(pa++, 1, b));
    }
}

void put32(Zynq7010& soc, uint32_t pa, uint32_t v) {
    put_bytes(soc, pa, {uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)});
}

// DMAMOV rd, imm32
void dmamov(Zynq7010& soc, uint32_t& pc, uint8_t rd, uint32_t v) {
    put_bytes(soc, pc, {0xBC, rd});
    put32(soc, pc + 2, v);
    pc += 6;
}

constexpr uint32_t kDmac = map::kDmacSecure;

void dmago(Zynq7010& soc, unsigned channel, uint32_t program) {
    wr(soc, kDmac + 0xD08, (channel << 24) | (0xA0u << 16));
    wr(soc, kDmac + 0xD0C, program);
    wr(soc, kDmac + 0xD04, 0);
}

bool gic_pending(Zynq7010& soc, unsigned id) {
    return (rd(soc, map::kMpCore + 0x1200 + 4 * (id / 32)) >> (id % 32) & 1) != 0;
}

}  // namespace

TEST(zynq7000_dmac_runs_a_memory_to_memory_program_and_signals) {
    SocConfig cfg;
    Zynq7010 soc(cfg);
    soc.reset();
    constexpr uint32_t kProgram = 0x1000, kSrc = 0x2000, kDst = 0x3000;
    for (uint32_t k = 0; k < 64; ++k) {
        CHECK(soc.machine.bus_write(kSrc + k, 1, 0xA0 + k));
    }
    // 4-byte beats, 4 to a burst, both addresses incrementing; four bursts: 64 bytes
    const uint32_t ccr = 1u | (2u << 1) | (3u << 4) | (1u << 14) | (2u << 15) | (3u << 18);
    uint32_t pc = kProgram;
    dmamov(soc, pc, 1, ccr);
    dmamov(soc, pc, 0, kSrc);
    dmamov(soc, pc, 2, kDst);
    put_bytes(soc, pc, {0x20, 3, 0x04, 0x08, 0x38, 2, 0x34, 0 << 3, 0x00});  // LP 4, LD, ST, LPEND, SEV 0, END
    wr(soc, kDmac + 0x020, 1);  // INTEN: event 0 is an interrupt
    dmago(soc, 0, kProgram);
    for (uint32_t k = 0; k < 64; ++k) {
        uint32_t v = 0;
        CHECK(soc.machine.bus_read(kDst + k, 1, &v) && v == 0xA0 + k);
    }
    uint32_t after = 0;
    CHECK(soc.machine.bus_read(kDst + 64, 1, &after) && after == 0);
    CHECK_EQ(rd(soc, kDmac + 0x100) & 0xF, 0u);           // CSR0: stopped
    CHECK_EQ(rd(soc, kDmac + 0x104), pc + 9);              // CPC0: past DMAEND
    CHECK_EQ(rd(soc, kDmac + 0x400), kSrc + 64);           // SAR0
    CHECK_EQ(rd(soc, kDmac + 0x404), kDst + 64);           // DAR0
    CHECK_EQ(rd(soc, kDmac + 0x028), 1u);                  // INTMIS
    CHECK(gic_pending(soc, irq::kDmac0));
    wr(soc, kDmac + 0x02C, 1);                              // INTCLR
    CHECK_EQ(rd(soc, kDmac + 0x024), 0u);
    CHECK(!gic_pending(soc, irq::kDmac0));
    CHECK_EQ(soc.dmac->bytes_moved(), uint64_t{64});
    // event 5 raises the second group's line (72-75)
    pc = kProgram + 0x100;
    put_bytes(soc, pc, {0x34, 5 << 3, 0x00});
    wr(soc, kDmac + 0x020, 1u << 5);
    dmago(soc, 1, pc);
    CHECK(gic_pending(soc, irq::kDmac4 + 1));
}

TEST(zynq7000_dmac_faults_on_what_it_cannot_run) {
    SocConfig cfg;
    Zynq7010 soc(cfg);
    soc.reset();
    // an undefined instruction
    put_bytes(soc, 0x1000, {0x18, 0xFF});
    dmago(soc, 0, 0x1000);
    CHECK_EQ(rd(soc, kDmac + 0x100) & 0xF, 15u);  // faulting
    CHECK_EQ(rd(soc, kDmac + 0x104), 0x1001u);     // at the instruction
    CHECK_EQ(rd(soc, kDmac + 0x034), 1u);          // FSRC
    CHECK_EQ(rd(soc, kDmac + 0x040) & 1u, 1u);     // FTR0: undefined instruction
    CHECK(gic_pending(soc, irq::kDmacAbort));
    // DMAGO on a channel that has not been killed does nothing
    put_bytes(soc, 0x1100, {0x00});
    dmago(soc, 0, 0x1100);
    CHECK_EQ(rd(soc, kDmac + 0x100) & 0xF, 15u);
    // a peripheral request (DMAWFP) on another channel
    put_bytes(soc, 0x1200, {0x30, 0x00, 0x00});
    dmago(soc, 1, 0x1200);
    CHECK_EQ(rd(soc, kDmac + 0x044) & (1u << 6), 1u << 6);
    // a load from where nothing answers
    uint32_t pc = 0x1300;
    dmamov(soc, pc, 1, 0);
    dmamov(soc, pc, 0, 0x40000000);  // the PL's port: nothing mapped on a bare SoC
    put_bytes(soc, pc, {0x04, 0x00});
    dmago(soc, 2, 0x1300);
    CHECK_EQ(rd(soc, kDmac + 0x048) & (1u << 18), 1u << 18);
    // a program counter where nothing answers
    dmago(soc, 3, 0x40000000);
    CHECK_EQ(rd(soc, kDmac + 0x04C) & (1u << 16), 1u << 16);
    // a store with nothing loaded
    put_bytes(soc, 0x1400, {0x08, 0x00});
    dmago(soc, 4, 0x1400);
    CHECK_EQ(rd(soc, kDmac + 0x050) & (1u << 12), 1u << 12);
    CHECK_EQ(rd(soc, kDmac + 0x034), 0x1Fu);
    // DMAKILL through the debug interface stops a channel; the abort line drops with the last fault
    for (unsigned n = 0; n < 5; ++n) {
        wr(soc, kDmac + 0xD08, (n << 8) | (0x01u << 16) | 1u);
        wr(soc, kDmac + 0xD04, 0);
    }
    CHECK_EQ(rd(soc, kDmac + 0x034), 0u);
    CHECK(!gic_pending(soc, irq::kDmacAbort));
}

TEST(zynq7000_dmac_waits_for_an_event) {
    SocConfig cfg;
    Zynq7010 soc(cfg);
    soc.reset();
    put_bytes(soc, 0x1000, {0x36, 3 << 3, 0x34, 0 << 3, 0x00});  // WFE 3, SEV 0, END
    wr(soc, kDmac + 0x020, 1);
    dmago(soc, 0, 0x1000);
    CHECK_EQ(rd(soc, kDmac + 0x100), 4u | (3u << 4));  // waiting for event 3
    CHECK(!gic_pending(soc, irq::kDmac0));
    wr(soc, kDmac + 0xD08, (0x34u << 16) | ((3u << 3) << 24));  // DMASEV 3 from the debug interface
    wr(soc, kDmac + 0xD04, 0);
    CHECK_EQ(rd(soc, kDmac + 0x100) & 0xF, 0u);
    CHECK(gic_pending(soc, irq::kDmac0));
}

TEST(zynq7000_sd_controller_with_an_empty_slot) {
    SocConfig cfg;
    Zynq7010 soc(cfg);
    soc.reset();
    constexpr uint32_t kSd = map::kSdio1;
    CHECK_EQ(rd(soc, kSd + 0x24) & (1u << 16), 0u);  // PRESENT_STATE: no card inserted
    wr(soc, kSd + 0x2C, 1u);                          // internal clock enable
    CHECK_EQ(rd(soc, kSd + 0x2C) & 3u, 3u);           // ... and stable
    wr(soc, kSd + 0x34, 0xFFFF00FFu);                 // status enables
    wr(soc, kSd + 0x38, 1u << 16);                    // signal the command timeout
    wr(soc, kSd + 0x0C, (8u << 24) | (0x1Au << 16));  // CMD8
    CHECK_EQ(rd(soc, kSd + 0x30) & ((1u << 16) | (1u << 15)), (1u << 16) | (1u << 15));
    CHECK(gic_pending(soc, irq::kSdio1));
    wr(soc, kSd + 0x30, 1u << 16);  // write one to clear
    CHECK_EQ(rd(soc, kSd + 0x30), 0u);
    CHECK(!gic_pending(soc, irq::kSdio1));
    CHECK_EQ(soc.sd[1]->commands(), uint64_t{1});
    // a software reset of everything clears the registers and reads back clear
    wr(soc, kSd + 0x2C, (1u << 24) | 1u);
    CHECK_EQ(rd(soc, kSd + 0x2C), 0u);
    CHECK_EQ(rd(soc, kSd + 0x34), 0u);
    CHECK_EQ(rd(soc, kSd + 0xFC) >> 16, 0x8901u);  // SDHCI 2.0
}

TEST(zynq7000_dmac_adds_to_an_address_either_way) {
    SocConfig cfg;
    Zynq7010 soc(cfg);
    soc.reset();
    uint32_t pc = 0x1000;
    dmamov(soc, pc, 0, 0x100);
    dmamov(soc, pc, 2, 0x200);
    put_bytes(soc, pc, {0x54, 0x10, 0x00, 0x5E, 0xF0, 0xFF, 0x00});  // ADDH SAR 0x10, ADNH DAR 0xFFF0 (-16), END
    dmago(soc, 0, 0x1000);
    CHECK_EQ(rd(soc, kDmac + 0x400), 0x110u);
    CHECK_EQ(rd(soc, kDmac + 0x404), 0x1F0u);
}
