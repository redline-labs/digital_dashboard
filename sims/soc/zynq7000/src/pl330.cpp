#include "zynq7000/pl330.h"

#include "common/model_gap.h"
#include "common/registers.h"
#include "common/snapshot_io.h"

namespace sim::zynq7000 {

namespace {

using Word = common::RegisterFile<std::endian::little>;

sim::model_gap::Once<1> channel_fault;

// FTR causes
constexpr uint32_t kUndefinedInstruction = 1u << 0, kOperandInvalid = 1u << 1, kPeripheral = 1u << 6;
constexpr uint32_t kInstructionFetch = 1u << 16;
// a program that loops this long without ending is taken as runaway rather than run for ever on one register write
constexpr unsigned kMaxInstructions = 1u << 24;

// CCR fields
unsigned src_size(uint32_t ccr) {
    return 1u << ((ccr >> 1) & 7);
}
unsigned src_len(uint32_t ccr) {
    return ((ccr >> 4) & 0xF) + 1;
}
bool src_inc(uint32_t ccr) {
    return (ccr & 1) != 0;
}
unsigned dst_size(uint32_t ccr) {
    return 1u << ((ccr >> 15) & 7);
}
unsigned dst_len(uint32_t ccr) {
    return ((ccr >> 18) & 0xF) + 1;
}
bool dst_inc(uint32_t ccr) {
    return (ccr & (1u << 14)) != 0;
}

// The PL330 TRM's configuration for the Zynq's instance (UG585 table 9-2): 8 channels, 4 peripheral requests, 16
// events, a 64-bit data bus.
constexpr uint32_t kCr0 = (15u << 17) | (3u << 12) | (7u << 4) | 1u;
constexpr uint32_t kCrd = (8u << 20) | (8u << 16) | (8u << 12) | (8u << 8) | (8u << 4) | 3u;
constexpr std::array<uint32_t, 8> kIds = {0x30, 0x13, 0x24, 0x00, 0x0D, 0xF0, 0x05, 0xB1};  // periph and PrimeCell

}  // namespace

Pl330::Pl330() : MmioDevice("dmac") {
    reset();
}

uint32_t Pl330::read_word(uint32_t offset) const {
    if (offset >= 0x100 && offset < 0x100 + kChannels * 8) {  // CSR, CPC
        const Channel& c = ch_[(offset - 0x100) / 8];
        return (offset & 4) ? c.pc : (static_cast<uint32_t>(c.status) | (uint32_t{c.wait_event} << 4));
    }
    if (offset >= 0x400 && offset < 0x400 + kChannels * 0x20) {  // SAR, DAR, CCR, LC0, LC1
        const Channel& c = ch_[(offset - 0x400) / 0x20];
        switch (offset & 0x1F) {
            case 0x00:
                return c.sar;
            case 0x04:
                return c.dar;
            case 0x08:
                return c.ccr;
            case 0x0C:
                return c.lc[0];
            case 0x10:
                return c.lc[1];
            default:
                return 0;
        }
    }
    if (offset >= 0x40 && offset < 0x40 + kChannels * 4) {  // FTR
        return ch_[(offset - 0x40) / 4].fault;
    }
    if (offset >= 0xFE0) {
        return kIds[(offset - 0xFE0) / 4];
    }
    switch (offset) {
        case 0x000:  // DSR: the manager is stopped
        case 0x004:  // DPC
        case 0x030:  // FSRD: the manager has not faulted
        case 0x038:  // FTRD
        case 0xD00:  // DBGSTATUS: idle -- a debug instruction completes at once
            return 0;
        case 0x020:
            return inten_;
        case 0x024:
            return event_ris_;
        case 0x028:
            return event_ris_ & inten_;
        case 0x034: {  // FSRC
            uint32_t v = 0;
            for (unsigned n = 0; n < kChannels; ++n) {
                v |= (ch_[n].status == Status::Faulting ? 1u : 0u) << n;
            }
            return v;
        }
        case 0xD08:
            return dbg_inst0_;
        case 0xD0C:
            return dbg_inst1_;
        case 0xE00:
            return kCr0;
        case 0xE14:
            return kCrd;
        default:
            return 0;
    }
}

uint32_t Pl330::read(uint32_t offset, unsigned size) {
    return Word::slice(read_word(offset & 0xFFCu), offset, size);
}

void Pl330::write(uint32_t offset, unsigned size, uint32_t value) {
    const uint32_t at = offset & 0xFFCu;
    value = Word::merge(size == 4 ? 0 : read_word(at), offset, size, value);
    switch (at) {
        case 0x020:
            inten_ = value;
            break;
        case 0x02C:  // INTCLR
            event_ris_ &= ~(value & inten_);
            break;
        case 0xD04:  // DBGCMD: 0 runs the instruction in DBGINST0/1
            if ((value & 3) == 0) {
                debug_command();
            }
            break;
        case 0xD08:
            dbg_inst0_ = value;
            break;
        case 0xD0C:
            dbg_inst1_ = value;
            break;
        default:
            break;  // read-only, or configuration that changes nothing here
    }
    update();
}

void Pl330::debug_command() {
    // DBGINST0: [0] the thread (0 the manager, 1 a channel), [10:8] the channel, [23:16] and [31:24] the instruction's
    // first two bytes; DBGINST1 the other four
    const bool channel_thread = (dbg_inst0_ & 1) != 0;
    const unsigned n = (dbg_inst0_ >> 8) & 7;
    const uint8_t op = static_cast<uint8_t>(dbg_inst0_ >> 16);
    const uint8_t arg = static_cast<uint8_t>(dbg_inst0_ >> 24);
    if (!channel_thread && (op & 0xFD) == 0xA0) {  // DMAGO, from the manager
        Channel& c = ch_[arg & 7];
        if (c.status != Status::Stopped) {
            return;  // the TRM: DMAGO on a channel that is not stopped does nothing
        }
        c = Channel{};
        c.pc = dbg_inst1_;
        c.status = Status::Executing;
        run(arg & 7);
        return;
    }
    if (op == 0x01) {  // DMAKILL
        if (channel_thread) {
            Channel& c = ch_[n];
            c.status = Status::Stopped;
            c.fault = 0;
            c.fifo.clear();
        }
        return;
    }
    if (op == 0x34) {  // DMASEV
        signal(arg >> 3);
        return;
    }
    sim::model_gap::warn(channel_fault, "dmac: debug instruction 0x{:02x} is not modelled", op);
}

bool Pl330::fetch(Channel& c, unsigned length, std::array<uint8_t, 6>& op) {
    for (unsigned k = 0; k < length; ++k) {
        uint32_t v = 0;
        if (!bus_read || !bus_read(c.pc + k, 1, &v)) {
            return false;
        }
        op[k] = static_cast<uint8_t>(v);
    }
    return true;
}

void Pl330::fault(unsigned n, uint32_t cause) {
    Channel& c = ch_[n];
    c.status = Status::Faulting;
    c.fault |= cause;
    sim::model_gap::warn(channel_fault, "dmac: channel {} faulted at 0x{:08x} (FTR 0x{:x})", n, c.pc, c.fault);
}

void Pl330::signal(unsigned event) {
    if (event >= kEvents) {
        return;
    }
    event_ris_ |= 1u << event;
    // a channel waiting for this event goes on
    for (unsigned n = 0; n < kChannels; ++n) {
        Channel& c = ch_[n];
        if (c.status == Status::WaitingForEvent && c.wait_event == event) {
            event_ris_ &= ~(1u << event);
            c.status = Status::Executing;
            run(n);
        }
    }
}

void Pl330::run(unsigned n) {
    Channel& c = ch_[n];
    for (unsigned count = 0; c.status == Status::Executing; ++count) {
        if (count == kMaxInstructions) {
            fault(n, kOperandInvalid);
            return;
        }
        std::array<uint8_t, 6> op{};
        if (!fetch(c, 1, op)) {
            fault(n, kInstructionFetch);
            return;
        }
        const uint8_t b = op[0];
        auto operands = [&](unsigned length) {
            if (!fetch(c, length, op)) {
                fault(n, kInstructionFetch);
                return false;
            }
            return true;
        };
        auto imm32 = [&op] {
            return uint32_t{op[2]} | uint32_t{op[3]} << 8 | uint32_t{op[4]} << 16 | uint32_t{op[5]} << 24;
        };

        if (b == 0x00) {  // DMAEND
            if (!c.fifo.empty()) {
                // data left in the FIFO is the program's mistake; the TRM leaves the channel stopped regardless
                c.fifo.clear();
            }
            c.status = Status::Stopped;
            ++c.pc;
            return;
        }
        if (b == 0x18 || b == 0x12 || b == 0x13) {  // DMANOP, DMARMB, DMAWMB: everything completes at once
            ++c.pc;
            continue;
        }
        if (b == 0xBC) {  // DMAMOV rd, imm32
            if (!operands(6)) {
                return;
            }
            switch (op[1] & 7) {
                case 0:
                    c.sar = imm32();
                    break;
                case 1:
                    c.ccr = imm32();
                    if ((c.ccr >> 28) != 0) {
                        // ES (endian swap) is not modelled
                        sim::model_gap::warn(channel_fault, "dmac: channel {}: endian swap 0x{:x} runs as none", n,
                                             c.ccr >> 28);
                    }
                    break;
                case 2:
                    c.dar = imm32();
                    break;
                default:
                    fault(n, kOperandInvalid);
                    return;
            }
            c.pc += 6;
            continue;
        }
        if ((b & 0xF5) == 0x54) {  // DMAADDH (0x54/0x56) and DMAADNH (0x5C/0x5E)
            if (!operands(3)) {
                return;
            }
            const uint32_t imm = uint32_t{op[1]} | uint32_t{op[2]} << 8;
            const uint32_t add = (b & 0x08) ? (imm | 0xFFFF0000u) : imm;  // ADNH adds a negative halfword
            (b & 0x02 ? c.dar : c.sar) += add;
            c.pc += 3;
            continue;
        }
        if (b == 0x20 || b == 0x22) {  // DMALP lc, iterations - 1
            if (!operands(2)) {
                return;
            }
            c.lc[(b >> 1) & 1] = op[1];
            c.pc += 2;
            continue;
        }
        if ((b & 0xF0) == 0x30 && (b & 0x08) != 0) {  // DMALPEND (finite: nf set), backward jump
            if (!operands(2)) {
                return;
            }
            const unsigned lc = (b >> 2) & 1;
            if ((b & 1) != 0) {
                // conditional on single/burst requests: only peripheral transfers set them
                fault(n, kPeripheral);
                return;
            }
            if (c.lc[lc] != 0) {
                --c.lc[lc];
                c.pc -= op[1];
            } else {
                c.pc += 2;
            }
            continue;
        }
        if (b == 0x04 || b == 0x08 || b == 0x0C) {  // DMALD, DMAST, DMASTZ (unconditional)
            if (b == 0x04) {
                const unsigned size = src_size(c.ccr), beats = src_len(c.ccr);
                uint32_t addr = c.sar;
                for (unsigned k = 0; k < size * beats; ++k) {
                    uint32_t v = 0;
                    if (!bus_read || !bus_read(addr + (src_inc(c.ccr) ? k : k % size), 1, &v)) {
                        fault(n, 1u << 18);  // data read error
                        return;
                    }
                    c.fifo.push_back(static_cast<uint8_t>(v));
                }
                if (src_inc(c.ccr)) {
                    c.sar += size * beats;
                }
            } else {
                const unsigned size = dst_size(c.ccr), beats = dst_len(c.ccr);
                const bool zero = b == 0x0C;
                if (!zero && c.fifo.size() < size * beats) {
                    fault(n, 1u << 12);  // MFIFO error: nothing to store
                    return;
                }
                for (unsigned k = 0; k < size * beats; ++k) {
                    uint8_t v = 0;
                    if (!zero) {
                        v = c.fifo.front();
                        c.fifo.pop_front();
                    }
                    if (!bus_write || !bus_write(c.dar + (dst_inc(c.ccr) ? k : k % size), 1, v)) {
                        fault(n, 1u << 17);  // data write error
                        return;
                    }
                }
                bytes_moved_ += size * beats;
                if (dst_inc(c.ccr)) {
                    c.dar += size * beats;
                }
            }
            ++c.pc;
            continue;
        }
        if (b == 0x34) {  // DMASEV event
            if (!operands(2)) {
                return;
            }
            c.pc += 2;
            signal(op[1] >> 3);
            continue;
        }
        if (b == 0x36) {  // DMAWFE event
            if (!operands(2)) {
                return;
            }
            const unsigned event = op[1] >> 3;
            c.pc += 2;
            if (event_ris_ & (1u << event) & ~inten_) {
                event_ris_ &= ~(1u << event);  // already signalled
                continue;
            }
            c.wait_event = static_cast<uint8_t>(event);
            c.status = Status::WaitingForEvent;
            return;
        }
        if (b == 0x35 || (b & 0xFC) == 0x30 || b == 0x25 || b == 0x27 || b == 0x29 || b == 0x2B) {
            fault(n, kPeripheral);  // DMAFLUSHP, DMAWFP, DMALDP, DMASTP: the peripheral interface is not modelled
            return;
        }
        fault(n, kUndefinedInstruction);
        return;
    }
}

void Pl330::update() {
    const uint64_t t = host ? host->now() : 0;
    for (unsigned k = 0; k < kIrqs; ++k) {
        const bool level = ((event_ris_ & inten_) >> k & 1) != 0;
        if (level != level_[k]) {
            level_[k] = level;
            irq[k].set(level, t);
        }
    }
    bool faulting = false;
    for (const Channel& c : ch_) {
        faulting = faulting || c.status == Status::Faulting;
    }
    if (faulting != abort_level_) {
        abort_level_ = faulting;
        abort_irq.set(faulting, t);
    }
}

void Pl330::reset() {
    ch_ = {};
    inten_ = 0;
    event_ris_ = 0;
    dbg_inst0_ = 0;
    dbg_inst1_ = 0;
    bytes_moved_ = 0;
    update();
}

void Pl330::save(std::vector<uint8_t>& out) const {
    for (const Channel& c : ch_) {
        for (uint32_t v : {c.sar, c.dar, c.ccr, c.pc, c.lc[0], c.lc[1], c.fault}) {
            common::put_value(out, v);
        }
        common::put_value(out, static_cast<uint8_t>(c.status));
        common::put_value(out, c.wait_event);
        common::put_value(out, static_cast<uint64_t>(c.fifo.size()));
        for (uint8_t b : c.fifo) {
            out.push_back(b);
        }
    }
    for (uint32_t v : {inten_, event_ris_, dbg_inst0_, dbg_inst1_}) {
        common::put_value(out, v);
    }
    common::put_value(out, bytes_moved_);
    for (bool l : level_) {
        common::put_value(out, l);
    }
    common::put_value(out, abort_level_);
}

void Pl330::load(const uint8_t*& in) {
    for (Channel& c : ch_) {
        for (uint32_t* v : {&c.sar, &c.dar, &c.ccr, &c.pc, &c.lc[0], &c.lc[1], &c.fault}) {
            common::get_value(in, *v);
        }
        uint8_t status = 0;
        common::get_value(in, status);
        c.status = static_cast<Status>(status);
        common::get_value(in, c.wait_event);
        uint64_t n = 0;
        common::get_value(in, n);
        c.fifo.assign(in, in + n);
        in += n;
    }
    for (uint32_t* v : {&inten_, &event_ris_, &dbg_inst0_, &dbg_inst1_}) {
        common::get_value(in, *v);
    }
    common::get_value(in, bytes_moved_);
    for (bool& l : level_) {
        common::get_value(in, l);
    }
    common::get_value(in, abort_level_);
}

}  // namespace sim::zynq7000
