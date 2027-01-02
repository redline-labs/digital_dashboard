// The loader against an emulated XC2331D: the test plays the ROM bootloader, and the core then runs the very programs
// the tool sends. So what is checked is the machine code and the host together, down to who drives the wire when.
#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <optional>
#include <string>
#include <thread>

#include <unistd.h>

#include "blackbox_flash_dump/dump.h"
#include "blackbox_flash_dump/loader.h"
#include "blackbox_flash_dump/payload.h"
#include "mctest/test.h"
#include "xc2300d/layout.h"
#include "xc2300d/soc.h"

using namespace blackbox_flash_dump;
using namespace std::chrono_literals;
using sim::c166::Access;

namespace {

// These bytes are those of the Python tool this one was written from, which has read a real unit. A change to them may be
// fine, but has not.
constexpr uint32_t fnv1a(std::span<const uint8_t> bytes) {
    uint32_t hash = 0x811C9DC5;
    for (const uint8_t b : bytes) {
        hash = (hash ^ b) * 0x01000193;
    }
    return hash;
}
static_assert(fnv1a(kStage1) == 0x5BEDF1CB);
static_assert(fnv1a(kStage2) == 0x0D5C92D3);

constexpr uint32_t kUsic = 0x20'4000;
constexpr uint32_t kPinMode = 0x00'E958;  // P10_IOCR12
constexpr uint16_t kPinInput = 0x0020;
constexpr uint16_t kPinOutput = 0x00A0;

class FakeUnit final : public byte_stream::ByteStream {
   public:
    // How the unit is.
    bool in_bootloader = true;
    bool echo = true;  // whether the adapter shows the host its own bytes

    // Faults. A reply is what the server sends to one request, counted from 1.
    std::optional<unsigned> corrupt_reply;  // one bit wrong
    std::optional<unsigned> lose_reply;     // never arrives
    std::optional<unsigned> cut_reply;      // stops after three bytes
    std::optional<unsigned> late_reply;     // arrives once the host has given up on it
    std::optional<unsigned> silent_from;    // the server trapped: nothing from this request on
    std::optional<unsigned> deaf_to;        // every n-th byte of a reply is sent, but the chip never flags its own echo
    bool unplugged = false;

    unsigned requests = 0;
    unsigned contention = 0;  // bytes sent while the other end was driving the wire

    sim::xc2300d::Xc2300d soc{{.clock_hz = 64'000'000, .engine = sim::c166::Engine::Interpreter}};
    FlashImage flash;

    explicit FakeUnit(bool read_protected = false) {
        uint32_t x = 1;
        for (const Region& region : kFlash) {
            auto& image = flash.emplace_back(region.size);
            for (uint8_t& b : image) {
                x = x * 1664525 + 1013904223;
                b = static_cast<uint8_t>(x >> 24);
            }
            soc.m.load_flash(region.base, image);
        }
        soc.m.reset();
        // What the model does not have: the ID registers, and the flash controller's in segment FFh.
        for (const auto& [address, value] : std::initializer_list<std::pair<uint32_t, uint16_t>>{
                 {0xF07E, 0x1820}, {0xF07C, 0x2801}, {0xF07A, 0x3028}, {0xF078, 0x1313}}) {
            soc.m.core().read_access[address / 2] = Access::Plain;
            soc.m.core().set_io_word(address, value);
        }
        controller_[0x102] = read_protected ? 0x05 : 0x0A;
        soc.m.core().page_read[0xFF'FF00 >> sim::c166::kPageShift] = controller_.data();

        soc.usic[0]->on_word = [this](uint16_t word, uint64_t) { sent(static_cast<uint8_t>(word)); };
    }

    bool sendAll(std::span<const uint8_t> data) override {
        if (unplugged) {
            return false;
        }
        for (const uint8_t b : data) {
            if (echo) {
                to_host_.push_back(b);
            }
            if (in_bootloader) {
                take(b);
            }
        }
        if (running_) {
            settle();
        }
        return true;
    }
    ssize_t recvSome(std::span<uint8_t> out, unsigned timeout_ms) override {
        if (unplugged) {
            return -1;
        }
        if (to_host_.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(timeout_ms));
            to_host_.swap(late_);
            return 0;
        }
        const size_t n = std::min(out.size(), to_host_.size());
        std::copy_n(to_host_.begin(), n, out.begin());
        to_host_.erase(to_host_.begin(), to_host_.begin() + static_cast<std::ptrdiff_t>(n));
        return static_cast<ssize_t>(n);
    }
    bool isOpen() const override {
        return !unplugged;
    }
    void close() override {
        unplugged = true;
    }

   private:
    void take(uint8_t b) {
        if (!synced_) {
            CHECK_EQ(b, 0);
            synced_ = true;
            to_host_.push_back(0xD5);
            return;
        }
        if (!running_) {
            soc.m.core().psram[loaded_++] = b;
            if (loaded_ == kStage1Size) {
                run_stage1();
            }
            return;
        }
        if (uploaded_ < kStage2Size) {
            uploaded_++;
        } else {
            contention += soc.m.peek16(kPinMode) != kPinInput ? 1u : 0u;
            if (request_bytes_ == 0) {
                requests++;
                replied_ = 0;
            }
            request_bytes_ = (request_bytes_ + 1) % 6;
        }
        soc.usic[0]->feed(b);
    }

    // What the ROM leaves behind.
    void run_stage1() {
        namespace usic = sim::xc2300d::layout::usic;
        auto& m = soc.m;
        m.write16(kUsic + usic::kFdrl, 0x8000 | 1023);  // 2 Mbit/s: the model's time, not the line's
        m.write16(kUsic + usic::kBrgl, 15 << 10);
        m.write16(kUsic + usic::kBrgh, 1);
        m.write16(kUsic + usic::kSctrh, 0x0707);
        m.write16(kUsic + usic::kCcr, 2);
        m.write16(kPinMode, kPinOutput);
        m.write_core_register(0xFE00, 0x380);  // DPP0
        m.write_core_register(0xFE02, 0x081);  // DPP1
        m.cpu().r[0] = 0x4044;
        m.cpu().r[1] = 0x4048;
        m.cpu().r[2] = 0x405C;
        m.cpu().r[3] = 0x4000;
        m.cpu().r[10] = kStage2Base;
        m.cpu().pc = 0xE0'0000;
        running_ = true;
    }

    // A byte from the chip: to the host, and back into the chip's own receiver, as the pin is both.
    void sent(uint8_t b) {
        CHECK_EQ(soc.m.peek16(kPinMode), kPinOutput);
        contention += soc.usic[0]->fed() ? 1u : 0u;
        if (requests == 0 || !deaf_to || (replied_ + 1) % *deaf_to != 0) {
            soc.usic[0]->feed(b);
        }
        if (requests != 0) {
            replied_++;
            if (lose_reply == requests || (cut_reply == requests && replied_ > 3) ||
                (silent_from && requests >= *silent_from)) {
                return;
            }
            if (corrupt_reply == requests && replied_ == 2) {
                b ^= 0x10;
            }
            if (late_reply == requests) {
                late_.push_back(b);
                return;
            }
        }
        to_host_.push_back(b);
    }

    // Runs until the server has been waiting for longer than it ever pauses before it answers; while it drives the pin,
    // longer than it waits for an echo that does not come.
    void settle() {
        constexpr uint64_t kStep = 20'000;
        const auto patience = [this] { return (soc.m.peek16(kPinMode) == kPinInput ? 5 : 100) * kStep; };
        for (uint64_t quiet = 0; quiet < patience();) {
            sent_ = to_host_.size() + replied_;
            const bool busy = soc.usic[0]->fed();
            const auto stop = soc.m.run_until(soc.m.now() + kStep);
            CHECK(stop.kind == sim::c166::StopKind::Limit);
            quiet = busy || to_host_.size() + replied_ != sent_ ? 0 : quiet + kStep;
        }
    }

    std::array<uint8_t, 512> controller_{};
    std::vector<uint8_t> to_host_;
    std::vector<uint8_t> late_;
    bool synced_ = false;
    bool running_ = false;
    size_t loaded_ = 0;
    size_t uploaded_ = 0;
    unsigned request_bytes_ = 0;
    size_t replied_ = 0;
    size_t sent_ = 0;
};

struct Session {
    FakeUnit unit;
    Loader loader{unit, 1'000'000, {.reply = 20ms, .quiet = 5ms, .retries = 2}};

    explicit Session(bool read_protected = false, bool echo = true) : unit(read_protected) {
        unit.echo = echo;
        loader.probe();
        loader.start();
    }
    std::vector<uint8_t> flash(size_t region, size_t from, size_t count) const {
        const auto first = unit.flash.at(region).begin() + static_cast<std::ptrdiff_t>(from);
        return {first, first + static_cast<std::ptrdiff_t>(count)};
    }
};

// What `fn` throws, or "".
std::string error_of(const std::function<void()>& fn) {
    try {
        fn();
    } catch (const DumpError& e) {
        return e.what();
    }
    return {};
}
bool fails(const std::function<void()>& fn, std::string_view with) {
    return error_of(fn).find(with) != std::string::npos;
}

struct TempDir {
    std::filesystem::path path = std::filesystem::temp_directory_path() / ("blackbox_flash_dump_" + std::to_string(::getpid()));
    TempDir() {
        std::filesystem::remove_all(path);
    }
    ~TempDir() {
        std::filesystem::remove_all(path);
    }
};

std::vector<uint8_t> file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

}  // namespace

TEST(the_whole_flash_reads_back_with_our_echo_on_the_line) {
    Session s;
    CHECK(s.loader.echo());
    CHECK(read_flash(s.loader) == s.unit.flash);
    CHECK_EQ(s.loader.retried(), 0u);
    CHECK_EQ(s.unit.contention, 0u);
}

TEST(and_with_an_adapter_that_hides_it) {
    Session s(false, false);
    CHECK(!s.loader.echo());
    std::vector<uint8_t> out;
    s.loader.read_range(kFlash[3].base, kFlash[3].size, out);
    CHECK(out == s.unit.flash[3]);
    CHECK_EQ(s.loader.retried(), 0u);
    CHECK_EQ(s.unit.contention, 0u);
}

TEST(the_chip_is_identified) {
    Session s;
    const Identity id = s.loader.identify();
    CHECK(id.is_xc2331d());
    CHECK(!id.read_protected());
    Session locked(true);
    CHECK(locked.loader.identify().read_protected());
}

TEST(a_range_may_cross_a_segment_and_have_any_even_length) {
    Session s;
    std::vector<uint8_t> out;
    s.loader.read_range(0xC1'0010, 600, out);
    CHECK(out == s.flash(1, 0x10, 600));
    out.clear();
    s.loader.read_range(0xC1'FFFE, 4, out);
    auto want = s.flash(1, 0xFFFE, 2);
    const auto rest = s.flash(2, 0, 2);
    want.insert(want.end(), rest.begin(), rest.end());
    CHECK(out == want);
}

TEST(a_corrupt_a_lost_a_cut_and_a_late_reply_are_each_read_again) {
    for (const auto fault : {&FakeUnit::corrupt_reply, &FakeUnit::lose_reply, &FakeUnit::cut_reply, &FakeUnit::late_reply}) {
        Session s;
        s.unit.*fault = 2;
        std::vector<uint8_t> out;
        s.loader.read_range(0xC0'0000, 3 * kChunk, out);
        CHECK(out == s.flash(0, 0, 3 * kChunk));
        CHECK_EQ(s.loader.retried(), 1u);
        CHECK_EQ(s.unit.requests, 4u);
    }
}

// Seen on a real chip after --enter. The server used to wait for that echo for ever, with the pin driven.
TEST(an_echo_the_chip_never_flags_does_not_hang_the_server) {
    Session s;
    s.unit.deaf_to = 3;  // in the data and in the sum
    CHECK_EQ(s.loader.read_word(0x00'F07E), 0x1820);
    CHECK(s.loader.read(0xC0'0000, 32) == s.flash(0, 0, 32));
    CHECK_EQ(s.loader.retried(), 0u);
    CHECK_EQ(s.unit.contention, 0u);
}

TEST(a_server_that_went_quiet_ends_the_read_and_what_came_before_is_kept) {
    Session s;
    s.unit.silent_from = 3;
    std::vector<uint8_t> out;
    CHECK(fails([&] { s.loader.read_range(0xC0'0000, 4 * kChunk, out); }, "reading C00200: timeout"));
    CHECK(out == s.flash(0, 0, 2 * kChunk));
    CHECK_EQ(s.unit.requests, 5u);  // the third asked three times
}

TEST(an_adapter_that_is_pulled_out_is_not_retried) {
    Session s;
    s.unit.unplugged = true;
    CHECK(fails([&] { (void)s.loader.read(0xC0'0000, 2); }, "port is gone"));
    CHECK_EQ(s.loader.retried(), 0u);
}

TEST(what_would_trap_or_run_away_is_never_sent) {
    Session s;
    for (const auto& [address, bytes] : std::initializer_list<std::pair<uint32_t, uint32_t>>{
             {0xC0'0001, 2}, {0xC0'0000, 3}, {0xC0'0000, 0}, {0xC0'FFFE, 4}, {0x100'0000, 2}}) {
        CHECK(fails([&] { (void)s.loader.read(address, bytes); }, "not an even range"));
    }
    CHECK_EQ(s.unit.requests, 0u);
}

TEST(a_chip_not_in_the_bootloader_is_told_from_a_dead_wire) {
    FakeUnit unit;
    unit.in_bootloader = false;
    Loader loader(unit, 1'000'000, {.reply = 5ms, .quiet = 1ms, .retries = 0});
    CHECK(fails([&] { loader.probe(); }, "only our own echo"));
    unit.echo = false;
    CHECK(fails([&] { loader.probe(); }, "no answer"));
}

TEST(the_files_are_what_the_simulator_loads_and_are_not_written_over) {
    const TempDir dir;
    FakeUnit unit;
    prepare_directory(dir.path);
    FlashImage other = unit.flash;
    other[2][5] ^= 1;
    write_mismatch(dir.path, unit.flash, other);
    prepare_directory(dir.path);  // two passes that differed are not a dump
    CHECK(file(dir.path / "MISMATCH_pass2_C20000.bin") == other[2]);

    write_flash(dir.path, unit.flash);
    CHECK(file(dir.path / "flash_C00000.bin") == unit.flash[0]);
    CHECK(file(dir.path / "flash_C10000.bin") == unit.flash[1]);
    CHECK(file(dir.path / "flash_C20000.bin") == unit.flash[2]);
    CHECK(file(dir.path / "flash_C40000.bin") == unit.flash[3]);
    CHECK(fails([&] { prepare_directory(dir.path); }, "already holds a dump"));
}

TEST(hex_dump_and_filler) {
    const std::array<uint8_t, 3> text{'A', 'B', 0};
    const auto lines = hex_dump(0xC1'0010, text);
    CHECK_EQ(lines.size(), size_t{1});
    CHECK_EQ(lines.front(), "C10010  41 42 00" + std::string(41, ' ') + "AB.");
    CHECK_EQ(hex_dump(0, std::vector<uint8_t>(17)).size(), size_t{2});

    CHECK(filler(std::array<uint8_t, 6>{0x9B, 0x1E, 0x9B, 0x1E, 0x9B, 0x1E}) == uint16_t{0x1E9B});
    CHECK(!filler(std::array<uint8_t, 6>{0x9B, 0x1E, 0x9B, 0x1E, 0x9B, 0x1F}));
    CHECK(!filler(std::array<uint8_t, 2>{1, 2}));
}
