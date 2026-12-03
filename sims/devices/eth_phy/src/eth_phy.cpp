#include "eth_phy/eth_phy.h"

#include "common/snapshot_io.h"

namespace sim::devices {

namespace {

// BMSR's abilities: 100BASE-TX and 10BASE-T in both duplexes, extended status (for 1000BASE-T), preamble
// suppression, auto-negotiation, extended registers
constexpr uint16_t kBmsrAbilities = 0x7949;
constexpr uint16_t kAnarReset = 0x01E1;      // 10/100 both duplexes, selector 802.3
constexpr uint16_t kPartnerAbility = 0x45E1;  // acknowledge, pause, 10/100 both duplexes
constexpr uint16_t kGbcrReset = 0x0300;       // advertise 1000BASE-T both duplexes
constexpr uint16_t kGbsrLinked = 0x3C00;      // local and remote receivers OK, partner 1000BASE-T both duplexes
constexpr uint16_t kEsrAbilities = 0x3000;    // 1000BASE-T both duplexes
constexpr uint16_t kBmcrDefault = phy::kBmcrAnEnable | (1u << 8) | (1u << 6);  // AN, full duplex, 1000 Mb/s

}  // namespace

EthPhy::EthPhy(std::string name, uint32_t id, std::vector<std::pair<unsigned, uint16_t>> fixed)
    : name_(std::move(name)), id_(id), fixed_(std::move(fixed)) {
    reset();
}

void EthPhy::reset() {
    regs_ = {};
    mmd_.clear();
    mmd_address_ = 0;
    regs_[phy::kBmcr] = kBmcrDefault;
    regs_[phy::kAnar] = kAnarReset;
    regs_[phy::kGbcr] = kGbcrReset;
}

uint16_t EthPhy::read(unsigned reg) {
    reg &= 31;
    for (const auto& [r, v] : fixed_) {
        if (r == reg) {
            return v;
        }
    }
    const bool negotiated = link_ && (regs_[phy::kBmcr] & phy::kBmcrAnEnable) != 0;
    switch (reg) {
        case phy::kBmsr: {
            uint16_t v = kBmsrAbilities;
            if (link_ && !link_latched_low_) {
                v |= phy::kBmsrLink;
            }
            if (negotiated) {
                v |= phy::kBmsrAnComplete;
            }
            link_latched_low_ = false;  // a read clears the latch
            return v;
        }
        case phy::kId1:
            return static_cast<uint16_t>(id_ >> 16);
        case phy::kId2:
            return static_cast<uint16_t>(id_);
        case phy::kAnlpar:
            return negotiated ? kPartnerAbility : 0;
        case phy::kAner:
            return negotiated ? 1 : 0;  // the partner can auto-negotiate
        case phy::kGbsr:
            return negotiated ? kGbsrLinked : 0;
        case phy::kEsr:
            return kEsrAbilities;
        case phy::kMmdData: {
            const uint16_t control = regs_[phy::kMmdControl];
            const unsigned device = control & 0x1F;
            if ((control >> 14) == 0) {
                return mmd_address_;
            }
            const uint16_t v = mmd(device, mmd_address_);
            if ((control >> 14) >= 2) {
                ++mmd_address_;  // post-increment, on reads and writes alike
            }
            return v;
        }
        default:
            return regs_[reg];
    }
}

uint16_t EthPhy::mmd(unsigned device, unsigned reg) const {
    const auto it = mmd_.find((device & 0x1F) << 16 | (reg & 0xFFFF));
    return it == mmd_.end() ? 0 : it->second;
}

void EthPhy::write(unsigned reg, uint16_t value) {
    reg &= 31;
    if (reg == phy::kBmcr) {
        if (value & phy::kBmcrReset) {
            reset();  // completes at once and the bit clears itself
            return;
        }
        value &= static_cast<uint16_t>(~phy::kBmcrAnRestart);  // negotiation restarts and completes at once
    }
    if (reg == phy::kMmdData) {
        const uint16_t control = regs_[phy::kMmdControl];
        if ((control >> 14) == 0) {
            mmd_address_ = value;
        } else {
            mmd_[(control & 0x1Fu) << 16 | mmd_address_] = value;
            if ((control >> 14) >= 2) {
                ++mmd_address_;
            }
        }
        return;
    }
    switch (reg) {
        case phy::kBmsr:
        case phy::kId1:
        case phy::kId2:
        case phy::kAnlpar:
        case phy::kAner:
        case phy::kGbsr:
        case phy::kEsr:
            return;  // read-only
        default:
            regs_[reg] = value;
            return;
    }
}

void EthPhy::set_link(bool up) {
    if (link_ && !up) {
        link_latched_low_ = true;
    }
    link_ = up;
}

void EthPhy::save(std::vector<uint8_t>& out) const {
    for (uint16_t v : regs_) {
        common::put_value(out, v);
    }
    common::put_value(out, link_);
    common::put_value(out, link_latched_low_);
    common::put_value(out, mmd_address_);
    common::put_value(out, static_cast<uint32_t>(mmd_.size()));
    for (const auto& [k, v] : mmd_) {
        common::put_value(out, k);
        common::put_value(out, v);
    }
}

void EthPhy::load(const uint8_t*& in) {
    for (uint16_t& v : regs_) {
        common::get_value(in, v);
    }
    common::get_value(in, link_);
    common::get_value(in, link_latched_low_);
    common::get_value(in, mmd_address_);
    uint32_t n = 0;
    common::get_value(in, n);
    mmd_.clear();
    for (uint32_t k = 0; k < n; ++k) {
        uint32_t key = 0;
        uint16_t v = 0;
        common::get_value(in, key);
        common::get_value(in, v);
        mmd_[key] = v;
    }
}

}  // namespace sim::devices
