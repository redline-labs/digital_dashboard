// The device configuration interface (UG585 v1.7 chapter 6.4, registers in appendix B.16), as far as configuring
// the PL through the PCAP.
//
// There is no PL to configure, so the PL is a state, not fabric. PCFG_PROG_B low resets it (INIT and DONE low);
// raised, its housecleaning completes at once (INIT high). A DMA command is queued by writing DMA_DEST_LEN, after
// the source and destination; it takes its length at the PCAP's 400 MB/s, then sets DMA_DONE and D_P_DONE. A
// transfer to the PCAP (destination 0xFFFFFFFF) whose source address has the "last" flag (low bits 01) completes the
// configuration: DONE rises. What was sent is counted, not interpreted -- whatever the bitstream would have built,
// the board models it (or stubs it) at the PL's addresses. Readback from the PCAP and encrypted bitstreams are not
// modelled (logged once).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "common/irq_line.h"
#include "common/mmio.h"

namespace sim::zynq7000 {

class Devcfg final : public common::MmioDevice {
   public:
    Devcfg();

    common::IrqLine irq;

    bool pl_configured() const {
        return done_;
    }
    uint64_t bitstream_bytes() const {
        return sent_;
    }

    uint32_t read(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    uint64_t next_event() const override {
        return dma_done_at_;
    }
    void sync(uint64_t now) override;
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    uint32_t read_word(uint32_t offset) const;
    uint32_t status() const;
    void raise(uint32_t bits);
    void update();
    uint64_t now() const {
        return host ? host->now() : 0;
    }

    uint32_t ctrl_ = 0, lock_ = 0, cfg_ = 0, int_sts_ = 0, int_mask_ = 0, dma_src_ = 0, dma_dst_ = 0, dma_src_len_ = 0,
             dma_dst_len_ = 0, multiboot_ = 0, mctrl_ = 0;
    std::vector<uint32_t> other_ = std::vector<uint32_t>(0x400, 0);  // everything else, as storage
    bool init_ = false, done_ = false;
    uint64_t sent_ = 0;
    uint64_t dma_done_at_ = kNever;
    uint32_t dma_pending_src_ = 0, dma_pending_dst_ = 0, dma_pending_len_ = 0;
    bool level_ = false;
};

}  // namespace sim::zynq7000
