#include "mc9s12p/mmc.h"

#include <algorithm>

#include "common/model_gap.h"
#include "common/snapshot_io.h"
#include "hcs12/machine.h"

namespace sim::mc9s12p {

namespace {

constexpr hcs12::DeviceRegister kRegisters[] = {
    {"MODE", 0x01}, {"DIRECT", Mmc::kDirect}, {"PPAGE", Mmc::kPpage}, {"PARTID", Mmc::kPartId, 2}, {"IVBR", Mmc::kIvbr}};

constexpr uint16_t kPartIdValue = 0x3980;  // an MC9S12P32 of mask set 0M01N, as one answered

model_gap::Once<1> direct_page;
model_gap::Once<16> absent_page;

}  // namespace

std::span<const hcs12::DeviceRegister> Mmc::registers() const {
    return kRegisters;
}

void Mmc::refresh(uint32_t global, uint32_t size) {
    const uint32_t end = global + size;
    // `count` bytes of flash from `from` on, which the CPU sees at `local`
    const auto show = [&](uint32_t from, uint32_t count, uint16_t local, std::span<const uint8_t> array, uint32_t array_base) {
        const uint32_t first = std::max(global, from);
        const uint32_t last = std::min(end, from + count);
        if (first < last) {
            m->set_flash(uint16_t(local + (first - from)), array.subspan(first - array_base, last - first));
        }
    };
    show(0x3'C000, kPageSize, kFixedPage, flash_.pflash(), kPFlashBase);
    if (page_ >= 0x0E) {
        show(uint32_t{page_} * kPageSize, kPageSize, kPageWindow, flash_.pflash(), kPFlashBase);
    }
    show(kDFlashBase, kDFlashSize, kDFlashLocal, flash_.dflash(), kDFlashBase);
}

void Mmc::show_page() {
    m->set_flash_present(kPageWindow, kPageSize, page_ >= 0x0E);
    if (page_ >= 0x0E) {
        refresh(uint32_t{page_} * kPageSize, kPageSize);
    } else {
        model_gap::warn(absent_page, page_, "mmc: PPAGE=${:02x}: the part has flash only on pages $0E and $0F, so the window is empty", page_);
    }
}

void Mmc::set_page(uint8_t page) {
    page &= 0x0F;
    if (page != page_) {
        page_ = page;
        show_page();
    }
}

void Mmc::reset() {
    direct_ = 0;
    direct_written_ = false;
    ivbr_ = 0xFF;
    page_ = 0x0E;
    show_page();
}

uint8_t Mmc::read(uint16_t offset) {
    switch (offset) {
        case kMode + 1: return 0x80;  // MODC: normal single chip
        case kDirect: return direct_;
        case kPpage: return page_;
        case kPartId: return uint8_t(kPartIdValue >> 8);
        case kPartId + 1: return uint8_t(kPartIdValue & 0xFF);
        case kIvbr: return ivbr_;
        default: return 0;
    }
}

void Mmc::write(uint16_t offset, uint8_t value) {
    switch (offset) {
        case kDirect:
            if (!direct_written_) {  // write once
                direct_written_ = true;
                direct_ = value;
                if (value != 0) {
                    model_gap::warn(direct_page, "mmc: DIRECT=${:02x}: direct addressing stays on page 0", value);
                }
            }
            break;
        case kPpage: set_page(value); break;
        case kIvbr: ivbr_ = value; break;
        default: break;
    }
}

void Mmc::save(std::vector<uint8_t>& out) const {
    for (const auto* part : {&page_, &direct_, &ivbr_}) {
        common::put_value(out, *part);
    }
    common::put_value(out, uint8_t(direct_written_));
}

void Mmc::load(const uint8_t*& in) {
    for (auto* part : {&page_, &direct_, &ivbr_}) {
        common::get_value(in, *part);
    }
    uint8_t written = 0;
    common::get_value(in, written);
    direct_written_ = written != 0;
    // the machine restores the bytes in the window, not whether there are any
    m->set_flash_present(kPageWindow, kPageSize, page_ >= 0x0E);
}

}  // namespace sim::mc9s12p
