// A USIC channel, as an asynchronous serial port (ASC) or a synchronous master (SSC), at the level of the data word: a
// word written to TBUF goes to the shifter when that is free, takes its bits' time on the line, and the word received
// arrives with it (SSC) or whenever the other side sent one (ASC).
//
// The FIFO, IIC, IIS, slave mode, and what a line can do wrong (parity, framing, noise) are not modelled. Chip selects
// are the board's: it sees the port pins, or MSLS through on_frame.
#pragma once

#include <array>
#include <deque>
#include <functional>

#include "c166/machine.h"
#include "common/spi_bus.h"

namespace sim::xc2300d {

class UsicChannel final : public c166::Device {
   public:
    UsicChannel(std::string name, uint32_t base, unsigned first_node);

    // What is on the other end. An SSC word goes to `target`, high byte first when MSBs are; without one the line reads 1.
    common::SpiTarget* target = nullptr;
    // Every word sent, once its last bit is out.
    std::function<void(uint16_t word, uint64_t now)> on_word;

    // The other side sends a word to an asynchronous channel: back to back with the ones before it, at this channel's rate.
    void feed(uint16_t word);
    bool fed() const {
        return !line_.empty();
    }
    // Bits a second; 0 while the channel has no protocol selected.
    double bit_rate() const;

    uint64_t next_event() const override {
        return std::min(shifted_, arrives_);
    }
    void sync(uint64_t now) override;
    void attach(c166::Machine& machine) override;
    void reset() override;
    uint16_t read(uint32_t address) override;
    uint16_t peek(uint32_t address) override;
    void write(uint32_t address, uint16_t value, uint16_t mask) override;
    void save(std::vector<uint8_t>& out) const override;
    void load(const uint8_t*& in) override;

   private:
    enum class Protocol : uint8_t { None, Ssc, Asc };
    Protocol protocol() const;
    uint16_t at(uint32_t offset) const {
        return reg(base_ + offset);
    }
    uint64_t word_cycles() const;
    void start(uint64_t now);
    void flag(unsigned bit, unsigned enable, unsigned pointer);
    void receive(uint16_t word, bool first_of_frame);
    void show_buffer();

    uint32_t base_;
    unsigned first_node_;

    uint64_t shifted_ = kNever;  // the word in the shifter is out
    uint16_t shifting_ = 0;
    unsigned frame_bits_ = 0;  // of the current SSC frame, sent before this word
    std::array<uint16_t, 2> received_{};
    uint8_t received_count_ = 0;
    std::deque<uint16_t> line_;
    uint64_t arrives_ = kNever;
    uint64_t line_free_ = 0;
};

}  // namespace sim::xc2300d
