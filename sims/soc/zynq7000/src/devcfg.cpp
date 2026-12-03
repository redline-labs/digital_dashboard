#include "zynq7000/devcfg.h"

#include <algorithm>
#include <bit>

#include "common/model_gap.h"
#include "common/registers.h"
#include "common/snapshot_io.h"

namespace sim::zynq7000 {

namespace {

using Word = common::RegisterFile<std::endian::little>;

sim::model_gap::Once<1> readback;
sim::model_gap::Once<1> encrypted;
sim::model_gap::Once<1> configured;

constexpr uint32_t kCtrl = 0x000, kLock = 0x004, kCfg = 0x008, kIntSts = 0x00C, kIntMask = 0x010, kStatus = 0x014,
                   kDmaSrc = 0x018, kDmaDst = 0x01C, kDmaSrcLen = 0x020, kDmaDstLen = 0x024, kMultiboot = 0x02C,
                   kMctrl = 0x080;
constexpr uint32_t kProgB = 1u << 30;
constexpr uint32_t kAesEnable = 7u << 9;
// INT_STS
constexpr uint32_t kIntInitNegative = 1u << 0, kIntInitPositive = 1u << 1, kIntDone = 1u << 2,
                   kIntDmaPcapDone = 1u << 12, kIntDmaDone = 1u << 13;
// STATUS
constexpr uint32_t kStatusInit = 1u << 4, kStatusCfgResetB = 1u << 5, kStatusGtsUsrB = 1u << 11,
                   kStatusQueueEmpty = 1u << 30;
constexpr uint32_t kPcap = 0xFFFFFFFF;
constexpr uint64_t kPcapBytesPerSecond = 400'000'000;

}  // namespace

Devcfg::Devcfg() : MmioDevice("devcfg", common::Timing::Timed) {
    reset();
}

uint32_t Devcfg::status() const {
    uint32_t s = kStatusCfgResetB | kStatusGtsUsrB;
    if (dma_done_at_ == kNever) s |= kStatusQueueEmpty;
    if (init_) s |= kStatusInit;
    return s;
}

uint32_t Devcfg::read_word(uint32_t offset) const {
    switch (offset) {
        case kCtrl:
            return ctrl_;
        case kLock:
            return lock_;
        case kCfg:
            return cfg_;
        case kIntSts:
            return int_sts_;
        case kIntMask:
            return int_mask_;
        case kStatus:
            return status();
        case kDmaSrc:
            return dma_src_;
        case kDmaDst:
            return dma_dst_;
        case kDmaSrcLen:
            return dma_src_len_;
        case kDmaDstLen:
            return dma_dst_len_;
        case kMultiboot:
            return multiboot_;
        case kMctrl:
            return mctrl_ | (done_ ? 0x100u : 0u);  // PCFG_POR_B: the PL is powered
        default:
            return offset / 4 < other_.size() ? other_[offset / 4] : 0;
    }
}

uint32_t Devcfg::read(uint32_t offset, unsigned size) {
    return Word::slice(read_word(offset & ~3u), offset, size);
}

void Devcfg::raise(uint32_t bits) {
    int_sts_ |= bits;
}

void Devcfg::update() {
    const bool level = (int_sts_ & ~int_mask_) != 0;
    if (level != level_) {
        level_ = level;
        irq.set(level, now());
    }
}

void Devcfg::write(uint32_t offset, unsigned size, uint32_t value) {
    const uint32_t at = offset & ~3u;
    value = Word::merge(size == 4 ? 0 : read_word(at), offset, size, value);
    switch (at) {
        case kCtrl: {
            const bool was = (ctrl_ & kProgB) != 0, is = (value & kProgB) != 0;
            ctrl_ = value;
            if (was && !is) {  // the PL is reset
                if (init_) raise(kIntInitNegative);
                init_ = false;
                done_ = false;
            } else if (!was && is) {  // housecleaning done at once
                if (!init_) raise(kIntInitPositive);
                init_ = true;
            }
            if ((value & kAesEnable) != 0) {
                sim::model_gap::warn(encrypted, "devcfg: AES decryption enabled: an encrypted bitstream is counted, "
                                                "not decrypted");
            }
            break;
        }
        case kLock:
            lock_ |= value & 0x1F;  // sticky until reset
            break;
        case kCfg:
            cfg_ = value;
            break;
        case kIntSts:
            int_sts_ &= ~value;
            break;
        case kIntMask:
            int_mask_ = value;
            break;
        case kDmaSrc:
            dma_src_ = value;
            break;
        case kDmaDst:
            dma_dst_ = value;
            break;
        case kDmaSrcLen:
            dma_src_len_ = value & 0x7FFFFFF;
            break;
        case kDmaDstLen: {
            dma_dst_len_ = value & 0x7FFFFFF;
            if (dma_src_ == kPcap) {
                sim::model_gap::warn(readback, "devcfg: readback from the PCAP is not modelled (completes empty)");
            }
            // one command at a time: a second queued behind a running one waits for it in real hardware; here the
            // running one completes first (the queue is never seen non-empty for long)
            if (dma_done_at_ != kNever) sync(dma_done_at_);
            dma_pending_src_ = dma_src_;
            dma_pending_dst_ = dma_dst_;
            dma_pending_len_ = std::max(dma_src_len_, dma_dst_len_);
            const uint64_t bytes = uint64_t(dma_pending_len_) * 4;
            const uint64_t hz = host ? host->hz() : 0;
            dma_done_at_ = now() + std::max<uint64_t>(1, hz ? bytes * hz / kPcapBytesPerSecond : 1);
            if (host) host->reschedule(dma_done_at_);
            break;
        }
        case kMultiboot:
            multiboot_ = value;
            break;
        case kMctrl:
            mctrl_ = value & ~0x100u;
            break;
        default:
            if (at / 4 < other_.size()) other_[at / 4] = value;
            break;
    }
    update();
}

void Devcfg::sync(uint64_t t) {
    if (dma_done_at_ > t) {
        return;
    }
    dma_done_at_ = kNever;
    raise(kIntDmaDone | kIntDmaPcapDone);
    if (dma_pending_dst_ == kPcap && init_) {
        sent_ += uint64_t(dma_pending_len_) * 4;
        if ((dma_pending_src_ & 3) == 1 && !done_) {
            done_ = true;
            raise(kIntDone);
            sim::model_gap::warn(configured, "devcfg: PL configured ({} bytes through the PCAP); the fabric is "
                                             "whatever the board models at the PL's addresses",
                                 sent_);
        }
    }
    update();
}

void Devcfg::reset() {
    ctrl_ = 0x0C006000;
    lock_ = 0;
    cfg_ = 0x508;
    int_sts_ = 0;
    int_mask_ = 0xFFFFFFFF;
    dma_src_ = dma_dst_ = dma_src_len_ = dma_dst_len_ = 0;
    multiboot_ = 0;
    mctrl_ = 0;
    std::fill(other_.begin(), other_.end(), 0u);
    init_ = done_ = false;
    sent_ = 0;
    dma_done_at_ = kNever;
    dma_pending_src_ = dma_pending_dst_ = dma_pending_len_ = 0;
    level_ = false;
}

void Devcfg::save(std::vector<uint8_t>& out) const {
    for (uint32_t v : {ctrl_, lock_, cfg_, int_sts_, int_mask_, dma_src_, dma_dst_, dma_src_len_, dma_dst_len_,
                       multiboot_, mctrl_, dma_pending_src_, dma_pending_dst_, dma_pending_len_}) {
        common::put_value(out, v);
    }
    for (uint32_t v : other_) common::put_value(out, v);
    common::put_value(out, init_);
    common::put_value(out, done_);
    common::put_value(out, sent_);
    common::put_value(out, dma_done_at_);
    common::put_value(out, level_);
}

void Devcfg::load(const uint8_t*& in) {
    for (uint32_t* v : {&ctrl_, &lock_, &cfg_, &int_sts_, &int_mask_, &dma_src_, &dma_dst_, &dma_src_len_,
                        &dma_dst_len_, &multiboot_, &mctrl_, &dma_pending_src_, &dma_pending_dst_, &dma_pending_len_}) {
        common::get_value(in, *v);
    }
    for (uint32_t& v : other_) common::get_value(in, v);
    common::get_value(in, init_);
    common::get_value(in, done_);
    common::get_value(in, sent_);
    common::get_value(in, dma_done_at_);
    common::get_value(in, level_);
}

}  // namespace sim::zynq7000
