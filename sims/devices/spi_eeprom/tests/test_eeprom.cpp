// The EEPROM over its serial interface: writes need the latch and stay in their page, protection holds, and transfers cut
// short or with an unknown opcode change nothing.
#include <array>
#include <initializer_list>
#include <stdexcept>
#include <vector>

#include "mctest/test.h"
#include "spi_eeprom/spi_eeprom.h"

using sim::devices::SpiEeprom;

namespace {
struct Bench {
    std::array<uint8_t, 512> cells{};
    SpiEeprom part{{}, cells};
    int changes = 0;
    Bench() {
        cells.fill(0xFF);
        part.on_change = [this] { changes++; };
    }
    std::vector<uint8_t> transfer(std::initializer_list<uint8_t> out) {
        std::vector<uint8_t> in;
        part.select(true);
        for (const uint8_t byte : out) {
            in.push_back(part.exchange(byte));
        }
        part.select(false);
        return in;
    }
};
}  // namespace

TEST(a_write_needs_the_latch_once_each) {
    Bench b;
    b.transfer({0x02, 0x10, 0xAA});
    CHECK_EQ(b.cells[0x10], 0xFF);
    b.transfer({0x06});
    CHECK_EQ(b.transfer({0x05, 0})[1] & 0x02, 0x02);
    b.transfer({0x02, 0x10, 0xAA, 0xBB});
    b.transfer({0x02, 0x12, 0xCC});
    CHECK_EQ(b.cells[0x10], 0xAA);
    CHECK_EQ(b.cells[0x11], 0xBB);
    CHECK_EQ(b.cells[0x12], 0xFF);
    CHECK_EQ(b.changes, 1);
}

TEST(the_ninth_address_bit_is_in_the_opcode) {
    Bench b;
    b.transfer({0x06});
    b.transfer({0x0A, 0x10, 0x55});
    CHECK_EQ(b.cells[0x110], 0x55);
    CHECK_EQ(b.cells[0x010], 0xFF);
    CHECK_EQ(b.transfer({0x0B, 0x10, 0})[2], 0x55);
}

TEST(a_write_wraps_in_its_page_and_a_read_in_the_part) {
    Bench b;
    b.transfer({0x06});
    b.transfer({0x02, 0x1F, 1, 2});
    CHECK_EQ(b.cells[0x1F], 1);
    CHECK_EQ(b.cells[0x10], 2);
    CHECK_EQ(b.cells[0x20], 0xFF);
    b.cells[0] = 0x77;
    CHECK_EQ(b.transfer({0x0B, 0xFF, 0, 0})[3], 0x77);
}

TEST(protected_blocks) {
    Bench b;
    b.transfer({0x06});
    b.transfer({0x01, 0x08});  // the upper half
    b.transfer({0x06});
    b.transfer({0x0A, 0x00, 0x11});
    CHECK_EQ(b.cells[0x100], 0xFF);
    b.transfer({0x06});
    b.transfer({0x02, 0x00, 0x11});
    CHECK_EQ(b.cells[0x000], 0x11);
}

TEST(what_is_cut_short_or_unknown_changes_nothing) {
    Bench b;
    b.transfer({0x06});
    b.transfer({});
    b.transfer({0x02});
    b.transfer({0x02, 0x10});
    b.transfer({0xEE, 0x10, 0x00});
    CHECK_EQ(b.part.exchange(0x03), 0xFF);  // not selected
    CHECK_EQ(b.changes, 0);
    for (const uint8_t cell : b.cells) {
        CHECK_EQ(cell, 0xFF);
    }
}

TEST(identification_and_storage_sizes) {
    Bench b;
    const auto id = b.transfer({0x83, 0, 0, 0, 0});
    CHECK_EQ(id[2], 0x20);
    CHECK_EQ(id[4], 0x09);
    std::array<uint8_t, 100> odd{};
    bool refused = false;
    try {
        SpiEeprom part({}, odd);
    } catch (const std::invalid_argument&) {
        refused = true;
    }
    CHECK(refused);
}
