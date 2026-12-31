#include "mc9s12p/flash.h"

#include <algorithm>
#include <stdexcept>
#include <string>

#include <spdlog/spdlog.h>

#include "common/model_gap.h"
#include "common/snapshot_io.h"
#include "hcs12/machine.h"

namespace sim::mc9s12p {

namespace {

constexpr uint16_t kFclkdiv = 0x00;
constexpr uint16_t kFsec = 0x01;
constexpr uint16_t kFccobix = 0x02;
constexpr uint16_t kFcnfg = 0x04;
constexpr uint16_t kFercnfg = 0x05;
constexpr uint16_t kFstat = 0x06;
constexpr uint16_t kFprot = 0x08;
constexpr uint16_t kDfprot = 0x09;
constexpr uint16_t kFccob = 0x0A;
constexpr uint16_t kFopt = 0x10;

constexpr hcs12::DeviceRegister kRegisters[] = {
    {"FCLKDIV", kFclkdiv}, {"FSEC", kFsec},   {"FCCOBIX", kFccobix}, {"FCNFG", kFcnfg},     {"FERCNFG", kFercnfg}, {"FSTAT", kFstat},
    {"FERSTAT", 0x07},     {"FPROT", kFprot}, {"DFPROT", kDfprot},   {"FCCOB", kFccob, 2}, {"FOPT", kFopt}};

constexpr uint8_t kFdivld = 0x80;
constexpr uint8_t kCcie = 0x80;
constexpr uint8_t kCcif = 0x80;
constexpr uint8_t kAccerr = 0x20;
constexpr uint8_t kFpviol = 0x10;
constexpr uint8_t kMgbusy = 0x08;
constexpr uint8_t kMgstat = 0x03;

enum Command : uint8_t {
    kProgramPhrase = 0x06,
    kEraseSector = 0x0A,
    kVerifyDFlash = 0x10,
    kProgramDFlash = 0x11,
    kEraseDFlashSector = 0x12,
};

model_gap::Once<256> unknown_command;
model_gap::Once<4> fault_simulation;

}  // namespace

FlashController::FlashController() : hcs12::Periph("flash", common::Timing::Timed) {
    pflash_.fill(0xFF);
    dflash_.fill(0xFF);
}

std::span<const hcs12::DeviceRegister> FlashController::registers() const {
    return kRegisters;
}

namespace {
void take_image(std::span<const uint8_t> image, std::span<uint8_t> array, const char* what) {
    if (image.size() != array.size()) {
        throw std::invalid_argument(std::string(what) + " is " + std::to_string(array.size()) + " bytes, not " +
                                    std::to_string(image.size()));
    }
    std::ranges::copy(image, array.begin());
}
}  // namespace

void FlashController::load_pflash(std::span<const uint8_t> image) {
    take_image(image, pflash_, "the P-Flash");
    if (changed) {
        changed(kPFlashBase, kPFlashSize);
    }
}

void FlashController::load_dflash(std::span<const uint8_t> image) {
    take_image(image, dflash_, "the D-Flash");
    if (changed) {
        changed(kDFlashBase, kDFlashSize);
    }
}

std::span<uint8_t> FlashController::at(uint32_t global, uint32_t size) {
    if (global >= kPFlashBase && global + size <= kPFlashBase + kPFlashSize) {
        return std::span(pflash_).subspan(global - kPFlashBase, size);
    }
    if (global >= kDFlashBase && global + size <= kDFlashBase + kDFlashSize) {
        return std::span(dflash_).subspan(global - kDFlashBase, size);
    }
    return {};
}

void FlashController::reset() {
    fclkdiv_ = 0;
    fccobix_ = 0;
    fcnfg_ = 0;
    fercnfg_ = 0;
    fstat_ = kCcif;
    // the configuration field
    fprot_ = pflash_[0x7F0C];
    dfprot_ = pflash_[0x7F0D];
    fopt_ = pflash_[0x7F0E];
    fsec_ = pflash_[0x7F0F];
    fccob_ = {};
    done_ = kNever;
    update_irq(0);
}

void FlashController::update_irq(uint64_t now) {
    command_irq.set((fstat_ & kCcif) != 0 && (fcnfg_ & kCcie) != 0, now);
}

bool FlashController::is_protected(uint32_t address, uint32_t size) const {
    const uint32_t last = address + size - 1;
    if (address < kPFlashBase) {
        // DFPROT: DPOPEN, and DPS[3:0] 256-byte steps from the start
        const uint32_t end = kDFlashBase + ((dfprot_ & 0x0Fu) + 1) * 256;
        return (dfprot_ & 0x80) == 0 && address < end;
    }
    const uint32_t high = 0x4'0000 - (2048u << ((fprot_ >> 3) & 3));
    const uint32_t low_end = kPFlashBase + (1024u << (fprot_ & 3));
    const bool in_high = (fprot_ & 0x20) == 0 && last >= high;
    const bool in_low = (fprot_ & 0x04) == 0 && address < low_end;
    const bool open = (fprot_ & 0x80) != 0;
    return open ? in_high || in_low : !(in_high || in_low);
}

// The protected area can only grow.
void FlashController::write_protection(uint8_t value) {
    const uint8_t was = fprot_;
    const auto covers = [this] {
        std::array<bool, kPFlashSize / 1024> on{};
        for (uint32_t k = 0; k < on.size(); k++) {
            on[k] = is_protected(kPFlashBase + k * 1024, 1024);
        }
        return on;
    };
    const auto before = covers();
    fprot_ = uint8_t((value & 0xBF) | (was & 0x40));
    const auto after = covers();
    for (size_t k = 0; k < before.size(); k++) {
        if (before[k] && !after[k]) {
            fprot_ = was;
            return;
        }
    }
}

void FlashController::launch(uint64_t now) {
    const uint8_t command = fccob_[0][0];
    const uint32_t address = command_address();
    fstat_ = uint8_t(fstat_ & ~kMgstat);

    Work work{.address = address, .size = 0, .command = command};
    uint32_t alignment = 8;
    bool index_ok = false;
    bool changes = true;
    // in cycles of the flash's clock, which FCLKDIV makes from the bus clock, and of the bus (appendix A.3)
    uint64_t flash_cycles = 0;
    uint64_t bus_cycles = 0;
    switch (command) {
        case kProgramPhrase:
            index_ok = fccobix_ == 5;
            work.size = 8;
            flash_cycles = 164;
            bus_cycles = 2000;
            break;
        case kEraseSector:
            index_ok = fccobix_ == 1;
            work.size = kPFlashSector;
            flash_cycles = 20'020;
            bus_cycles = 700;
            break;
        case kVerifyDFlash:
            index_ok = fccobix_ == 2;
            alignment = 2;
            work.size = (uint32_t{fccob_[2][0]} << 8 | fccob_[2][1]) * 2;
            bus_cycles = 840 + work.size / 2;
            changes = false;
            break;
        case kProgramDFlash: {
            index_ok = fccobix_ >= 2 && fccobix_ <= 5;
            alignment = 2;
            const uint32_t words = index_ok ? fccobix_ - 1u : 1u;
            work.size = words * 2;
            flash_cycles = 14 + 54 * words;
            bus_cycles = 500 + 525 * words;
            break;
        }
        case kEraseDFlashSector:
            index_ok = fccobix_ == 1;
            alignment = 2;
            work.size = kDFlashSector;
            flash_cycles = 5025;
            bus_cycles = 700;
            break;
        default:
            model_gap::warn(unknown_command, command, "flash: command ${:02x} is not modelled: it is refused as an access error", command);
            fstat_ |= kAccerr;
            return;
    }

    const bool wants_dflash = command >= kVerifyDFlash;
    const bool is_dflash = address < kPFlashBase;
    const bool aligned = address % alignment == 0;
    if (command == kEraseSector || command == kEraseDFlashSector) {
        work.address = address / work.size * work.size;
    }
    if ((fclkdiv_ & kFdivld) == 0 || !index_ok || !aligned || wants_dflash != is_dflash || work.size == 0 || at(work.address, work.size).empty()) {
        fstat_ |= kAccerr;
        return;
    }
    if (changes && is_protected(work.address, work.size)) {
        fstat_ |= kFpviol;
        return;
    }

    work_ = work;
    fstat_ = uint8_t((fstat_ & ~kCcif) | kMgbusy);
    const uint64_t cycles = flash_cycles * ((fclkdiv_ & 0x3Fu) + 1) + bus_cycles;
    done_ = now + cycles * m->ticks_per_cycle();
}

void FlashController::finish() {
    const std::span<uint8_t> bytes = at(work_.address, work_.size);
    bool good = true;
    switch (work_.command) {
        case kEraseSector:
        case kEraseDFlashSector:
            std::ranges::fill(bytes, uint8_t{0xFF});
            erased_++;
            break;
        case kProgramPhrase:
        case kProgramDFlash:
            for (size_t k = 0; k < bytes.size(); k++) {
                const uint8_t wanted = fccob_[2 + k / 2][k % 2];
                bytes[k] &= wanted;  // (programming only clears bits)
                good = good && bytes[k] == wanted;
            }
            programmed_++;
            break;
        case kVerifyDFlash: good = std::ranges::all_of(bytes, [](uint8_t b) { return b == 0xFF; }); break;
        default: break;
    }
    fstat_ = uint8_t((fstat_ & ~(kMgbusy | kMgstat)) | kCcif | (good ? 0 : kMgstat));
    if (work_.command != kVerifyDFlash && changed) {
        changed(work_.address, work_.size);
    }
}

void FlashController::sync(uint64_t now) {
    if (now >= done_) {
        done_ = kNever;
        finish();
        update_irq(now);
    }
}

uint8_t FlashController::read(uint16_t offset) {
    switch (offset) {
        case kFclkdiv: return fclkdiv_;
        case kFsec: return fsec_;
        case kFccobix: return fccobix_;
        case kFcnfg: return fcnfg_;
        case kFercnfg: return fercnfg_;
        case kFstat: return fstat_;
        case kFprot: return fprot_;
        case kDfprot: return dfprot_;
        case kFccob:
        case kFccob + 1: return fccobix_ < fccob_.size() ? fccob_[fccobix_][offset - kFccob] : uint8_t{0};
        case kFopt: return fopt_;
        default: return 0;
    }
}

void FlashController::write(uint16_t offset, uint8_t value) {
    const uint64_t now = m->now();
    const bool idle = (fstat_ & kCcif) != 0;
    switch (offset) {
        case kFclkdiv:
            if (idle && (fclkdiv_ & 0x40) == 0) {  // FDIVLCK
                fclkdiv_ = uint8_t(value | kFdivld);
            }
            break;
        case kFccobix: fccobix_ = value & 0x07; break;
        case kFcnfg:
            fcnfg_ = value & 0x93;
            if ((value & 0x03) != 0) {
                model_gap::warn(fault_simulation, 0, "flash: FCNFG=${:02x} asks for simulated ECC faults, which are not modelled", value);
            }
            break;
        case kFercnfg: fercnfg_ = value & 0x03; break;
        case kFstat: {
            const bool blocked = (fstat_ & (kAccerr | kFpviol)) != 0;
            fstat_ = uint8_t(fstat_ & ~(value & (kAccerr | kFpviol)));
            if ((value & kCcif) != 0 && idle && !blocked) {
                launch(now);
            }
            break;
        }
        case kFprot: write_protection(value); break;
        case kDfprot:
            // likewise only growing: open to closed, and then the size upward
            if ((dfprot_ & 0x80) != 0 || ((value & 0x80) == 0 && (value & 0x0F) >= (dfprot_ & 0x0F))) {
                dfprot_ = value & 0x8F;
            }
            break;
        case kFccob:
        case kFccob + 1:
            if (idle && fccobix_ < fccob_.size()) {
                fccob_[fccobix_][offset - kFccob] = value;
            }
            break;
        default: break;
    }
    update_irq(now);
}

void FlashController::save(std::vector<uint8_t>& out) const {
    for (const auto* part : {&fclkdiv_, &fccobix_, &fcnfg_, &fercnfg_, &fstat_, &fprot_, &dfprot_, &fopt_, &fsec_}) {
        common::put_value(out, *part);
    }
    common::put_value(out, fccob_);
    common::put_value(out, work_);
    common::put_value(out, done_);
    common::put_value(out, erased_);
    common::put_value(out, programmed_);
    common::put_value(out, pflash_);
    common::put_value(out, dflash_);
}

void FlashController::load(const uint8_t*& in) {
    for (auto* part : {&fclkdiv_, &fccobix_, &fcnfg_, &fercnfg_, &fstat_, &fprot_, &dfprot_, &fopt_, &fsec_}) {
        common::get_value(in, *part);
    }
    common::get_value(in, fccob_);
    common::get_value(in, work_);
    common::get_value(in, done_);
    common::get_value(in, erased_);
    common::get_value(in, programmed_);
    common::get_value(in, pflash_);
    common::get_value(in, dflash_);
}

}  // namespace sim::mc9s12p
