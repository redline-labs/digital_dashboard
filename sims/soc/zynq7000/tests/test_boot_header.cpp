// The BootROM's decisions from a flash image (zynq7000/boot_header.h), on synthetic images: a good header, the search
// past a corrupt one, and each way a header is refused. Most of it is static_assert -- if it builds, the decisions
// are right -- and the same cases run again at run time so the test also fails by exit code.
#include <array>
#include <cstdint>

#include "mctest/test.h"
#include "zynq7000/boot_header.h"

using namespace sim::zynq7000;
using namespace sim::zynq7000::boot;

namespace {

constexpr size_t kFlash = 0x10000;
using Flash = std::array<uint8_t, kFlash>;

constexpr void put(Flash& f, size_t at, uint32_t v) {
    for (size_t i = 0; i < 4; ++i) f[at + i] = static_cast<uint8_t>(v >> (8 * i));
}

struct Header {
    size_t at = 0;
    uint32_t encryption = 0;
    uint32_t offset = 0x8C0;
    uint32_t length = 0x40;
    uint32_t start = 0;
    std::array<RegisterWrite, 3> writes{};
    unsigned write_count = 0;
    bool corrupt_checksum = false;
    bool corrupt_id = false;
};

constexpr void header(Flash& f, const Header& h) {
    put(f, h.at + 0x20, kWidthDetection);
    put(f, h.at + 0x24, h.corrupt_id ? 0x584C4E59 : kImageIdentification);
    put(f, h.at + 0x28, h.encryption);
    put(f, h.at + 0x30, h.offset);
    put(f, h.at + 0x34, h.length);
    put(f, h.at + 0x3C, h.start);
    put(f, h.at + 0x40, h.length);
    uint32_t sum = 0;
    for (size_t a = 0x20; a <= 0x44; a += 4) sum += word(f, h.at + a);
    put(f, h.at + 0x48, h.corrupt_checksum ? sum : ~sum);
    for (unsigned k = 0; k < 256; ++k) {
        put(f, h.at + 0xA0 + 8 * k, k < h.write_count ? h.writes[k].address : 0xFFFFFFFF);
        put(f, h.at + 0xA4 + 8 * k, k < h.write_count ? h.writes[k].value : 0);
    }
}

constexpr Plan plan_for(const Header& h, const Header* second = nullptr) {
    Flash f{};
    for (auto& b : f) b = 0xFF;
    header(f, h);
    if (second) header(f, *second);
    return plan(f);
}

constexpr Header with(auto&& change) {
    Header h;
    change(h);
    return h;
}

// a good header: the image right after it, copied to 0, started at 0
constexpr Plan kGood = plan_for(Header{});
static_assert(kGood.error == Error::None && kGood.header == 0 && kGood.source == 0x8C0 && kGood.length == 0x40 &&
              kGood.start == 0 && !kGood.execute_in_place && kGood.write_count == 0);

// register initialization: allowed writes are kept in order; one outside table 6-7 locks the ROM down
constexpr Plan kWrites = plan_for(with([](Header& h) {
    h.writes = {{{0xE0001018, 0x3E}, {0xF8000120, 0x1F000200}, {0xE000D0A0, 0x80000000}}};
    h.write_count = 3;
}));
static_assert(kWrites.error == Error::None && kWrites.write_count == 3 && kWrites.writes[0].address == 0xE0001018 &&
              kWrites.writes[2].value == 0x80000000);
static_assert(plan_for(with([](Header& h) {
                  h.writes = {{{0xE0000018, 1}}};  // UART 0: not allowed
                  h.write_count = 1;
              })).error == Error::RestrictedRegister);
static_assert(plan_for(with([](Header& h) {
                  h.writes = {{{0xF8000200, 1}}};  // an exception inside the SLCR range
                  h.write_count = 1;
              })).error == Error::RestrictedRegister);
static_assert(register_allowed(0xF8000B74) && !register_allowed(0xF8000B78) && !register_allowed(0xE0100058) &&
              !register_allowed(0xE0001001));

// the search: a header with a bad checksum or identification is skipped for the next one 32 KB on
constexpr Header kSecond = with([](Header& h) {
    h.at = 0x8000;
    h.start = 0x40;
});
constexpr Plan kSearched = plan_for(with([](Header& h) { h.corrupt_checksum = true; }), &kSecond);
static_assert(kSearched.error == Error::None && kSearched.header == 0x8000 && kSearched.source == 0x88C0 &&
              kSearched.start == 0x40);
static_assert(plan_for(with([](Header& h) { h.corrupt_id = true; }), &kSecond).header == 0x8000);
static_assert(plan_for(with([](Header& h) { h.corrupt_checksum = true; })).error == Error::NoHeader);

// what is refused
static_assert(plan_for(with([](Header& h) { h.encryption = kEncryptedEfuse; })).error == Error::Encrypted);
static_assert(plan_for(with([](Header& h) { h.encryption = kEncryptedBbram; })).error == Error::Encrypted);
static_assert(plan_for(with([](Header& h) { h.length = kMaxOcmImage + 4; })).error == Error::ImageTooLong);
static_assert(plan_for(with([](Header& h) { h.start = kMaxOcmImage; })).error == Error::StartOutsideOcm);
static_assert(plan_for(with([](Header& h) { h.offset = 0x880; })).error == Error::BadSourceOffset);
static_assert(plan_for(with([](Header& h) { h.offset = 0x8E0; })).error == Error::BadSourceOffset);
static_assert(plan_for(with([](Header& h) {
                  h.offset = 0xFF00;
                  h.length = 0x200;  // runs past the end of the 64 KB flash
              })).error == Error::SourceOutsideFlash);
static_assert(plan_for(with([](Header& h) {
                  h.offset = 0xFFFFFFC0;  // wraps
              })).error == Error::SourceOutsideFlash);

// execute in place: length 0, the start in linear Quad-SPI
constexpr Plan kXip = plan_for(with([](Header& h) {
    h.length = 0;
    h.start = map::kLinearQspi + 0x8C0;
}));
static_assert(kXip.error == Error::None && kXip.execute_in_place && kXip.start == 0xFC0008C0);
static_assert(plan_for(with([](Header& h) {
                  h.length = 0;
                  h.start = 0x8C0;  // not a linear Quad-SPI address
              })).error == Error::XipOutsideFlash);

// no width detection word: not a Quad-SPI boot image at all
constexpr Plan no_width() {
    Flash f{};
    header(f, Header{});
    put(f, 0x20, 0);
    return plan(f);
}
static_assert(no_width().error == Error::NoHeader);

// a flash shorter than a header
static_assert(plan(std::span<const uint8_t>{}).error == Error::NoHeader);

}  // namespace

TEST(zynq7000_boot_header_decisions_at_run_time) {
    // the same decisions, computed at run time (a constexpr bug that only shows at run time would otherwise hide)
    const Header good{};
    CHECK(plan_for(good).error == Error::None);
    CHECK(plan_for(with([](Header& h) { h.corrupt_checksum = true; }), &kSecond).header == 0x8000);
    CHECK(plan_for(with([](Header& h) { h.length = kMaxOcmImage + 4; })).error == Error::ImageTooLong);
    CHECK(plan_for(with([](Header& h) { h.encryption = kEncryptedEfuse; })).error == Error::Encrypted);
    CHECK(describe(Error::RestrictedRegister) == "register initialization outside the allowed ranges");
}
