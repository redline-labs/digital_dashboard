// The flash's commands byte by byte, as a controller drives them: the identity, reads at every address width and
// past 16 MB, program and erase gated by write enable, and the commands cut short or never known.
#include <cstdint>
#include <initializer_list>
#include <utility>
#include <vector>

#include "mctest/test.h"
#include "spi_nor/spi_nor.h"

using sim::devices::SpiNor;
using sim::devices::SpiNorConfig;

namespace {

constexpr size_t kSize = 32u << 20;

struct Flash {
    std::vector<uint8_t> storage = std::vector<uint8_t>(kSize, 0xFF);
    SpiNor nor{SpiNorConfig{{0x20, 0xBA, 0x19}}, storage};

    // One command: select, the bytes, `reads` more, deselect. Returns what came back after the bytes.
    std::vector<uint8_t> command(std::initializer_list<uint8_t> bytes, size_t reads = 0) {
        nor.select(true);
        for (uint8_t b : bytes) nor.exchange(b);
        std::vector<uint8_t> in;
        for (size_t i = 0; i < reads; ++i) in.push_back(nor.exchange(0));
        nor.select(false);
        return in;
    }
};

}  // namespace

TEST(spi_nor_identifies_itself) {
    Flash f;
    CHECK((f.command({0x9F}, 4) == std::vector<uint8_t>{0x20, 0xBA, 0x19, 0x00}));
}

TEST(spi_nor_reads_at_three_and_four_bytes_and_past_16_mb) {
    Flash f;
    f.storage[0x123456] = 0xAA;
    f.storage[0x123457] = 0xBB;
    f.storage[0x1123456] = 0xCC;
    CHECK((f.command({0x03, 0x12, 0x34, 0x56}, 2) == std::vector<uint8_t>{0xAA, 0xBB}));
    // fast read: one dummy byte after the address
    CHECK((f.command({0x0B, 0x12, 0x34, 0x56, 0x00}, 1) == std::vector<uint8_t>{0xAA}));
    // the extended address register supplies bit 24 to a 3-byte read
    f.command({0xC5, 0x01});
    CHECK((f.command({0x03, 0x12, 0x34, 0x56}, 1) == std::vector<uint8_t>{0xCC}));
    f.command({0xC5, 0x00});
    // a 4-byte command, and 4-byte mode for the 3-byte opcode
    CHECK((f.command({0x13, 0x01, 0x12, 0x34, 0x56}, 1) == std::vector<uint8_t>{0xCC}));
    f.command({0xB7});
    CHECK(f.nor.four_byte());
    CHECK((f.command({0x03, 0x01, 0x12, 0x34, 0x56}, 1) == std::vector<uint8_t>{0xCC}));
    CHECK((f.command({0x70}, 1)[0] & 1) == 1);  // flag status shows the addressing
    f.command({0xE9});
    CHECK(!f.nor.four_byte());
}

TEST(spi_nor_program_needs_write_enable_and_only_clears_bits) {
    Flash f;
    f.command({0x02, 0x00, 0x10, 0x00, 0x12});
    CHECK_EQ(f.storage[0x1000], 0xFFu);  // no write enable: nothing
    f.command({0x06});
    CHECK((f.command({0x05}, 1)[0] & 2) == 2);
    f.command({0x02, 0x00, 0x10, 0x00, 0x0F, 0xF0});
    CHECK_EQ(f.storage[0x1000], 0x0Fu);
    CHECK_EQ(f.storage[0x1001], 0xF0u);
    CHECK((f.command({0x05}, 1)[0] & 2) == 0);  // write enable is spent
    f.command({0x06});
    f.command({0x02, 0x00, 0x10, 0x00, 0xF3});
    CHECK_EQ(f.storage[0x1000], 0x03u);  // AND, not replace
}

TEST(spi_nor_program_wraps_within_its_page) {
    Flash f;
    f.command({0x06});
    f.command({0x02, 0x00, 0x00, 0xFF, 0x11, 0x22});
    CHECK_EQ(f.storage[0xFF], 0x11u);
    CHECK_EQ(f.storage[0x00], 0x22u);  // not 0x100
    CHECK_EQ(f.storage[0x100], 0xFFu);
}

TEST(spi_nor_erases_the_sector_around_the_address) {
    Flash f;
    std::fill(f.storage.begin(), f.storage.begin() + 0x30000, uint8_t{0});
    f.command({0x06});
    f.command({0x20, 0x01, 0x23, 0x45});  // the 4 KB around 0x12345
    CHECK_EQ(f.storage[0x11FFF], 0u);
    CHECK_EQ(f.storage[0x12000], 0xFFu);
    CHECK_EQ(f.storage[0x12FFF], 0xFFu);
    CHECK_EQ(f.storage[0x13000], 0u);
    f.command({0xD8, 0x00, 0x00, 0x00});  // no write enable
    CHECK_EQ(f.storage[0], 0u);
    f.command({0x06});
    f.command({0xD8, 0x02, 0x80, 0x00});  // 64 KB at 0x20000
    CHECK_EQ(f.storage[0x1FFFF], 0u);
    CHECK_EQ(f.storage[0x20000], 0xFFu);
    CHECK_EQ(f.storage[0x2FFFF], 0xFFu);
}

TEST(spi_nor_abandons_a_command_cut_short) {
    Flash f;
    std::fill(f.storage.begin(), f.storage.begin() + 0x2000, uint8_t{0});
    f.command({0x06});
    f.command({0x20, 0x00, 0x10});  // two address bytes of three
    CHECK_EQ(f.storage[0x1000], 0u);
    f.command({0x06});
    f.command({0x02, 0x00, 0x10, 0x00});  // a program with no data
    CHECK_EQ(f.storage[0x1000], 0u);
    // and a command after it starts clean
    CHECK((f.command({0x03, 0x00, 0x10, 0x00}, 1) == std::vector<uint8_t>{0x00}));
}

TEST(spi_nor_unknown_opcode_reads_ff_and_the_next_command_works) {
    Flash f;
    CHECK((f.command({0x42, 0x00, 0x00}, 2) == std::vector<uint8_t>{0xFF, 0xFF}));
    CHECK((f.command({0x9F}, 1) == std::vector<uint8_t>{0x20}));
}

TEST(spi_nor_reset_needs_its_enable) {
    Flash f;
    f.command({0xB7});
    f.command({0x99});  // no reset-enable before it
    CHECK(f.nor.four_byte());
    f.command({0x66});
    f.command({0x99});
    CHECK(!f.nor.four_byte());
    f.command({0xB7});
    f.command({0x66});
    f.command({0x05}, 1);  // anything between them disarms it
    f.command({0x99});
    CHECK(f.nor.four_byte());
}

TEST(spi_nor_deep_power_down_hears_only_the_release) {
    Flash f;
    f.command({0xB9});
    CHECK((f.command({0x9F}, 1) == std::vector<uint8_t>{0xFF}));
    f.command({0xAB});
    CHECK((f.command({0x9F}, 1) == std::vector<uint8_t>{0x20}));
}

TEST(spi_nor_snapshot_keeps_the_registers) {
    Flash f;
    f.command({0xB7});
    f.command({0xC5, 0x01});
    std::vector<uint8_t> snap;
    f.nor.save(snap);
    Flash g;
    const uint8_t* p = snap.data();
    g.nor.load(p);
    CHECK(p == snap.data() + snap.size());
    CHECK(g.nor.four_byte());
    CHECK((g.command({0xC8}, 1) == std::vector<uint8_t>{0x01}));
}

TEST(spi_nor_reports_what_changed) {
    Flash f;
    std::vector<std::pair<uint32_t, uint32_t>> changes;
    f.nor.on_change = [&](uint32_t at, uint32_t n) { changes.emplace_back(at, n); };
    f.command({0x06});
    f.command({0x02, 0x00, 0x12, 0x34, 0x00});
    f.command({0x06});
    f.command({0x20, 0x00, 0x56, 0x78});
    f.command({0x02, 0x00, 0x12, 0x34, 0x00});  // no write enable: no change
    CHECK_EQ(changes.size(), 2u);
    CHECK(changes.size() == 2 && changes[0] == std::make_pair(0x1200u, 256u) && changes[1] == std::make_pair(0x5000u, 4096u));
}
