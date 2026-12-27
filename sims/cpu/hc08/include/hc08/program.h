// A CPU08 program for the decompiler: what an image has. The rest of memory is known only when it runs.
#pragma once

#include <array>
#include <bitset>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <vector>

#include "decompile/decompiler.h"
#include "hc08/image.h"

namespace sim::hc08 {

class Program final : public decompile::Program {
   public:
    Program(const decompile::Language& language, const Image& image);

    const decompile::Language& language() const override {
        return language_;
    }
    bool read(uint32_t address, std::span<uint8_t> out) const override;
    Instruction instruction(uint32_t address) override;
    std::unique_ptr<decompile::Program> clone() const override { return std::make_unique<Program>(*this); }

   private:
    static constexpr uint32_t kSize = 0x10000;

    uint8_t fetch(uint16_t address) const { return bytes_.at(address); }
    bool is_known(uint32_t address, uint32_t size) const;
    // Whether the function there goes on at the A-th address of the table behind the call: how a compiler does a switch.
    // It is run to see.
    bool jumps_by_table(uint16_t function);

    const decompile::Language& language_;
    std::array<uint8_t, kSize> bytes_{};
    std::bitset<kSize> known_;
    std::map<uint16_t, bool> by_table_;
};

// Where the `count` JMPs of a table that vectors point into go, each once: the functions that the hardware calls.
std::vector<uint32_t> jump_targets(const Program& program, uint16_t table, unsigned count);

}  // namespace sim::hc08
