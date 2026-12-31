// A CPU12 program for the decompiler: what an image has. The rest of memory is known only when it runs.
#pragma once

#include <array>
#include <bitset>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "decompile/decompiler.h"
#include "hcs12/routines.h"

namespace sim::hcs12 {

class Program final : public decompile::Program {
   public:
    // `image` as the CPU sees it from `base` on. Throws std::invalid_argument if that goes past $FFFF.
    Program(const decompile::Language& language, uint16_t base, std::span<const uint8_t> image);

    const decompile::Language& language() const override {
        return language_;
    }
    bool read(uint32_t address, std::span<uint8_t> out) const override;
    Instruction instruction(uint32_t address) override;
    std::unique_ptr<decompile::Program> clone() const override { return std::make_unique<Program>(*this); }

   private:
    static constexpr uint32_t kSize = 0x10000;

    bool is_known(uint32_t address, uint32_t size) const;
    // Nothing where the image has not all of it.
    std::optional<Insn> insn_at(uint32_t address) const;
    // What a call of the function there is, if it is the compiler's.
    struct Known {
        const Routine* routine = nullptr;
        bool switches = false;
    };
    const Known& known_at(uint16_t function);

    const decompile::Language& language_;
    std::array<uint8_t, kSize> bytes_{};
    std::bitset<kSize> known_;
    std::map<uint16_t, Known> routines_;
};

// Where the vectors from `first` to $FFFE go, each once: the functions that the hardware calls.
std::vector<uint32_t> vector_targets(const Program& program, uint16_t first);

}  // namespace sim::hcs12
