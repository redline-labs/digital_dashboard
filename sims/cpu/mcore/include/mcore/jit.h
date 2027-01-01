// The JIT: the block engine's blocks as native code, with the same results.
//
// A block (mcore/block_engine.h) is translated once it has run a few times. An instruction becomes native code where
// that is certain to do and to cost what the interpreter's does, and otherwise a call of the interpreter's. Blocks go
// on in one another directly where the target is known, or has been met before.
//
// Nothing in a block looks at the limit, so one runs natively only if all its instructions are certain to start before
// it; the block engine runs the others, and those that are not for native code: a watched pc's, and a loop that polls a
// device, whose passes the machine can skip.
//
// Loads and stores of the largest RAM, and loads of the flash, are native where the machine has nobody to tell of them.
// Changes of the access rights and of who listens reach the code through tables that it reads (pages_changed()).
#pragma once

#include <cstdint>
#include <memory>

#include "mcore/block_engine.h"
#include "mcore/cpu_state.h"

namespace sim::mcore {
class Machine;
}

namespace sim::mcore::jit {

struct BlockContext;

// Whether there is an assembler for this one. Elsewhere Engine::Jit runs the block engine.
#if defined(__x86_64__) || defined(__aarch64__)
inline constexpr bool kHostHasJit = true;
#else
inline constexpr bool kHostHasJit = false;
#endif

struct Stats {
    uint64_t blocks = 0;               // translated
    uint64_t native_instructions = 0;  // in them
    uint64_t helper_instructions = 0;
    uint64_t code_bytes = 0;
    uint64_t reused = 0;    // blocks built again that took their earlier translation
    uint64_t entries = 0;   // from the engine's loop
    uint64_t declined = 0;  // blocks that stay with the block engine
    uint64_t flushes = 0;   // times the code memory was full
};

class JitEngine final : public BlockCache::Attachment {
   public:
    // Null, and said so, where the host has no assembler or gives no memory to run code in.
    static std::unique_ptr<JitEngine> make(Machine& machine);
    ~JitEngine() override;

    // What run_blocks() does for the machine, from its pc.
    Stop run(uint64_t limit);

    Stats stats() const;

    // For the machine: what its pages permit, or who listens, has changed.
    void pages_changed();
    void listeners_changed();
    void on_drop() override;

   private:
    struct Impl;
    explicit JitEngine(std::unique_ptr<Impl> impl);

    template <Op kOp>
    static uint32_t run_instruction(BlockContext* context, uint64_t insn_bits, uint32_t pc);
    template <bool kObserved>
    Stop run_loop(uint64_t limit);

    std::unique_ptr<Impl> impl_;
};

}  // namespace sim::mcore::jit
