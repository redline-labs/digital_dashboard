// The PS peripherals the boot chain programs, through their registers on the SoC's bus with no program running:
// devcfg's PL-configuration handshake and PCAP DMA, the I2C controller's transfers to parts on its bus, the Quad-SPI
// controller's FIFOs and chip select in I/O mode, and the GPIO pins and interrupts.
#include <cstdint>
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
