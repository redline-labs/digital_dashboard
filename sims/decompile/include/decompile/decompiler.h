// Ghidra's decompiler, over a core's own definition of its instructions: C from a program's code.
#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>

#include "common/pcode.h"
#include "decompile/language.h"

namespace sim::decompile {

// A program and the core it is for.
class Program {
   public:
    virtual ~Program() = default;

    virtual const Language& language() const = 0;
    // The program's bytes, for constants: false where there are none.
    virtual bool read(uint32_t address, std::span<uint8_t> out) const = 0;
    struct Instruction {
        uint32_t length = 0;  // in bytes; 0: there is none
        std::string text;
        std::optional<pcode::Block> meaning;  // none: what it does has not been described
    };
    // Asked for in the order the code flows, so that an instruction that changes what the next ones mean comes first.
    virtual Instruction instruction(uint32_t address) = 0;
};

// One thread at a time.
class Decompiler {
   public:
    explicit Decompiler(Program& program);
    ~Decompiler();
    Decompiler(const Decompiler&) = delete;
    Decompiler& operator=(const Decompiler&) = delete;

    void name_function(uint32_t address, const std::string& name);

    // The function at `address`, as C. Throws std::runtime_error if the decompiler gives up on it.
    std::string decompile(uint32_t address);

   private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace sim::decompile
