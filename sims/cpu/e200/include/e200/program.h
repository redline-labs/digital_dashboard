// An e200 program for the decompiler: a stretch of memory as an image has it. The rest is known only when it runs.
#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "decompile/decompiler.h"

namespace sim::e200 {

class Program final : public decompile::Program {
   public:
    Program(const decompile::Language& language, uint32_t origin, std::vector<uint8_t> bytes)
        : language_(language), origin_(origin), bytes_(std::move(bytes)) {}

    const decompile::Language& language() const override { return language_; }
    bool read(uint32_t address, std::span<uint8_t> out) const override;
    Instruction instruction(uint32_t address) override;
    std::unique_ptr<decompile::Program> clone() const override { return std::make_unique<Program>(*this); }

   private:
    const decompile::Language& language_;
    uint32_t origin_;
    std::vector<uint8_t> bytes_;
};

// The interrupt handlers of a program that sets its vectors (IVPR and the IVORs) from constants: found by reading all
// of it in order, as far as constants can be followed that way.
std::vector<uint32_t> interrupt_handlers(Program& program, decompile::Range code);

}  // namespace sim::e200
