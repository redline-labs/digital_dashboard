// The Zynq's DMA controller, an ARM PL330 (UG585 v1.7 chapter 9; the program's encoding is the PL330 TRM's, DDI0424),
// as far as memory-to-memory programs go: a channel is started through the debug registers with DMAGO and its program
// runs to DMAEND at once -- the moves, loads and stores, both loop counters, the address adds, the barriers and
// DMASEV. An event whose interrupt is enabled raises its line (events 0-3 on GIC 46-49, 4-7 on 72-75); one that is
// not is kept for DMAWFE.
//
// Not modelled: the manager thread's own program, the peripheral request interface (DMAWFP, DMALDP, DMASTP, DMAFLUSHP
// fault the channel), burst timing, endian swapping and the security checks. A channel that faults stops with FTR's
// cause and raises the abort line (GIC 45); the first fault is logged.
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <vector>

#include "common/irq_line.h"
#include "common/mmio.h"

namespace sim::zynq7000 {

class Pl330 final : public common::MmioDevice {
   public:
    static constexpr unsigned kChannels = 8, kEvents = 16, kIrqs = 8;

    Pl330();

    // The bus the channels master: physical addresses. False if nothing answers there.
    std::function<bool(uint32_t pa, unsigned size, uint32_t* value)> bus_read;
    std::function<bool(uint32_t pa, unsigned size, uint32_t value)> bus_write;

    std::array<common::IrqLine, kIrqs> irq;  // events 0-7
    common::IrqLine abort_irq;

    uint32_t read(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    void reset() override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

    uint64_t bytes_moved() const {
        return bytes_moved_;
    }

    // Channel status (CSR's low bits)
    enum class Status : uint8_t { Stopped = 0, Executing = 1, WaitingForEvent = 4, Faulting = 15 };

   private:
    struct Channel {
        uint32_t sar = 0, dar = 0, ccr = 0, pc = 0;
        std::array<uint32_t, 2> lc{};
        Status status = Status::Stopped;
        uint32_t fault = 0;  // FTR
        uint8_t wait_event = 0;
        std::deque<uint8_t> fifo;
    };

    uint32_t read_word(uint32_t offset) const;
    void debug_command();
    void run(unsigned n);
    bool fetch(Channel& c, unsigned length, std::array<uint8_t, 6>& op);
    void fault(unsigned n, uint32_t cause);
    void signal(unsigned event);
    void update();

    std::array<Channel, kChannels> ch_{};
    uint32_t inten_ = 0, event_ris_ = 0;  // INTEN; events raised (as interrupts, or waiting for DMAWFE)
    uint32_t dbg_inst0_ = 0, dbg_inst1_ = 0;
    uint64_t bytes_moved_ = 0;
    std::array<bool, kIrqs> level_{};
    bool abort_level_ = false;
};

}  // namespace sim::zynq7000
