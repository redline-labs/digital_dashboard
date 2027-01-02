// The queued SPI: 32 frames from a transmit RAM, each to the chip its command names, the replies into a receive RAM.
//
//   +0x00 module control   bit 15 runs the module; bit 14 reads 1
//   +0x02 baud             low byte: the divisor
//   +0x04 DSCKL, +0x06 DTL the delays a command can ask for
//   +0x08 queue control    bit 15 starts the queue and reads 0; bit 9 is set with it, its function is not known
//   +0x0C queue pointers   12:8 the first entry, 4:0 the last
//   +0x10 status           15:12 state, 9 done, 8 a frame has ended, 4:0 the last entry that has; 1 clears bits 9 and 8
//   +0x400 transmit RAM, +0x440 receive RAM (16 bits an entry), +0x480 command RAM (32 bits)
//
// The frames are exchanged when the queue starts; the status shows each as done when its time on the wire has passed.
// It raises no interrupt.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <vector>

#include "mcore/device.h"
#include "sc560002/spi_chip.h"

namespace sim::sc560002 {

class Qspi : public mcore::Device {
   public:
    static constexpr mcore::DeviceRegister kRegisters[] = {
        {"QUEUE_CTL", 0x08, 2},     {"QUEUE_END", 0x0C, 2},     {"STATUS", 0x10, 2},
        {"TXRAM", 0x400, 2, 32, 2}, {"RXRAM", 0x440, 2, 32, 2}, {"CMDRAM", 0x480, 4, 32, 4},
    };
    std::span<const mcore::DeviceRegister> registers() const override {
        return kRegisters;
    }
    static mcore::Placement placement(uint32_t base) {
        return {.base = base, .size = 0x1'0000};
    }

    Qspi() : mcore::Device("qspi") {
    }

    // When a chip's select is released, on a queue of two frames or more whose first is the chip's.
    enum class SelectRelease : uint8_t {
        AfterItsFrames,
        // By the second read of the status after the first frame's end; done does not show before it. For a chip that
        // has to see what the program does between two frames of a queue, which the model exchanges at once.
        WhenDoneIsRead,
    };
    // `select_mask` is the select pins that are asserted for it, a 1 for each.
    void attach(uint8_t select_mask, std::shared_ptr<SpiSlave> chip,
                SelectRelease release = SelectRelease::AfterItsFrames) {
        chips_.push_back({select_mask, release, std::move(chip)});
    }
    SpiSlave* dev(uint8_t select_mask) const;
    // On the words the chip there returns; an empty one removes it.
    void set_tap(uint8_t select_mask, SpiTap tap);

    // A select is still asserted, until the status is read (SelectRelease::WhenDoneIsRead).
    bool select_held() const {
        return held_select_ != 0;
    }

    // Frames sent for each select mask, a chip there or not. A count for reports, not in a snapshot.
    std::map<uint8_t, uint64_t> frames;
    // Every transaction: the words out and in.
    std::function<void(uint8_t select_mask, const std::vector<uint16_t>& tx, const std::vector<uint16_t>& rx)>
        on_transaction;

    void reset() override;  // releases a held select
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;
    uint32_t read(uint32_t offset, unsigned size) override;
    void write(uint32_t offset, unsigned size, uint32_t value) override;
    // Only the queue control: a start reaches the chips.
    bool write_reaches_other_devices(uint32_t offset) const override;
    // The status, which programs poll for the queue's end.
    uint64_t read_stable_until(uint32_t offset, unsigned size) const override;

   private:
    static constexpr uint32_t kRegisterFileSize = 0x500;
    static constexpr uint32_t kEntries = 32;

    struct Chip {
        uint8_t select_mask;
        SelectRelease release;
        std::shared_ptr<SpiSlave> chip;
    };
    // The chip selected now, and what has been exchanged with it.
    struct Selection {
        uint8_t mask = 0;
        SpiSlave* chip = nullptr;
        std::vector<uint16_t> out{};
        std::vector<uint16_t> in{};
    };

    const Chip* chip_at(uint8_t select_mask) const;
    uint64_t now() const;
    bool running() const {
        return done_at_ != 0;
    }
    bool module_runs() const;
    // the module runs and bit 9 of the queue control is set
    bool armed() const;
    void update_status();
    void write_status(uint32_t offset, unsigned size, uint32_t value);
    void store(uint32_t offset, unsigned size, uint32_t value);
    void write_queue_control();
    bool start_is_refused() const;
    void run_queue();
    uint16_t exchange(Selection& selection, uint16_t word, unsigned bits);
    void release(Selection& selection, uint64_t rises_at, bool hold);
    void release_held_select();

    mcore::RegisterBytes registers_{kRegisterFileSize};
    // of a queue that holds its select: the reads of the status from its first frame's end on until it can be done
    uint32_t reads_until_done_ = 0;
    // the queue in progress: when each of its frames ends, how many there are, how many the status has shown, and when
    // the last one ends (0: no queue)
    std::array<uint64_t, kEntries> frame_ends_{};
    uint8_t frame_count_ = 0;
    uint8_t frames_ended_ = 0;
    uint64_t done_at_ = 0;
    uint8_t held_select_ = 0;  // the mask of a select whose chip has not seen end() yet
    bool held_past_queue_ = false;  // its queue's last entry keeps it, until the next queue
    std::vector<Chip> chips_;
    std::map<uint8_t, SpiTap> taps_;
};

}  // namespace sim::sc560002
