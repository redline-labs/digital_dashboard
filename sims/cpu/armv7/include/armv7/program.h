// An ARMv7 program for the decompiler: a stretch of memory as an image has it. The rest is known only when it runs.
//
// Whether code is ARM or Thumb is not to be seen in it. It is known from what leads there: a branch keeps the
// instruction set or changes it, and a pointer to Thumb code is odd. That is kept for one function at a time: behind a
// call that does not return there may be data, and what the branches in that say must not reach other functions.
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "decompile/decompiler.h"

namespace sim::armv7 {

class Program final : public decompile::Program {
   public:
    Program(const decompile::Language& language, uint32_t origin, std::vector<uint8_t> bytes)
        : language_(language), origin_(origin),
          bytes_(std::make_shared<const std::vector<uint8_t>>(std::move(bytes))) {}

    const decompile::Language& language() const override { return language_; }
    bool read(uint32_t address, std::span<uint8_t> out) const override;
    Instruction instruction(uint32_t address) override;
    std::unique_ptr<decompile::Program> clone() const override { return std::make_unique<Program>(*this); }

    // (odd for Thumb)
    uint32_t enter(uint32_t pointer) override;
    uint32_t code_at(uint32_t pointer) override;
    uint32_t pointer_to(uint32_t address) const override { return address | (is_thumb(address) ? 1u : 0u); }

   private:
    // Where nothing led: as the code before it, and without any as the function starts.
    bool is_thumb(uint32_t address) const;

    const decompile::Language& language_;
    uint32_t origin_;
    std::shared_ptr<const std::vector<uint8_t>> bytes_;  // of all clones
    std::map<uint32_t, bool> thumb_;
    bool enters_thumb_ = false;
    std::map<uint32_t, uint8_t> it_;  // the conditions that IT blocks give what is in them
};

// Pointers in `where` to what looks like the start of a function, in order: words, and what MOVW and MOVT make. Of a
// program that calls through registers and whose tasks and handlers are in tables, most functions are found only so.
// One that saves nothing on the stack does not look like one.
std::vector<uint32_t> function_pointers(const Program& program, decompile::Range where);

}  // namespace sim::armv7
