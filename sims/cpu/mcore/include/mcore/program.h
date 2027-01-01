// An M·CORE program for the decompiler: a stretch of memory as an image has it. The rest is known only when it runs.
#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "decompile/decompiler.h"

namespace sim::mcore {

class Program final : public decompile::Program {
   public:
    Program(const decompile::Language& language, uint32_t origin, std::vector<uint8_t> bytes)
        : language_(language), origin_(origin),
          bytes_(std::make_shared<const std::vector<uint8_t>>(std::move(bytes))) {}

    const decompile::Language& language() const override { return language_; }
    bool read(uint32_t address, std::span<uint8_t> out) const override;
    Instruction instruction(uint32_t address) override;
    std::unique_ptr<decompile::Program> clone() const override { return std::make_unique<Program>(*this); }

   private:
    const decompile::Language& language_;
    uint32_t origin_;
    std::shared_ptr<const std::vector<uint8_t>> bytes_;  // of all clones
};

// Where the exceptions of a vector table go, in order and each once: the entries that are to code of the program.
std::vector<uint32_t> exception_handlers(Program& program, uint32_t table);

}  // namespace sim::mcore
