// An e200 program for the decompiler: a stretch of memory as an image has it. The rest is known only when it runs.
#pragma once

#include <cstdint>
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

   private:
    const decompile::Language& language_;
    uint32_t origin_;
    std::vector<uint8_t> bytes_;
};

}  // namespace sim::e200
