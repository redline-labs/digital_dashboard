// An AVR program for the decompiler.
#pragma once

#include <memory>
#include <span>
#include <vector>

#include "avr/core.h"
#include "avr/interp.h"
#include "decompile/decompiler.h"

namespace sim::avr {

class Program final : public decompile::Program {
   public:
    // `used`: how many bytes of the flash the firmware is.
    Program(const decompile::Language& language, const Flash& flash, uint32_t used = 2 * kFlashWords)
        : language_(language), flash_(flash), used_(used) {
    }

    const decompile::Language& language() const override {
        return language_;
    }
    bool read(uint32_t address, std::span<uint8_t> out) const override;
    Instruction instruction(uint32_t address) override;
    std::unique_ptr<decompile::Program> clone() const override { return std::make_unique<Program>(*this); }

   private:
    const decompile::Language& language_;
    const Flash& flash_;
    const uint32_t used_;
};

// Where the first `count` interrupt vectors, reset among them, jump to, each once: the functions that the hardware calls.
std::vector<uint32_t> vector_targets(const Flash& flash, unsigned count);

}  // namespace sim::avr
