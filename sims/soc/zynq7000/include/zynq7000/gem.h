// A Zynq Gigabit Ethernet MAC, a Cadence GEM (UG585 v1.7 chapter 16, appendix B.18): the receive and transmit
// buffer-descriptor rings, the address filter, the PHY management port and the interrupts. The wire is a pair of
// callbacks carrying whole frames without their FCS: `on_transmit` for what the MAC sends, `receive()` for what
// arrives. Both happen at once: a frame is on the wire the instant start_tx is written, and stored the instant
// it is received.
//
// Not modelled: the packet buffers' sizes and timing, collisions and pause frames, checksum offload, the time-stamp
// unit, type-ID and hash matching on unicast, and the statistics beyond frames and octets in each direction. A
// received frame that does not fit the free descriptors is dropped whole, with buffer-not-available, rather than
// part-written.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "common/irq_line.h"
#include "common/mmio.h"

namespace sim::zynq7000 {

namespace gem {

inline constexpr uint32_t kNetCtrl = 0x000, kNetCfg = 0x004, kNetStatus = 0x008, kDmaCfg = 0x010, kTxStatus = 0x014,
                          kRxQbar = 0x018, kTxQbar = 0x01C, kRxStatus = 0x020, kIntrStatus = 0x024, kIntrEn = 0x028,
                          kIntrDis = 0x02C, kIntrMask = 0x030, kPhyMaint = 0x034, kHashBot = 0x080, kHashTop = 0x084,
                          kSpecAddr1Bot = 0x088, kModuleId = 0x0FC, kOctetsTxBot = 0x100, kFramesTx = 0x108,
                          kOctetsRxBot = 0x150, kFramesRx = 0x158;
// net_ctrl
inline constexpr uint32_t kLoopback = 1u << 1, kRxEn = 1u << 2, kTxEn = 1u << 3, kMgmtPortEn = 1u << 4,
                          kClearStats = 1u << 5, kStartTx = 1u << 9, kTxHalt = 1u << 10;
// net_cfg
inline constexpr uint32_t kCopyAll = 1u << 4, kNoBroadcast = 1u << 5, kMultiHash = 1u << 6, kRx1536 = 1u << 8,
                          kFcsRemove = 1u << 17;
// tx_status
inline constexpr uint32_t kTxUsedBitRead = 1u << 0, kTxGo = 1u << 3, kTxCorrupt = 1u << 4, kTxComplete = 1u << 5;
// rx_status
inline constexpr uint32_t kBufferNotAvailable = 1u << 0, kFrameReceived = 1u << 1;
// intr_status, intr_en, intr_dis, intr_mask
inline constexpr uint32_t kIntMgmtSent = 1u << 0, kIntRxComplete = 1u << 1, kIntRxUsedRead = 1u << 2,
                          kIntTxUsedRead = 1u << 3, kIntTxCorrupt = 1u << 6, kIntTxComplete = 1u << 7;
inline constexpr uint32_t kIntAll = 0x07FFFEFF;  // bit 8 and 27 up are reserved
// net_status: the management port finishes at once
inline constexpr uint32_t kPhyMgmtIdle = 1u << 2;

// Buffer descriptors, two words each. Receive: word 0 address | wrap | ownership; word 1 status.
inline constexpr uint32_t kRxOwned = 1u << 0, kRxWrap = 1u << 1, kRxEof = 1u << 15, kRxSof = 1u << 14,
                          kRxBroadcast = 1u << 31, kRxMulticastHash = 1u << 30, kRxSpecificMatch = 1u << 27;
// Transmit: word 0 address; word 1 used | wrap | ... | last | length.
inline constexpr uint32_t kTxUsed = 1u << 31, kTxWrap = 1u << 30, kTxDescCorrupt = 1u << 27, kTxNoCrc = 1u << 16,
                          kTxLast = 1u << 15, kTxLength = 0x3FFF;

inline constexpr uint32_t kModuleIdValue = 0x00020118;
inline constexpr size_t kMinFrame = 60, kMaxFrame = 1514, kMaxFrame1536 = 1532;  // without FCS

// The 6-bit index GEM's hash filter takes from a destination address: bit k is the XOR of address bits k, k+6, ...
// k+42, bit 0 being the least significant bit of the first byte.
constexpr unsigned hash_index(std::span<const uint8_t, 6> mac) {
    unsigned index = 0;
    for (unsigned k = 0; k < 6; ++k) {
        unsigned bit = 0;
        for (unsigned b = k; b < 48; b += 6) {
            bit ^= (mac[b / 8] >> (b % 8)) & 1u;
        }
        index |= bit << k;
    }
    return index;
}

// Ethernet's FCS: CRC-32 (reflected, 0xEDB88320), sent least significant byte first.
uint32_t fcs(std::span<const uint8_t> frame);

}  // namespace gem

class Gem final : public common::MmioDevice {
   public:
    explicit Gem(std::string name);

    // The bus its DMA masters: physical addresses. False if nothing answers there.
    std::function<bool(uint32_t pa, unsigned size, uint32_t* value)> bus_read;
    std::function<bool(uint32_t pa, unsigned size, uint32_t value)> bus_write;
    common::IrqLine irq;

    // The management bus: what a PHY at `phy` answers for `reg`; nothing there reads all ones.
    std::function<std::optional<uint16_t>(unsigned phy, unsigned reg)> mdio_read;
    std::function<void(unsigned phy, unsigned reg, uint16_t value)> mdio_write;

    // A frame the MAC put on the wire: the destination address first, padded to 60 bytes, no FCS.
    std::function<void(std::span<const uint8_t> frame)> on_transmit;
    // A frame off the wire, without its FCS. Whether the MAC stored it (enabled, passed the filter, buffers free).
    bool receive(std::span<const uint8_t> frame);

    uint32_t read(uint32_t offset, unsigned size) override;
    uint32_t peek(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

    uint64_t frames_sent() const {
        return sent_;
    }
    uint64_t frames_received() const {
        return received_;
    }
    uint64_t frames_dropped() const {
        return dropped_;
    }

   private:
    uint32_t read_word(uint32_t offset) const;
    void transmit();
    bool accepted(std::span<const uint8_t> frame, uint32_t* match) const;
    void management(uint32_t value);
    void raise(uint32_t bits);
    void update();

    uint32_t net_ctrl_ = 0, net_cfg_ = 0, dma_cfg_ = 0, tx_status_ = 0, rx_status_ = 0;
    uint32_t rx_qbar_ = 0, tx_qbar_ = 0, rx_ptr_ = 0, tx_ptr_ = 0;
    uint32_t intr_status_ = 0, intr_mask_ = 0, phy_maint_ = 0;
    uint32_t hash_bot_ = 0, hash_top_ = 0;
    std::array<uint32_t, 8> spec_addr_{};  // four bottom/top pairs
    std::array<bool, 4> spec_active_{};    // writing a bottom disables the address until its top is written
    std::array<uint32_t, 0x1000 / 4> other_{};  // the registers kept only as storage
    uint64_t octets_tx_ = 0, frames_tx_ = 0, octets_rx_ = 0, frames_rx_ = 0;
    uint64_t sent_ = 0, received_ = 0, dropped_ = 0;
    bool level_ = false;
};

}  // namespace sim::zynq7000
