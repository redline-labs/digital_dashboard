// The native code there is for an instruction, found from what it does (mcore/semantics.h) instead of from its name:
// its Effect is matched against the operations of a BlockAssembler. What matches none has no native form, and a helper
// runs it.
#pragma once

#include <cstdint>
#include <functional>

#include "jit/block_assembler.h"
#include "mcore/isa.h"

namespace sim::mcore::jit {

struct NativeForm {
    enum class Kind : uint8_t {
        None,
        Values,  // it changes registers and the condition bit, and `emit` does it
        Access,
        Literal,      // rx gets the word of the code at `target`
        Branch,       // to `target`, on C
        Jump,         // to `target`
        JumpTo,       // to rx
        JumpLiteral,  // to the word at `target`
        ReadControl,
        WriteControl,
    };

    Kind kind = Kind::None;
    std::function<void(BlockAssembler&)> emit{};
    MemoryAccess access{};  // (the helper is the translator's)
    uint32_t target = 0;
    uint32_t rx = 0;
    uint32_t control = 0;  // the register's number
    bool if_set = false;   // Branch
    bool links = false;    // a jump that leaves the address after it in r15
};

NativeForm native_form(const Insn& insn, uint32_t pc);

}  // namespace sim::mcore::jit
