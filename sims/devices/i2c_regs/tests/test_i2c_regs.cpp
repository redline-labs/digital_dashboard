// The register pointer through the transfers a controller makes: set-and-write, set-then-read across a repeated
// START, reads that run on and wrap, a write with no data, and registers fixed by the board.
#include <cstdint>
#include <vector>

#include "i2c_regs/i2c_regs.h"
#include "mctest/test.h"

using sim::devices::I2cRegisters;

namespace {

void write(I2cRegisters& r, std::vector<uint8_t> bytes) {
    CHECK(r.start(false));
    for (uint8_t b : bytes) CHECK(r.write(b));
    r.stop();
}

std::vector<uint8_t> read_from(I2cRegisters& r, uint8_t pointer, size_t n) {
    CHECK(r.start(false));
    CHECK(r.write(pointer));
    CHECK(r.start(true));  // repeated START, no STOP between
    std::vector<uint8_t> out;
    for (size_t i = 0; i < n; ++i) out.push_back(r.read(i + 1 == n));
    r.stop();
    return out;
}

}  // namespace

TEST(i2c_regs_write_then_read_back) {
    I2cRegisters r("rf");
    write(r, {0x08, 0x24, 0x25});
    CHECK((read_from(r, 0x08, 2) == std::vector<uint8_t>{0x24, 0x25}));
    CHECK_EQ(r.reg(0x09), 0x25u);
}

TEST(i2c_regs_a_read_continues_from_the_pointer_and_wraps) {
    I2cRegisters r("rf", 0xAA);
    write(r, {0xFF, 0x11});
    write(r, {0x00, 0x22});
    write(r, {0xFF});  // pointer only, no data: nothing written
    CHECK_EQ(r.reg(0xFF), 0x11u);
    CHECK(r.start(true));
    CHECK_EQ(r.read(false), 0x11u);
    CHECK_EQ(r.read(false), 0x22u);
    CHECK_EQ(r.read(true), 0xAAu);
    r.stop();
}

TEST(i2c_regs_fixed_registers_ignore_writes) {
    I2cRegisters r("rf", 0, {{0x00, 0x00}, {0x7F, 0x5A}});
    write(r, {0x7E, 1, 2, 3});
    CHECK((read_from(r, 0x7E, 3) == std::vector<uint8_t>{1, 0x5A, 3}));
}

TEST(i2c_regs_snapshot) {
    I2cRegisters r("rf", 0, {{0x10, 0x77}});
    write(r, {0x05, 0x42});
    std::vector<uint8_t> snap;
    r.save(snap);
    I2cRegisters s("rf", 0, {{0x10, 0x77}});
    const uint8_t* p = snap.data();
    s.load(p);
    CHECK(p == snap.data() + snap.size());
    CHECK_EQ(s.reg(0x05), 0x42u);
    CHECK_EQ(s.reg(0x10), 0x77u);
}
