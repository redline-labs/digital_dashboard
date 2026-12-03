// A 10/100/1000BASE-T Ethernet PHY as its management interface shows it (IEEE 802.3 clause 22): the basic control
// and status registers, the identifier, the auto-negotiation advertisement and the link partner's, and the
// 1000BASE-T control and status. The link is a setting: up, it has negotiated 1000 Mb/s full duplex with a partner
// that advertises everything; down, the partner's registers read empty. The link-status bit latches low as the
// standard says, so a driver that reads it twice sees a lost link once.
//
// The MMD registers are reached through registers 13 and 14 as IEEE 802.3 annex 22D describes: 13 selects a device and
// whether 14 is the address or the data (with or without post-increment). They hold what is written.
//
// The identifier is the board's part, given by the board. The vendor-specific registers (16-31) keep what is
// written; what they report about the resolved speed is the board's to state through `fixed`.
#pragma once

#include <array>
#include <map>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace sim::devices {

namespace phy {
inline constexpr unsigned kBmcr = 0, kBmsr = 1, kId1 = 2, kId2 = 3, kAnar = 4, kAnlpar = 5, kAner = 6,
                          kGbcr = 9, kGbsr = 10, kMmdControl = 13, kMmdData = 14, kEsr = 15;
inline constexpr uint16_t kBmcrReset = 1u << 15, kBmcrAnEnable = 1u << 12, kBmcrAnRestart = 1u << 9;
inline constexpr uint16_t kBmsrLink = 1u << 2, kBmsrAnComplete = 1u << 5;
}  // namespace phy

class EthPhy {
   public:
    EthPhy(std::string name, uint32_t id, std::vector<std::pair<unsigned, uint16_t>> fixed = {});

    uint16_t read(unsigned reg);
    // An MMD register as registers 13 and 14 reach it.
    uint16_t mmd(unsigned device, unsigned reg) const;
    void write(unsigned reg, uint16_t value);

    void set_link(bool up);
    bool link() const {
        return link_;
    }
    const std::string& name() const {
        return name_;
    }

    void reset();
    void save(std::vector<uint8_t>& out) const;
    void load(const uint8_t*& in);

   private:
    std::string name_;
    uint32_t id_;
    std::vector<std::pair<unsigned, uint16_t>> fixed_;
    std::array<uint16_t, 32> regs_{};
    std::map<uint32_t, uint16_t> mmd_;  // device << 16 | register
    uint16_t mmd_address_ = 0;          // the address register 14 last set, per the device selected in 13
    bool link_ = true;
    bool link_latched_low_ = false;  // the link went down since BMSR was last read
};

}  // namespace sim::devices
