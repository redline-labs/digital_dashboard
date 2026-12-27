// A C166 program for the decompiler.
#pragma once

#include <functional>
#include <map>
#include <memory>
#include <vector>

#include "c166/lift.h"
#include "decompile/decompiler.h"

namespace sim::c166 {

class Program final : public decompile::Program {
   public:
    using Read = std::function<bool(uint32_t address, uint8_t& value)>;

    // `context`: the page pointers as the program's start-up sets them.
    Program(const decompile::Language& language, const LiftContext& context, Read read)
        : language_(language), context_(context), read_(std::move(read)) {
    }

    const decompile::Language& language() const override {
        return language_;
    }
    bool read(uint32_t address, std::span<uint8_t> out) const override;
    Instruction instruction(uint32_t address) override;
    std::unique_ptr<decompile::Program> clone() const override { return std::make_unique<Program>(*this); }

   private:
    const decompile::Language& language_;
    const LiftContext context_;
    const Read read_;
    std::map<uint32_t, LiftContext> covered_;  // instructions behind an EXT that was seen
};

// Where the vector table at `table` jumps to, each once: the functions that the hardware calls.
std::vector<uint32_t> vector_targets(const Program& program, uint32_t table);

}  // namespace sim::c166
