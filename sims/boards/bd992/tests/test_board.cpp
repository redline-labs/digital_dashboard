// The board without its firmware: what the firmware finds where, through the SoC's bus as the firmware reaches it --
// the flash part's ID through Quad-SPI, a program reaching the linear window, the boot strap, the parts on I2C 1, the
// PL's identification register, storage and UARTs -- and a .timg that is not one refused before anything is erased.
#include <cstdio>
#include <cstdint>
#include <stdexcept>
#include <vector>

#include "bd992/board/bd992.h"
#include "mctest/test.h"

using namespace sim;
using sim::bd992::Board;

namespace {

uint32_t rd(Board& b, uint32_t pa, unsigned size = 4) {
    uint32_t v = 0;
    CHECK(b.soc.machine.bus_read(pa, size, &v));
    return v;
}

void wr(Board& b, uint32_t pa, uint32_t v, unsigned size = 4) {
    CHECK(b.soc.machine.bus_write(pa, size, v));
}

constexpr uint32_t kQspi = zynq7000::map::kQspi, kI2c1 = zynq7000::map::kI2c1, kGpio = zynq7000::map::kGpio;

// One I2C write of a single byte to `address`; true when it completed, false on a NACK.
bool i2c_write(Board& b, uint8_t address) {
    wr(b, kI2c1 + 0x10, 0xFFFF);
    wr(b, kI2c1 + 0x00, 0x0E);  // master, normal address, ACK enabled, write
    wr(b, kI2c1 + 0x0C, 0x00);
    wr(b, kI2c1 + 0x08, address);
    const uint32_t isr = rd(b, kI2c1 + 0x10);
    return (isr & 1u) != 0 && (isr & 4u) == 0;
}

void flash_command(Board& b, std::vector<uint8_t> bytes) {
    b.flash.select(true);
    for (uint8_t x : bytes) {
        b.flash.exchange(x);
    }
    b.flash.select(false);
}

}  // namespace

TEST(bd992_flash_answers_its_id_through_qspi) {
    Board b;
    b.power_on();
    wr(b, kQspi + 0x00, 0x800000D1);  // auto CS, auto start
    wr(b, kQspi + 0x14, 1);
    wr(b, kQspi + 0x1C, 0x9F);  // RDID and three bytes clocked in
    CHECK_EQ(rd(b, kQspi + 0x20) >> 8, 0x1A20C2u);
}

TEST(bd992_a_program_reaches_the_linear_window) {
    Board b;
    b.power_on();
    const uint32_t at = zynq7000::map::kLinearQspi + 0x1000;
    CHECK_EQ(rd(b, at, 1), 0xFFu);
    flash_command(b, {0x06});
    flash_command(b, {0x02, 0x00, 0x10, 0x00, 0x5A});
    CHECK_EQ(b.flash_bytes[0x1000], 0x5Au);
    CHECK_EQ(rd(b, at, 1), 0x5Au);  // the linear window shows it, not the bytes from before
}

TEST(bd992_boot_strap_reads_high) {
    Board b;
    b.power_on();
    CHECK((rd(b, kGpio + 0x060) & (1u << bd992::kBootStrapPin)) != 0);
}

TEST(bd992_i2c_parts_answer_and_the_eeproms_hold_their_macs) {
    Board b;
    b.power_on();
    for (uint8_t a : bd992::kRfAddresses) {
        CHECK(i2c_write(b, a));
    }
    for (uint8_t k = 0; k < bd992::kEeproms; ++k) {
        CHECK(i2c_write(b, static_cast<uint8_t>(bd992::kEepromAddress + k)));
        devices::I2cRegisters& e = *b.eeprom[k];
        for (uint8_t j = 0; j < 6; ++j) {
            CHECK_EQ(e.reg(static_cast<uint8_t>(bd992::kMacOffset + j)), bd992::kMacs[k][j]);
        }
        // the upper half is write-protected; the lower half (where a fatal record goes) is not
        CHECK(e.start(false) && e.write(bd992::kMacOffset) && e.write(0x00));
        e.stop();
        CHECK_EQ(e.reg(bd992::kMacOffset), bd992::kMacs[k][0]);
        CHECK(e.start(false) && e.write(0x00) && e.write(0x5A));
        e.stop();
        CHECK_EQ(e.reg(0x00), 0x5Au);
        CHECK_EQ(e.reg(0x01), 0xFFu);
    }
    CHECK(i2c_write(b, bd992::kTempSensorAddress));
    CHECK_EQ(b.temperature->reg(0), 0x19u);  // 25 C
    CHECK(!i2c_write(b, 0x41));
    CHECK(!i2c_write(b, 0x34));
}

TEST(bd992_pl_identifies_both_basebands_and_stores_the_rest) {
    Board b;
    b.power_on();
    // one per antenna: without the second the firmware lays its second antenna's channels on the first's
    for (uint32_t base : bd992::kBaseband) {
        CHECK_EQ(rd(b, base, 2) & 0xFu, bd992::kBasebandId);
        wr(b, base, 0xFFFF, 2);  // the identification register is not storage
        CHECK_EQ(rd(b, base, 2), bd992::kBasebandId);
    }
    wr(b, bd992::kBaseband[0] + 0x3290, 0x1234, 2);
    wr(b, bd992::kBaseband[0] + 0x3292, 0xABCD, 2);
    CHECK_EQ(rd(b, bd992::kBaseband[0] + 0x3290), 0xABCD1234u);
    wr(b, 0x80000A00, 7);
    wr(b, 0x90000000, 9);
    CHECK_EQ(rd(b, 0x80000A00), 7u);
    CHECK_EQ(rd(b, 0x90000000), 9u);
    // a snapshot of a window brings back what was written and nothing else
    std::vector<uint8_t> saved;
    b.pl[0]->save(saved);
    wr(b, bd992::kBaseband[0] + 0x3290, 0);
    wr(b, bd992::kBaseband[0] + 0x5000, 1);
    const uint8_t* in = saved.data();
    b.pl[0]->load(in);
    CHECK(in == saved.data() + saved.size());
    CHECK_EQ(rd(b, bd992::kBaseband[0] + 0x3290), 0xABCD1234u);
    CHECK_EQ(rd(b, bd992::kBaseband[0] + 0x5000), 0u);
}

TEST(bd992_pl_uarts_are_where_the_firmware_looks) {
    Board b;
    b.power_on();
    for (unsigned k = 0; k < bd992::kPlUarts; ++k) {
        const uint32_t scratch = bd992::kPlUart + k * bd992::kPlUartStride + 7 * 4;
        wr(b, scratch, 0x40 + k);
        CHECK_EQ(rd(b, scratch), 0x40u + k);
    }
    std::vector<uint8_t> sent;
    b.pl_uart[1]->on_transmit = [&sent](uint8_t x) { sent.push_back(x); };
    wr(b, bd992::kPlUart + bd992::kPlUartStride, 'A');
    CHECK(sent.size() == 1 && sent[0] == 'A');
}

TEST(bd992_refuses_what_is_not_a_timg_and_keeps_the_flash) {
    Board b;
    b.flash_bytes[0] = 0x12;
    bool threw = false;
    try {
        b.install(std::vector<uint8_t>(64, 0xAB));
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
    CHECK_EQ(b.flash_bytes[0], 0x12u);
    threw = false;
    try {
        b.install({});
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
}

// The firmware's time of day comes from the epoch page: milliseconds at +6 and, at +4, a 25 MHz count down through
// each half millisecond whose bit 0 says which half. Decoded the way the firmware decodes it, the clock must follow
// simulated time; held still, a task timing it spins until a watchdog halts the receiver.
TEST(bd992_baseband_clock_follows_simulated_time) {
    Board b;
    b.power_on();
    constexpr uint32_t kClock = bd992::kBaseband[0] + bd992::BasebandEpochPage::kPage + bd992::BasebandEpochPage::kEpoch + 4;
    auto decode_ns = [](uint32_t word) -> int64_t {
        const uint32_t count = (word & 0xFFFFu) >> 1;
        uint32_t half = word & 1u;
        if (count == 0) half ^= 1u;
        const int64_t within = half == 0 ? (12499 - int64_t{count}) * 40 : (24998 - int64_t{count}) * 40;
        return int64_t{word >> 16} * 1'000'000 + within;
    };
    int64_t last = -1;
    for (uint64_t ns : {1'000ull, 250'000ull, 499'950ull, 500'010ull, 999'990ull, 1'000'030ull, 7'654'321ull,
                        65'535'500'000ull}) {
        const uint64_t at = static_cast<uint64_t>(static_cast<unsigned __int128>(ns) * bd992::kCoreHz / 1'000'000'000);
        b.soc.machine.run_until(at);
        const uint32_t word = rd(b, kClock);
        const int64_t got = decode_ns(word);
        const int64_t want = int64_t(ns % 65'536'000'000ull);  // the milliseconds are 16 bits
        CHECK((word & 0xFFFFu) >> 1 <= 12499u);
        CHECK(got >= want - 120 && got <= want + 120);
        if (got < want - 120 || got > want + 120) {
            std::fprintf(stderr, "at %llu ns the clock reads %08x = %lld ns\n", static_cast<unsigned long long>(ns), word, static_cast<long long>(got));
        }
        CHECK(ns > 65'000'000'000ull || got > last);
        last = got;
    }
    wr(b, kClock, 0);  // read-only
    CHECK(rd(b, kClock) != 0u);
}

TEST(bd992_baseband_epoch_ticks_every_millisecond_until_acknowledged) {
    Board b;
    b.power_on();
    constexpr uint32_t kReg = bd992::kBaseband[0] + bd992::BasebandEpochPage::kPage + bd992::BasebandEpochPage::kEpoch;
    auto gic_pending = [&b] {
        constexpr unsigned id = zynq7000::irq::kPl0 + bd992::kEpochIrq;
        return (rd(b, zynq7000::map::kMpCore + 0x1200 + 4 * (id / 32)) >> (id % 32) & 1) != 0;
    };
    // the bits around the status are the firmware's: kept as written
    wr(b, kReg, 0xE80F, 2);
    CHECK_EQ(rd(b, kReg, 2), 0xE80Fu & ~0x600u);
    CHECK(!gic_pending());
    b.soc.machine.run_until(bd992::kCoreHz / 1000 + 1);
    CHECK_EQ(rd(b, kReg, 2) & 0x600u, 0x600u);
    CHECK_EQ(rd(b, kReg + 2, 2), 0u);  // never an overrun
    CHECK(gic_pending());
    wr(b, kReg + 2, 0x200, 2);  // acknowledge one: the line stays up for the other
    CHECK_EQ(rd(b, kReg, 2) & 0x600u, 0x400u);
    CHECK(gic_pending());
    wr(b, kReg + 2, 0x400, 2);
    CHECK_EQ(rd(b, kReg, 2), 0xE80Fu & ~0x600u);
    CHECK(!gic_pending());
    b.soc.machine.run_until(2 * bd992::kCoreHz / 1000 + 1);
    CHECK(gic_pending());
    CHECK_EQ(b.epoch->epochs(), uint64_t{2});
    CHECK_EQ(b.epoch->late(), uint64_t{0});
    // the rest of the page is storage, as the window around it
    wr(b, bd992::kBaseband[0] + 0xD800, 0x12345678);
    CHECK_EQ(rd(b, bd992::kBaseband[0] + 0xD800), 0x12345678u);
    wr(b, bd992::kBaseband[0] + 0xC000, 7);
    CHECK_EQ(rd(b, bd992::kBaseband[0] + 0xC000), 7u);
}
