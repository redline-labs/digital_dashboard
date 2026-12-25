// A memory that is constexpr, for running an instruction in a static_assert: a few written bytes over a pattern, so that
// a read from the wrong place is a wrong value. The CPU's registers are where the core has them.
#pragma once

#include <array>
#include <cstdint>

#include "c166/core.h"
#include "c166/lift.h"

namespace sim::c166::test {

class FlatMemory {
   public:
    explicit constexpr FlatMemory(CpuState& state) : s_(state) {}

    static constexpr uint8_t pattern(uint32_t address) {
        return uint8_t((address * 0x9E3779B1u) >> 23);
    }
    constexpr uint8_t read8(uint32_t address) const {
        if (const uint16_t* const r = cpu_register(s_, address)) {
            return uint8_t(*r >> (8 * (address & 1)));
        }
        if ((address & ~3u) == sfr::kZeros) {
            return address < sfr::kOnes ? 0 : 0xFF;
        }
        for (size_t k = 0; k < count_; k++) {
            if (written_[k].address == address) {
                return written_[k].value;
            }
        }
        return pattern(address);
    }
    constexpr void write8(uint32_t address, uint8_t value) {
        if (uint16_t* const r = cpu_register(s_, address)) {
            const unsigned shift = 8 * (address & 1);
            *r = uint16_t((*r & ~(0xFF << shift)) | (value << shift));
            return;
        }
        if ((address & ~3u) == sfr::kZeros) {
            return;
        }
        for (size_t k = 0; k < count_; k++) {
            if (written_[k].address == address) {
                written_[k].value = value;
                return;
            }
        }
        written_.at(count_++) = {address, value};
    }
    constexpr uint16_t read16(uint32_t address) const {
        return uint16_t(read8(address) | (read8(address + 1) << 8));
    }
    constexpr void write16(uint32_t address, uint16_t value) {
        write8(address, uint8_t(value));
        write8(address + 1, uint8_t(value >> 8));
    }
    constexpr void push(uint16_t value) {
        s_.sp = uint16_t(s_.sp - 2);
        write16(s_.sp, value);
    }
    constexpr uint16_t pop() {
        const uint16_t value = read16(s_.sp);
        s_.sp = uint16_t(s_.sp + 2);
        return value;
    }
    constexpr uint32_t user(uint32_t which, uint32_t a, uint32_t b) {
        switch (UserOp(which)) {
            case UserOp::Segment: return segment(a, b);
            case UserOp::EnableInterrupts: s_.psw |= psw::kIen; return 0;
            case UserOp::DisableInterrupts: s_.psw &= uint16_t(~psw::kIen); return 0;
            case UserOp::SetPswField: s_.psw = uint16_t((s_.psw & ~a) | b); return 0;
            case UserOp::Idle: case UserOp::PowerDown: case UserOp::Reset: case UserOp::ServiceWatchdog:
            case UserOp::DisableWatchdog: case UserOp::EnableWatchdog: case UserOp::EndOfInitialization:
            case UserOp::SoftwareBreak:
                break;
        }
        throw which;
    }

    constexpr bool same_as(const FlatMemory& other) const {
        return holds(other) && other.holds(*this);
    }

   private:
    struct Byte {
        uint32_t address = 0;
        uint8_t value = 0;
    };
    constexpr bool holds(const FlatMemory& other) const {
        for (size_t k = 0; k < count_; k++) {
            if (other.read8(written_[k].address) != written_[k].value) {
                return false;
            }
        }
        return true;
    }
    static constexpr uint16_t* cpu_register(CpuState& s, uint32_t address) {
        switch (address & ~1u) {
            case sfr::kDpp0: case sfr::kDpp0 + 2: case sfr::kDpp0 + 4: case sfr::kDpp3: return &s.dpp[(address & 7) >> 1];
            case sfr::kMdh: return &s.mdh;
            case sfr::kMdl: return &s.mdl;
            case sfr::kMdc: return &s.mdc;
            case sfr::kCp: return &s.cp;
            case sfr::kSp: return &s.sp;
            case sfr::kPsw: return &s.psw;
            default: return nullptr;
        }
    }

    CpuState& s_;
    std::array<Byte, 8> written_{};
    size_t count_ = 0;
};

}  // namespace sim::c166::test
