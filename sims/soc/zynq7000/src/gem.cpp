#include "zynq7000/gem.h"

#include "common/model_gap.h"
#include "common/registers.h"
#include "common/snapshot_io.h"

namespace sim::zynq7000 {

namespace {

using Word = common::RegisterFile<std::endian::little>;

sim::model_gap::Once<1> clause45;
sim::model_gap::Once<1> no_buffer_size;
sim::model_gap::Once<1> bus_error;

constexpr uint32_t kNetCtrlStored = 0x0000C19F;  // the read-write bits; the rest are commands
constexpr uint32_t kHrespNotOk = 1u << 8, kIntHrespNotOk = 1u << 11;
// A ring with no wrap bit and every descriptor free would be walked for ever; no real ring is this long.
constexpr unsigned kMaxDescriptors = 4096;

}  // namespace

uint32_t gem::fcs(std::span<const uint8_t> frame) {
    uint32_t crc = 0xFFFFFFFF;
    for (uint8_t b : frame) {
        crc ^= b;
        for (int k = 0; k < 8; ++k) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

Gem::Gem(std::string name) : MmioDevice(std::move(name)) {
    reset();
}

uint32_t Gem::read_word(uint32_t offset) const {
    using namespace gem;
    if (offset >= kSpecAddr1Bot && offset < kSpecAddr1Bot + 0x20) {
        return spec_addr_[(offset - kSpecAddr1Bot) / 4];
    }
    switch (offset) {
        case kNetCtrl:
            return net_ctrl_;
        case kNetCfg:
            return net_cfg_;
        case kNetStatus:
            return kPhyMgmtIdle;
        case kDmaCfg:
            return dma_cfg_;
        case kTxStatus:
            return tx_status_;
        case kRxQbar:
            return rx_ptr_;  // the current position in the ring
        case kTxQbar:
            return tx_ptr_;
        case kRxStatus:
            return rx_status_;
        case kIntrStatus:
            return intr_status_;
        case kIntrEn:
        case kIntrDis:
            return 0;  // write-only
        case kIntrMask:
            return intr_mask_;
        case kPhyMaint:
            return phy_maint_;
        case kHashBot:
            return hash_bot_;
        case kHashTop:
            return hash_top_;
        case kModuleId:
            return kModuleIdValue;
        case kOctetsTxBot:
            return static_cast<uint32_t>(octets_tx_);
        case kOctetsTxBot + 4:
            return static_cast<uint32_t>(octets_tx_ >> 32) & 0xFFFF;
        case kFramesTx:
            return static_cast<uint32_t>(frames_tx_);
        case kOctetsRxBot:
            return static_cast<uint32_t>(octets_rx_);
        case kOctetsRxBot + 4:
            return static_cast<uint32_t>(octets_rx_ >> 32) & 0xFFFF;
        case kFramesRx:
            return static_cast<uint32_t>(frames_rx_);
        default:
            return other_[offset / 4];
    }
}

uint32_t Gem::read(uint32_t offset, unsigned size) {
    return Word::slice(read_word(offset & 0xFFC), offset, size);
}

uint32_t Gem::peek(uint32_t offset, unsigned size) {
    return read(offset, size);
}

void Gem::write(uint32_t offset, unsigned size, uint32_t value) {
    using namespace gem;
    const uint32_t at = offset & 0xFFC;
    value = Word::merge(size == 4 ? 0 : read_word(at), offset, size, value);
    if (at >= kSpecAddr1Bot && at < kSpecAddr1Bot + 0x20) {
        const uint32_t k = (at - kSpecAddr1Bot) / 4;
        const bool top = (k & 1) != 0;
        spec_addr_[k] = top ? value & 0xFFFF : value;
        spec_active_[k / 2] = top;  // the bottom half disables the address until the top half arrives
        return;
    }
    switch (at) {
        case kNetCtrl: {
            const uint32_t before = net_ctrl_;
            net_ctrl_ = value & kNetCtrlStored;
            if ((before & kTxEn) && !(net_ctrl_ & kTxEn)) {
                tx_ptr_ = tx_qbar_;  // disabling transmit returns the queue to its base
            }
            if ((before & kRxEn) && !(net_ctrl_ & kRxEn)) {
                rx_ptr_ = rx_qbar_;
            }
            if (value & kClearStats) {
                octets_tx_ = frames_tx_ = octets_rx_ = frames_rx_ = 0;
            }
            if ((value & kStartTx) && (net_ctrl_ & kTxEn)) {
                transmit();
            }
            return;
        }
        case kNetCfg:
            net_cfg_ = value;
            return;
        case kDmaCfg:
            dma_cfg_ = value & 0x01FF0FDF;
            return;
        case kTxStatus:
            tx_status_ &= ~value;
            return;
        case kRxStatus:
            rx_status_ &= ~value;
            return;
        case kIntrStatus:
            intr_status_ &= ~value;
            update();
            return;
        case kRxQbar:
            if (!(net_ctrl_ & kRxEn)) {  // ignored while receiving
                rx_qbar_ = rx_ptr_ = value & ~3u;
            }
            return;
        case kTxQbar:
            if (!(net_ctrl_ & kTxEn)) {
                tx_qbar_ = tx_ptr_ = value & ~3u;
            }
            return;
        case kIntrEn:
            intr_mask_ &= ~value;
            update();
            return;
        case kIntrDis:
            intr_mask_ |= value & kIntAll;
            update();
            return;
        case kPhyMaint:
            phy_maint_ = value;
            if (net_ctrl_ & kMgmtPortEn) {
                management(value);
            }
            return;
        case kHashBot:
            hash_bot_ = value;
            return;
        case kHashTop:
            hash_top_ = value;
            return;
        case kNetStatus:
        case kIntrMask:
        case kModuleId:
            return;  // read-only
        default:
            if (at >= kOctetsTxBot && at < 0x1B4) {
                return;  // the statistics are read-only
            }
            other_[at / 4] = value;
            return;
    }
}

void Gem::management(uint32_t value) {
    const bool clause22 = (value & (1u << 30)) != 0;
    const unsigned op = (value >> 28) & 3;
    const unsigned phy = (value >> 23) & 31;
    const unsigned reg = (value >> 18) & 31;
    if (!clause22) {
        sim::model_gap::warn(clause45, "{}: a clause 45 management frame: no PHY answers it", name());
    }
    if (op == 2) {  // read
        uint16_t data = 0xFFFF;
        if (clause22 && mdio_read) {
            data = mdio_read(phy, reg).value_or(0xFFFF);
        }
        phy_maint_ = (value & 0xFFFF0000u) | data;
    } else if (op == 1 && clause22 && mdio_write) {
        mdio_write(phy, reg, static_cast<uint16_t>(value & 0xFFFF));
    }
    raise(gem::kIntMgmtSent);
}

void Gem::transmit() {
    using namespace gem;
    std::vector<uint8_t> frame;
    for (unsigned walked = 0; walked < kMaxDescriptors;) {
        const uint32_t first = tx_ptr_;
        uint32_t first_ctl = 0;
        frame.clear();
        for (bool last = false; !last; ++walked) {
            uint32_t address = 0, ctl = 0;
            if (walked >= kMaxDescriptors || !bus_read(tx_ptr_, 4, &address) || !bus_read(tx_ptr_ + 4, 4, &ctl)) {
                sim::model_gap::warn(bus_error, "{}: a transmit descriptor at 0x{:08x} could not be read", name(),
                                     tx_ptr_);
                tx_status_ |= kHrespNotOk;
                raise(kIntHrespNotOk);
                return;
            }
            if (ctl & kTxUsed) {
                tx_status_ |= kTxUsedBitRead;
                if (!frame.empty() || tx_ptr_ != first) {  // the buffers ran out in the middle of a frame
                    bus_write(first + 4, 4, first_ctl | kTxUsed | kTxDescCorrupt);
                    tx_status_ |= kTxCorrupt;
                    raise(kIntTxCorrupt | kIntTxUsedRead);
                    return;
                }
                raise(kIntTxUsedRead);
                return;
            }
            if (tx_ptr_ == first) {
                first_ctl = ctl;
            }
            for (uint32_t k = 0; k < (ctl & kTxLength); ++k) {
                uint32_t byte = 0;
                bus_read(address + k, 1, &byte);
                frame.push_back(static_cast<uint8_t>(byte));
            }
            last = (ctl & kTxLast) != 0;
            tx_ptr_ = (ctl & kTxWrap) ? tx_qbar_ : tx_ptr_ + 8;
        }
        if ((first_ctl & kTxNoCrc) && frame.size() >= 4) {
            frame.resize(frame.size() - 4);  // the software supplied the FCS; the wire carries it, the tap does not
        }
        if (frame.size() < kMinFrame) {
            frame.resize(kMinFrame, 0);
        }
        bus_write(first + 4, 4, first_ctl | kTxUsed);  // the controller marks the frame's first buffer used
        ++sent_;
        ++frames_tx_;
        octets_tx_ += frame.size() + 4;
        tx_status_ |= kTxComplete;
        raise(kIntTxComplete);
        if (net_ctrl_ & kLoopback) {
            receive(frame);
        } else if (on_transmit) {
            on_transmit(frame);
        }
    }
}

bool Gem::accepted(std::span<const uint8_t> frame, uint32_t* match) const {
    using namespace gem;
    const std::span<const uint8_t, 6> da = frame.first<6>();
    const bool broadcast = da[0] == 0xFF && da[1] == 0xFF && da[2] == 0xFF && da[3] == 0xFF && da[4] == 0xFF &&
                           da[5] == 0xFF;
    bool take = (net_cfg_ & kCopyAll) != 0;
    if (broadcast) {
        *match |= kRxBroadcast;
        take = take || !(net_cfg_ & kNoBroadcast);
    }
    const uint32_t bottom = uint32_t{da[0]} | uint32_t{da[1]} << 8 | uint32_t{da[2]} << 16 | uint32_t{da[3]} << 24;
    const uint32_t top = uint32_t{da[4]} | uint32_t{da[5]} << 8;
    for (uint32_t k = 4; k-- > 0;) {  // the highest-numbered address that matches is the one reported
        if (spec_active_[k] && spec_addr_[2 * k] == bottom && spec_addr_[2 * k + 1] == top) {
            *match |= kRxSpecificMatch | (k << 25);
            take = true;
            break;
        }
    }
    if ((da[0] & 1) && !broadcast && (net_cfg_ & kMultiHash)) {
        const unsigned index = hash_index(da);
        const uint32_t word = index < 32 ? hash_bot_ : hash_top_;
        if ((word >> (index % 32)) & 1) {
            *match |= kRxMulticastHash;
            take = true;
        }
    }
    return take;
}

bool Gem::receive(std::span<const uint8_t> frame) {
    using namespace gem;
    if (!(net_ctrl_ & kRxEn)) {
        return false;
    }
    const size_t max = (net_cfg_ & kRx1536) ? kMaxFrame1536 : kMaxFrame;
    uint32_t match = 0;
    if (frame.size() < 14 || frame.size() > max || !accepted(frame, &match)) {
        if (frame.size() < 14 || frame.size() > max) {
            ++dropped_;
        }
        return false;
    }
    std::vector<uint8_t> data(frame.begin(), frame.end());
    if (data.size() < kMinFrame) {
        data.resize(kMinFrame, 0);
    }
    if (!(net_cfg_ & kFcsRemove)) {
        const uint32_t f = fcs(data);
        for (int k = 0; k < 4; ++k) {
            data.push_back(static_cast<uint8_t>(f >> (8 * k)));
        }
    }
    const uint32_t buffer = ((dma_cfg_ >> 16) & 0xFF) * 64;
    const uint32_t offset = (net_cfg_ >> 14) & 3;
    if (buffer <= offset) {
        sim::model_gap::warn(no_buffer_size, "{}: receive buffer size 0: frames are dropped", name());
        ++dropped_;
        return false;
    }

    // every buffer the frame needs must be free, or none is touched
    struct Slot {
        uint32_t at, address;
    };
    std::vector<Slot> slots;
    uint32_t at = rx_ptr_;
    for (size_t placed = 0; placed < data.size();) {
        uint32_t word0 = 0;
        if (slots.size() >= kMaxDescriptors || !bus_read(at, 4, &word0) || (word0 & kRxOwned)) {
            rx_status_ |= kBufferNotAvailable;
            raise(kIntRxUsedRead);
            ++dropped_;
            return false;
        }
        slots.push_back({at, word0});
        placed += slots.size() == 1 ? buffer - offset : buffer;
        at = (word0 & kRxWrap) ? rx_qbar_ : at + 8;
    }
    size_t placed = 0;
    for (size_t k = 0; k < slots.size(); ++k) {
        const uint32_t start = (slots[k].address & ~3u) + (k == 0 ? offset : 0);
        const size_t room = k == 0 ? buffer - offset : buffer;
        const size_t n = std::min(room, data.size() - placed);
        for (size_t j = 0; j < n; ++j) {
            bus_write(start + static_cast<uint32_t>(j), 1, data[placed + j]);
        }
        placed += n;
        uint32_t status = k == 0 ? kRxSof : 0;
        if (k + 1 == slots.size()) {
            status |= kRxEof | match | static_cast<uint32_t>(data.size() & 0x1FFF);
        }
        bus_write(slots[k].at + 4, 4, status);
        bus_write(slots[k].at, 4, slots[k].address | kRxOwned);
    }
    rx_ptr_ = at;
    ++received_;
    ++frames_rx_;
    octets_rx_ += data.size();
    rx_status_ |= kFrameReceived;
    raise(kIntRxComplete);
    return true;
}

void Gem::raise(uint32_t bits) {
    intr_status_ |= bits;
    update();
}

void Gem::update() {
    const bool level = (intr_status_ & ~intr_mask_) != 0;
    if (level != level_) {
        level_ = level;
        irq.set(level, host ? host->now() : 0);
    }
}

void Gem::reset() {
    net_ctrl_ = tx_status_ = rx_status_ = rx_qbar_ = tx_qbar_ = rx_ptr_ = tx_ptr_ = 0;
    net_cfg_ = 0x00080000;
    dma_cfg_ = 0x00020784;
    intr_status_ = phy_maint_ = hash_bot_ = hash_top_ = 0;
    intr_mask_ = gem::kIntAll;  // every interrupt masked
    spec_addr_ = {};
    spec_active_ = {};
    other_ = {};
    octets_tx_ = frames_tx_ = octets_rx_ = frames_rx_ = 0;
    if (level_) {
        level_ = false;
        irq.set(false, host ? host->now() : 0);
    }
}

void Gem::save(std::vector<uint8_t>& out) const {
    for (uint32_t v : {net_ctrl_, net_cfg_, dma_cfg_, tx_status_, rx_status_, rx_qbar_, tx_qbar_, rx_ptr_, tx_ptr_,
                       intr_status_, intr_mask_, phy_maint_, hash_bot_, hash_top_}) {
        common::put_value(out, v);
    }
    for (uint32_t v : spec_addr_) {
        common::put_value(out, v);
    }
    for (bool a : spec_active_) {
        common::put_value(out, a);
    }
    for (uint32_t v : other_) {
        common::put_value(out, v);
    }
    for (uint64_t v : {octets_tx_, frames_tx_, octets_rx_, frames_rx_, sent_, received_, dropped_}) {
        common::put_value(out, v);
    }
    common::put_value(out, level_);
}

void Gem::load(const uint8_t*& in) {
    for (uint32_t* v : {&net_ctrl_, &net_cfg_, &dma_cfg_, &tx_status_, &rx_status_, &rx_qbar_, &tx_qbar_, &rx_ptr_,
                        &tx_ptr_, &intr_status_, &intr_mask_, &phy_maint_, &hash_bot_, &hash_top_}) {
        common::get_value(in, *v);
    }
    for (uint32_t& v : spec_addr_) {
        common::get_value(in, v);
    }
    for (bool& a : spec_active_) {
        common::get_value(in, a);
    }
    for (uint32_t& v : other_) {
        common::get_value(in, v);
    }
    for (uint64_t* v : {&octets_tx_, &frames_tx_, &octets_rx_, &frames_rx_, &sent_, &received_, &dropped_}) {
        common::get_value(in, *v);
    }
    common::get_value(in, level_);
}

}  // namespace sim::zynq7000
