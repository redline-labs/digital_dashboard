#include "zynq7000/gpio.h"

#include <bit>

#include "common/registers.h"
#include "common/snapshot_io.h"

namespace sim::zynq7000 {

namespace {

using Word = common::RegisterFile<std::endian::little>;

// pins in each bank: MIO 32 + 22, EMIO 32 + 32
constexpr uint32_t kWidth[Gpio::kBanks] = {0xFFFFFFFF, 0x003FFFFF, 0xFFFFFFFF, 0xFFFFFFFF};
constexpr unsigned kFirst[Gpio::kBanks] = {0, 32, 54, 86};

constexpr uint32_t kData = 0x040, kDataRo = 0x060, kBankRegs = 0x204;
// within a bank's 0x40-byte block at 0x204
constexpr uint32_t kDirm = 0x00, kOen = 0x04, kIntMask = 0x08, kIntEn = 0x0C, kIntDis = 0x10, kIntStat = 0x14,
                   kIntType = 0x18, kIntPolarity = 0x1C, kIntAny = 0x20;

bool locate(unsigned pin, unsigned* bank, unsigned* bit) {
    for (unsigned b = Gpio::kBanks; b-- > 0;) {
        if (pin >= kFirst[b]) {
            *bank = b;
            *bit = pin - kFirst[b];
            return (kWidth[b] >> *bit & 1) != 0;
        }
    }
    return false;
}

}  // namespace

Gpio::Gpio() : MmioDevice("gpio") {
    reset();
}

uint32_t Gpio::levels(const Bank& b) const {
    const uint32_t driven = b.dirm & b.oen;
    return ((b.data & driven) | (b.input & ~driven)) & kWidth[&b - banks_.data()];
}

bool Gpio::pin(unsigned p) const {
    unsigned bank = 0, bit = 0;
    return locate(p, &bank, &bit) && (levels(banks_[bank]) >> bit & 1) != 0;
}

void Gpio::sense(unsigned bank, uint32_t before) {
    Bank& b = banks_[bank];
    const uint32_t now = levels(b);
    const uint32_t changed = before ^ now;
    const uint32_t rising = changed & now, falling = changed & ~now;
    const uint32_t edge = b.type, high = b.polarity;
    // edge: the configured edge, or either with INT_ANY; level: while at the configured level
    b.status |= edge & ((b.any & changed) | (~b.any & ((high & rising) | (~high & falling))));
    b.status |= ~edge & ((high & now) | (~high & ~now));
    b.status &= kWidth[bank];
}

void Gpio::set_input(unsigned p, bool level) {
    unsigned bank = 0, bit = 0;
    if (!locate(p, &bank, &bit)) {
        return;
    }
    Bank& b = banks_[bank];
    const uint32_t before = levels(b);
    b.input = level ? b.input | (1u << bit) : b.input & ~(1u << bit);
    sense(bank, before);
    update();
}

void Gpio::set_data(unsigned bank, uint32_t data) {
    Bank& b = banks_[bank];
    const uint32_t before = levels(b);
    b.data = data & kWidth[bank];
    const uint32_t after = levels(b);
    if (on_output) {
        const uint32_t driven = b.dirm & b.oen;
        for (uint32_t c = (before ^ after) & driven; c != 0; c &= c - 1) {
            const auto bit = static_cast<unsigned>(std::countr_zero(c));
            on_output(kFirst[bank] + bit, (after >> bit & 1) != 0);
        }
    }
    sense(bank, before);
}

void Gpio::update() {
    bool level = false;
    for (unsigned k = 0; k < kBanks; ++k) {
        Bank& b = banks_[k];
        // a level interrupt is pending for as long as its level holds
        const uint32_t now = levels(b);
        b.status |= ~b.type & ((b.polarity & now) | (~b.polarity & ~now)) & kWidth[k];
        level = level || (b.status & ~b.mask) != 0;
    }
    if (level != level_) {
        level_ = level;
        irq.set(level, host ? host->now() : 0);
    }
}

uint32_t Gpio::read_word(uint32_t offset) const {
    if (offset < kData) {  // MASK_DATA_n_LSW/MSW at 0x000: read as the data's halves
        const Bank& b = banks_[offset / 8];
        return (offset & 4) != 0 ? b.data >> 16 : b.data & 0xFFFF;
    }
    if (offset < kDataRo) {
        const unsigned k = (offset - kData) / 4;
        return k < kBanks ? banks_[k].data : 0;
    }
    if (offset < kDataRo + 4 * kBanks) {
        return levels(banks_[(offset - kDataRo) / 4]);
    }
    if (offset >= kBankRegs && offset < kBankRegs + 0x40 * kBanks) {
        const Bank& b = banks_[(offset - kBankRegs) / 0x40];
        switch ((offset - kBankRegs) % 0x40) {
            case kDirm:
                return b.dirm;
            case kOen:
                return b.oen;
            case kIntMask:
                return b.mask;
            case kIntStat:
                return b.status;
            case kIntType:
                return b.type;
            case kIntPolarity:
                return b.polarity;
            case kIntAny:
                return b.any;
            default:
                return 0;
        }
    }
    return 0;
}

uint32_t Gpio::read(uint32_t offset, unsigned size) {
    return Word::slice(read_word(offset & ~3u), offset, size);
}

void Gpio::write(uint32_t offset, unsigned size, uint32_t value) {
    const uint32_t at = offset & ~3u;
    value = Word::merge(size == 4 ? 0 : read_word(at), offset, size, value);
    if (at < kData) {
        // MASK_DATA: the top half masks (1 = leave alone), the bottom half is the data, for 16 pins
        const unsigned k = at / 8;
        const unsigned shift = (at & 4) != 0 ? 16 : 0;
        const uint32_t keep = (value >> 16) << shift, bits = 0xFFFFu << shift;
        const uint32_t change = bits & ~keep;
        set_data(k, (banks_[k].data & ~change) | ((value & 0xFFFF) << shift & change));
    } else if (at < kDataRo) {
        const unsigned k = (at - kData) / 4;
        if (k < kBanks) set_data(k, value);
    } else if (at >= kBankRegs && at < kBankRegs + 0x40 * kBanks) {
        const unsigned k = (at - kBankRegs) / 0x40;
        Bank& b = banks_[k];
        const uint32_t before = levels(b);
        const uint32_t v = value & kWidth[k];
        switch ((at - kBankRegs) % 0x40) {
            case kDirm:
                b.dirm = v;
                break;
            case kOen:
                b.oen = v;
                break;
            case kIntEn:
                b.mask &= ~v;
                break;
            case kIntDis:
                b.mask |= v;
                break;
            case kIntStat:
                b.status &= ~v;
                break;
            case kIntType:
                b.type = v;
                break;
            case kIntPolarity:
                b.polarity = v;
                break;
            case kIntAny:
                b.any = v;
                break;
            default:
                break;
        }
        if (levels(b) != before) {
            set_data(k, b.data);  // a direction change moved the pin: report and sense it
        }
    }
    update();
}

void Gpio::reset() {
    for (unsigned k = 0; k < kBanks; ++k) {
        const uint32_t input = banks_[k].input;  // the board's levels are wiring, not controller state
        banks_[k] = Bank{};
        banks_[k].input = input;
        banks_[k].type = kWidth[k];  // edge-sensitive at reset
    }
    level_ = false;
}

void Gpio::save(std::vector<uint8_t>& out) const {
    for (const Bank& b : banks_) {
        for (uint32_t v : {b.data, b.dirm, b.oen, b.mask, b.status, b.type, b.polarity, b.any, b.input}) {
            common::put_value(out, v);
        }
    }
    common::put_value(out, level_);
}

void Gpio::load(const uint8_t*& in) {
    for (Bank& b : banks_) {
        for (uint32_t* v : {&b.data, &b.dirm, &b.oen, &b.mask, &b.status, &b.type, &b.polarity, &b.any, &b.input}) {
            common::get_value(in, *v);
        }
    }
    common::get_value(in, level_);
}

}  // namespace sim::zynq7000
