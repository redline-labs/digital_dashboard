// The reader against a fake keypad that serves 0x1018 and the 0x5FFF service the way the application does: the
// command copies sub 2 into a pointer, and each upload of sub 2 returns the dword there and advances it -- whether
// or not the reply reaches us. Then the faults: a lost reply, a late one, a firmware without the service, a reply
// of the wrong width, and a device that is not a keypad.
#include <numeric>
#include <optional>

#include "canopen/virtual_bus.h"
#include "grayhill_flash_dump/reader.h"
#include "mctest/test.h"

using namespace grayhill_flash_dump;

namespace {

constexpr uint8_t kNode = 10;

uint32_t le32(const helpers::CanFrame& f, size_t at) {
    return uint32_t{f.data[at]} | uint32_t{f.data[at + 1]} << 8 | uint32_t{f.data[at + 2]} << 16 |
           uint32_t{f.data[at + 3]} << 24;
}

class FakeKeypad {
   public:
    std::vector<uint8_t> flash = std::vector<uint8_t>(kFlashSize);
    std::vector<uint8_t> eeprom = std::vector<uint8_t>(kEepromSize);
    uint32_t vendor = kGrayhillVendorId;
    uint32_t product = kKeypadProductCode;

    // Faults, counted in uploads of 0x5FFF:02 (1-based).
    std::optional<unsigned> lose_reply;      // served (pointer moves) but never answered
    std::optional<unsigned> late_reply;      // answered after the client has given up
    std::optional<unsigned> short_reply;     // answered with two bytes
    bool has_service = true;

    std::vector<std::pair<uint8_t, uint32_t>> service_writes;  // (sub, value)

    explicit FakeKeypad(canopen::VirtualBus& bus) : bus_(bus) {
        std::iota(flash.begin(), flash.end(), uint8_t{0x11});
        for (size_t i = 0; i < eeprom.size(); ++i) {
            eeprom[i] = static_cast<uint8_t>(0xE0 ^ (i * 7));
        }
        bus_.attach([this](const helpers::CanFrame& f) { on_frame(f); });
    }

   private:
    void reply(std::array<uint8_t, 8> data, canopen::Duration after = canopen::Duration{1}) {
        helpers::CanFrame f{};
        f.id = 0x580 + kNode;
        f.len = 8;
        std::copy(data.begin(), data.end(), f.data.begin());
        bus_.inject(f, after);
    }

    void abort(const helpers::CanFrame& req, uint32_t code) {
        reply({0x80, req.data[1], req.data[2], req.data[3], uint8_t(code), uint8_t(code >> 8), uint8_t(code >> 16),
               uint8_t(code >> 24)});
    }

    void on_frame(const helpers::CanFrame& req) {
        if (req.id != 0x600u + kNode || req.len != 8) {
            return;
        }
        const uint16_t index = static_cast<uint16_t>(req.data[1] | req.data[2] << 8);
        const uint8_t sub = req.data[3];
        if (index == kServiceObject && !has_service) {
            abort(req, 0x06020000);
            return;
        }
        if ((req.data[0] & 0xE0) == 0x20) {  // download
            if (index != kServiceObject || (sub != 1 && sub != 2)) {
                abort(req, 0x06010002);
                return;
            }
            const uint32_t value = le32(req, 4);
            service_writes.emplace_back(sub, value);
            if (sub == 2) {
                data_ = value;
            } else {
                command_ = value;
                if (value == 0x5AA50005 || value == 0x5AA50006) {
                    pointer_ = static_cast<uint16_t>(data_);
                }
            }
            reply({0x60, req.data[1], req.data[2], sub, 0, 0, 0, 0});
            return;
        }
        if (req.data[0] != 0x40) {
            return;
        }
        uint32_t value = 0;
        if (index == 0x1018 && sub >= 1 && sub <= 4) {
            value = sub == 1 ? vendor : sub == 2 ? product : sub == 3 ? 1 : 123456;
        } else if (index == kServiceObject && sub == 2) {
            ++uploads_;
            const auto& memory = command_ == 0x5AA50005 ? eeprom : flash;
            if (command_ == 0x5AA50005 || command_ == 0x5AA50006) {
                data_ = 0;
                for (unsigned i = 0; i < 4; ++i) {
                    data_ |= uint32_t{memory[(pointer_ + i) % memory.size()]} << (8 * i);
                }
                pointer_ = static_cast<uint16_t>(pointer_ + 4);
            }
            value = data_;
            if (lose_reply == uploads_) {
                return;
            }
            if (short_reply == uploads_) {
                reply({0x4B, req.data[1], req.data[2], sub, uint8_t(value), uint8_t(value >> 8), 0, 0});
                return;
            }
            const std::array<uint8_t, 8> data{0x43, req.data[1], req.data[2], sub, uint8_t(value),
                                              uint8_t(value >> 8), uint8_t(value >> 16), uint8_t(value >> 24)};
            reply(data, late_reply == uploads_ ? canopen::Duration{80} : canopen::Duration{1});
            return;
        } else {
            abort(req, 0x06020000);
            return;
        }
        reply({0x43, req.data[1], req.data[2], sub, uint8_t(value), uint8_t(value >> 8), uint8_t(value >> 16),
               uint8_t(value >> 24)});
    }

    canopen::VirtualBus& bus_;
    uint32_t data_ = 0;
    uint32_t command_ = 0;
    uint16_t pointer_ = 0;
    unsigned uploads_ = 0;
};

struct Rig {
    canopen::VirtualBus bus;
    FakeKeypad keypad{bus};
    canopen::SdoClient sdo{bus, kNode, canopen::Duration{50}};
    Reader reader{bus, sdo};
};

bool throws(const std::function<void()>& fn) {
    try {
        fn();
    } catch (const DumpError&) {
        return true;
    }
    return false;
}

}  // namespace

TEST(reader_reads_flash_and_eeprom_whole) {
    Rig rig;
    const Identity id = rig.reader.identify();
    CHECK_EQ(id.serial, uint32_t{123456});
    const auto eeprom = rig.reader.read(Memory::Eeprom, 0, kEepromSize);
    const auto flash = rig.reader.read(Memory::Flash, 0, kFlashSize);
    CHECK(eeprom == rig.keypad.eeprom);
    CHECK(flash == rig.keypad.flash);
    CHECK_EQ(rig.reader.retried(), 0u);
}

TEST(reader_sends_the_service_only_read_commands) {
    Rig rig;
    rig.reader.identify();
    (void)rig.reader.read(Memory::Eeprom, 0x100, 0x40);
    (void)rig.reader.read(Memory::Flash, 0x7000, 0x40);
    for (const auto& [sub, value] : rig.keypad.service_writes) {
        if (sub == kServiceCommandSub) {
            mctest::check(value == 0x5AA50005 || value == 0x5AA50006, "only the two read commands are written");
        }
    }
    CHECK_EQ(rig.keypad.service_writes.size(), size_t{4});
}

TEST(reader_rearms_after_a_lost_reply_rather_than_skipping) {
    // The unit served the read and its pointer moved; asking again without re-arming would return the NEXT dword
    // and the image would be four bytes short at that point with nothing to show for it.
    Rig rig;
    rig.keypad.lose_reply = 5;
    rig.reader.identify();
    const auto flash = rig.reader.read(Memory::Flash, 0, 0x100);
    CHECK(std::equal(flash.begin(), flash.end(), rig.keypad.flash.begin()));
    CHECK_EQ(flash.size(), size_t{0x100});
    CHECK_EQ(rig.reader.retried(), 1u);
}

TEST(reader_ignores_a_late_reply) {
    Rig rig;
    rig.keypad.late_reply = 3;
    rig.reader.identify();
    const auto eeprom = rig.reader.read(Memory::Eeprom, 0, 0x40);
    CHECK(std::equal(eeprom.begin(), eeprom.end(), rig.keypad.eeprom.begin()));
    CHECK_EQ(rig.reader.retried(), 1u);
}

TEST(reader_fails_on_a_firmware_without_the_service) {
    Rig rig;
    rig.keypad.has_service = false;
    rig.reader.identify();
    CHECK(throws([&] { (void)rig.reader.read(Memory::Flash, 0, 0x10); }));
}

TEST(reader_fails_on_a_reply_of_the_wrong_width) {
    Rig rig;
    rig.keypad.short_reply = 2;
    rig.reader.identify();
    CHECK(throws([&] { (void)rig.reader.read(Memory::Flash, 0, 0x10); }));
}

TEST(reader_refuses_a_device_that_is_not_a_keypad_without_writing) {
    Rig rig;
    rig.keypad.product = 0x1234;
    CHECK(throws([&] { rig.reader.identify(); }));
    CHECK(throws([&] { (void)rig.reader.read(Memory::Flash, 0, 0x10); }));
    CHECK(rig.keypad.service_writes.empty());
}

TEST(reader_refuses_ranges_outside_the_memory) {
    Rig rig;
    rig.reader.identify();
    CHECK(throws([&] { (void)rig.reader.read(Memory::Eeprom, 0, kEepromSize + 4); }));
    CHECK(throws([&] { (void)rig.reader.read(Memory::Flash, 2, 8); }));
    CHECK(throws([&] { (void)rig.reader.read(Memory::Flash, 0x7FFC, 8); }));
    CHECK(rig.keypad.service_writes.empty());
}

TEST(application_checksum_and_boot_flag) {
    std::vector<uint8_t> flash(kFlashSize, 0xFF);
    std::fill(flash.begin(), flash.begin() + 0x6800, 0);
    CHECK(application_checksum_ok(flash));
    flash[0x10] = 0x34;  // 0x0034, corrected in the last word: 0x10000 - 0x34
    CHECK(!application_checksum_ok(flash));
    flash[0x67FE] = 0xCC;
    flash[0x67FF] = 0xFF;
    CHECK(application_checksum_ok(flash));
    CHECK(!application_checksum_ok(std::vector<uint8_t>(0x100)));

    std::vector<uint8_t> eeprom(kEepromSize, 0);
    CHECK(!bootloader_requested(eeprom));
    eeprom[0x3FF] = 0xFF;
    CHECK(bootloader_requested(eeprom));
}
