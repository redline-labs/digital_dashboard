// The block engine: the interpreter's instructions, a straight-line block at a time, with the same results.
//
// A block is decoded instructions from one pc on, kept by that pc, so that a fetch is paid once for all of them. It
// ends after the first instruction that leaves the straight line or can change what the next one sees: a jump, a call,
// a return, an exception, a control register's instruction. A conditional branch does not end it: taken, it leaves the
// block there; otherwise the block goes on. It ends before a watched pc too, and at the end of a 1 KB page, which is
// what is dropped when code in it changes.
//
// Leaving a block costs the host a branch it cannot predict, which is most of what short blocks save. So it is left
// only where the program's own flow decides it, or at the end marker behind its last instruction.
//
// The environment is the interpreter's (mcore/cpu.h), and has besides:
//
//   BlockCache& blocks()                          it drops them wherever its decoded instructions change
//   const Insn* decoded(uint32_t pc) const        what it has decoded, or null: then the interpreter's fetch has
//                                                 to see the word first, which can fault or stop the run
//   bool        pc_watched(uint32_t pc) const     an observed run's hooks may change code there
//   poll_begin(s), poll_iterated(start, s, block, limit)      see run_poll_passes
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

#include "mcore/cpu.h"

namespace sim::mcore {

struct Block {
    static constexpr uint32_t kMaxInstructions = 32;
    // Behind the last instruction. No block holds an undecoded word.
    static constexpr Op kEndMarker = Op::Undecoded;

    // What the JIT made of it (mcore/jit.h).
    struct Native {
        void (*entry)() = nullptr;  // a function of the JIT's own type
        // What CpuState::cycles needs below the limit for all of it to run: the most that it can take until its last
        // instruction starts, and one.
        uint64_t required_cycles = 0;
        bool declined = false;  // it stays with the block engine
        uint8_t visits = 0;     // that it had before it was translated
    };

    uint32_t start_pc = 0;
    uint32_t count = 0;
    // It stopped before a word that was not decoded yet, and is built again, longer, once that one is.
    bool ends_before_undecoded = false;
    uint8_t poll_loop = 0;  // instructions, all of them, if it is such a loop (poll_loop_length)
    std::array<Insn, kMaxInstructions + 1> insns{};
    mutable Native native{};  // a block never changes, and this goes with it

    uint32_t end_pc() const {
        return start_pc + count * kInstructionSize;
    }
};

// Blocks by their start, in pages of 1 KB. One that is dropped while it runs is not touched again and stays in memory
// until the next is built: an engine asks dropped() after each instruction that can have done it.
class BlockCache {
   public:
    static constexpr uint32_t kPageShift = 10;
    static constexpr uint32_t kPageSize = 1u << kPageShift;

    // What an engine keeps beside the blocks; it goes with them.
    class Attachment {
       public:
        virtual ~Attachment() = default;
        // Blocks have been dropped.
        virtual void on_drop() = 0;
    };

    static constexpr uint32_t page_of(uint32_t pc) {
        return pc >> kPageShift;
    }

    [[gnu::always_inline]] const Block* find(uint32_t pc) const {
        const uint32_t number = page_of(pc);
        const Page* const page = number < near_.size() ? near_[number].get() : find_far(number);
        return page != nullptr ? page->blocks[slot_of(pc)].get() : nullptr;
    }

    // Takes the place of one from the same pc. That one was shorter, and is no drop: what was made of it is still
    // right.
    const Block* insert(const Block& block) {
        retired_pages_.clear();
        retired_blocks_.clear();
        std::unique_ptr<Block>& slot = page_for_insert(page_of(block.start_pc)).blocks[slot_of(block.start_pc)];
        if (slot != nullptr) {
            retired_blocks_.push_back(std::move(slot));
        }
        slot = std::make_unique<Block>(block);
        empty_ = false;
        return slot.get();
    }

    // Drops the blocks of the pages that [begin, begin + size) reaches into.
    void drop(uint32_t begin, uint32_t size) {
        if (size == 0) {
            return;
        }
        const uint32_t last = page_of(begin + (size - 1));
        for (uint32_t number = page_of(begin); number <= last; number++) {
            drop_page(number);
        }
    }
    void drop_all() {
        if (empty_) {
            return;
        }
        for (std::unique_ptr<Page>& page : near_) {
            if (page != nullptr) {
                retired_pages_.push_back(std::move(page));
            }
        }
        for (auto& [number, page] : far_) {
            retired_pages_.push_back(std::move(page));
        }
        far_.clear();
        empty_ = true;
        note_drop();
    }

    // Whether any has been dropped since clear_dropped().
    bool dropped() const {
        return dropped_;
    }
    void clear_dropped() {
        dropped_ = false;
    }

    Attachment* attachment() const {
        return attachment_.get();
    }
    void set_attachment(std::unique_ptr<Attachment> attachment) {
        attachment_ = std::move(attachment);
    }

   private:
    struct Page {
        std::array<std::unique_ptr<Block>, kPageSize / kInstructionSize> blocks;
    };
    // The pages of the first 64 MB are found by index, the others in a map.
    static constexpr uint32_t kNearPages = 1u << (26 - kPageShift);

    static constexpr uint32_t slot_of(uint32_t pc) {
        return (pc & (kPageSize - 1)) / kInstructionSize;
    }
    const Page* find_far(uint32_t number) const {
        const auto found = far_.find(number);
        return found == far_.end() ? nullptr : found->second.get();
    }
    Page& page_for_insert(uint32_t number) {
        if (number < kNearPages && number >= near_.size()) {
            near_.resize(number + 1);
        }
        std::unique_ptr<Page>& page = number < kNearPages ? near_[number] : far_[number];
        if (page == nullptr) {
            page = std::make_unique<Page>();
        }
        return *page;
    }
    void drop_page(uint32_t number) {
        std::unique_ptr<Page>* page = nullptr;
        if (number < near_.size()) {
            page = &near_[number];
        } else if (const auto found = far_.find(number); found != far_.end()) {
            page = &found->second;
        }
        if (page != nullptr && *page != nullptr) {
            retired_pages_.push_back(std::move(*page));
            note_drop();
        }
    }
    void note_drop() {
        dropped_ = true;
        if (attachment_ != nullptr) {
            attachment_->on_drop();
        }
    }

    std::vector<std::unique_ptr<Page>> near_;
    std::unordered_map<uint32_t, std::unique_ptr<Page>> far_;
    std::vector<std::unique_ptr<Page>> retired_pages_;
    std::vector<std::unique_ptr<Block>> retired_blocks_;
    bool empty_ = true;
    bool dropped_ = false;
    std::unique_ptr<Attachment> attachment_;
};

// Whether the run does not simply go on at the next word after it.
constexpr bool ends_block(Op op) {
    switch (op) {
        case Op::Undecoded: case Op::Unsupported: case Op::Bkpt: case Op::Rte: case Op::Rfi: case Op::Stop:
        case Op::Wait: case Op::Doze: case Op::Trap: case Op::Jmp: case Op::Jsr: case Op::Dispatch: case Op::Mfcr:
        case Op::Psrclr: case Op::Psrset: case Op::Mtcr: case Op::Loopt: case Op::Jmpi: case Op::Jsri: case Op::Br:
        case Op::Bsr: case Op::Count_:
            return true;
        case Op::Sync: case Op::Idly4: case Op::Mvc: case Op::Mvcv: case Op::Ldq: case Op::Stq: case Op::Ldm:
        case Op::Stm: case Op::Dect: case Op::Decf: case Op::Inct: case Op::Incf: case Op::Ff1: case Op::Brev:
        case Op::Xtrb: case Op::Zextb: case Op::Sextb: case Op::Zexth: case Op::Sexth: case Op::Declt: case Op::Tstnbz:
        case Op::Decgt: case Op::Decne: case Op::Clrt: case Op::Clrf: case Op::Abs: case Op::Not: case Op::Movt:
        case Op::Mult: case Op::Subu: case Op::Addc: case Op::Subc: case Op::Movf: case Op::Lsr: case Op::Cmphs:
        case Op::Cmplt: case Op::Tst: case Op::Cmpne: case Op::Mov: case Op::Bgenr: case Op::Rsub: case Op::Ixw:
        case Op::And: case Op::Xor: case Op::Asr: case Op::Lsl: case Op::Addu: case Op::Ixh: case Op::Or: case Op::Andn:
        case Op::Addi: case Op::Cmplti: case Op::Subi: case Op::Rsubi: case Op::Cmpnei: case Op::Bmaski: case Op::Divu:
        case Op::Andi: case Op::Bclri: case Op::Bgeni: case Op::Divs: case Op::Bseti: case Op::Btsti: case Op::Xsr:
        case Op::Rotli: case Op::Asrc: case Op::Asri: case Op::Lslc: case Op::Lsli: case Op::Lsrc: case Op::Lsri:
        case Op::Movi: case Op::Mulsh: case Op::Lrw: case Op::Bt: case Op::Bf: case Op::Ld: case Op::St: case Op::Ldb:
        case Op::Stb: case Op::Ldh: case Op::Sth:
            return false;
    }
    return false;
}

// Whether it reads and writes the registers and the condition bit and nothing else, and cannot fail.
constexpr bool changes_only_registers(Op op) {
    switch (op) {
        case Op::Mvc: case Op::Mvcv: case Op::Dect: case Op::Decf: case Op::Inct: case Op::Incf: case Op::Ff1:
        case Op::Brev: case Op::Xtrb: case Op::Zextb: case Op::Sextb: case Op::Zexth: case Op::Sexth: case Op::Declt:
        case Op::Tstnbz: case Op::Decgt: case Op::Decne: case Op::Clrt: case Op::Clrf: case Op::Abs: case Op::Not:
        case Op::Movt: case Op::Mult: case Op::Subu: case Op::Addc: case Op::Subc: case Op::Movf: case Op::Lsr:
        case Op::Cmphs: case Op::Cmplt: case Op::Tst: case Op::Cmpne: case Op::Mov: case Op::Bgenr: case Op::Rsub:
        case Op::Ixw: case Op::And: case Op::Xor: case Op::Asr: case Op::Lsl: case Op::Addu: case Op::Ixh: case Op::Or:
        case Op::Andn: case Op::Addi: case Op::Cmplti: case Op::Subi: case Op::Rsubi: case Op::Cmpnei: case Op::Bmaski:
        case Op::Andi: case Op::Bclri: case Op::Bgeni: case Op::Bseti: case Op::Btsti: case Op::Xsr: case Op::Rotli:
        case Op::Asrc: case Op::Asri: case Op::Lslc: case Op::Lsli: case Op::Lsrc: case Op::Lsri: case Op::Movi:
        case Op::Mulsh:
            return true;
        case Op::Undecoded: case Op::Unsupported: case Op::Bkpt: case Op::Sync: case Op::Rte: case Op::Rfi:
        case Op::Stop: case Op::Wait: case Op::Doze: case Op::Idly4: case Op::Trap: case Op::Ldq: case Op::Stq:
        case Op::Ldm: case Op::Stm: case Op::Jmp: case Op::Jsr: case Op::Dispatch: case Op::Mfcr: case Op::Psrclr:
        case Op::Psrset: case Op::Mtcr: case Op::Divu: case Op::Divs: case Op::Loopt: case Op::Lrw: case Op::Jmpi:
        case Op::Jsri: case Op::Bt: case Op::Bf: case Op::Br: case Op::Bsr: case Op::Ld: case Op::St: case Op::Ldb:
        case Op::Stb: case Op::Ldh: case Op::Sth: case Op::Count_:
            return false;
    }
    return false;
}

inline constexpr uint32_t kMaxPollLoop = 8;

// `count` if these are a loop that waits for a word to change: a load, instructions that change only registers, and a
// bt or bf back to the load. Else 0.
inline uint8_t poll_loop_length(const Insn* insns, uint32_t count, uint32_t start_pc) {
    if (count < 2 || count > kMaxPollLoop) {
        return 0;
    }
    const Insn& load = insns[0];
    const Insn& branch = insns[count - 1];
    const bool loads = load.op == Op::Ld || load.op == Op::Ldh || load.op == Op::Ldb;
    const bool branches_back = (branch.op == Op::Bt || branch.op == Op::Bf) && branch.imm == start_pc;
    if (!loads || !branches_back) {
        return 0;
    }
    for (uint32_t i = 1; i + 1 < count; i++) {
        if (!changes_only_registers(insns[i].op)) {
            return 0;
        }
    }
    return uint8_t(count);
}

// The block from `start_pc`, of what is decoded there; null if its first word is not.
template <class Env>
[[gnu::noinline]] const Block* build_block(Env& env, uint32_t start_pc) {
    Block block;
    block.start_pc = start_pc;
    for (uint32_t pc = start_pc; block.count < Block::kMaxInstructions; pc += kInstructionSize) {
        const bool first = block.count == 0;
        if (!first && (BlockCache::page_of(pc) != BlockCache::page_of(start_pc) || env.pc_watched(pc))) {
            break;
        }
        const Insn* const insn = env.decoded(pc);
        if (insn == nullptr) {
            block.ends_before_undecoded = !first;
            break;
        }
        block.insns[block.count++] = *insn;
        // (a watched instruction is a block by itself: its hook can change what follows)
        if (ends_block(insn->op) || env.pc_watched(start_pc)) {
            break;
        }
        block.poll_loop = poll_loop_length(block.insns.data(), block.count, start_pc);
        if (block.poll_loop != 0) {
            break;
        }
    }
    if (block.count == 0) {
        return nullptr;
    }
    block.insns[block.count].op = Block::kEndMarker;
    return env.blocks().insert(block);
}

template <class Env>
[[gnu::always_inline]] inline const Block* find_or_build_block(Env& env, uint32_t pc) {
    if ((pc & 1) != 0) [[unlikely]] {
        return nullptr;  // (it would share the even one's slot; the interpreter's fetch says what it is)
    }
    const Block* const block = env.blocks().find(pc);
    if (block == nullptr || (block->ends_before_undecoded && env.decoded(block->end_pc()) != nullptr)) [[unlikely]] {
        return build_block(env, pc);
    }
    return block;
}

// Runs the block at `pc` until an instruction jumps or it ends (Flow::Jumped, at the new pc), or the run does. As in
// the interpreter, each instruction is checked against the limit: what it takes depends on its operands.
template <bool kObserved, class Env>
[[gnu::always_inline]] inline Flow run_block_once(CpuState& s, Env& env, const Block& block, uint32_t& pc,
                                                  uint64_t limit, Stop& stop) {
    env.blocks().clear_dropped();
    for (const Insn* next = block.insns.data();; next++) {
        const Insn insn = *next;  // a copy: what it does may drop the block
        if (insn.op == Block::kEndMarker) {
            return Flow::Jumped;
        }
        if (++s.cycles > limit) [[unlikely]] {
            stop = stop_at(s, pc, StopKind::Limit);
            return Flow::Stopped;
        }
        switch (execute_insn<kObserved>(s, env, insn, pc, stop)) {
            case Flow::Next:
                break;
            case Flow::NextAfterAccess:
                if (env.blocks().dropped()) [[unlikely]] {
                    return Flow::Jumped;
                }
                break;
            case Flow::Jumped:
                return Flow::Jumped;
            case Flow::Stopped:
                return Flow::Stopped;
        }
    }
}

// The passes of a polling loop. After each that goes back to its start the environment may take those that would repeat
// it at once.
template <bool kObserved, class Env>
[[gnu::noinline]] Flow run_poll_passes(CpuState& s, Env& env, const Block& block, uint32_t& pc, uint64_t limit,
                                       Stop& stop) {
    for (;;) {
        const auto start = env.poll_begin(s);
        const Flow flow = run_block_once<kObserved>(s, env, block, pc, limit, stop);
        if (flow != Flow::Jumped || pc != block.start_pc || env.blocks().dropped()) {
            return flow;
        }
        env.poll_iterated(start, s, block, limit);
    }
}

template <bool kObserved, class Env>
[[gnu::always_inline]] inline Flow run_block(CpuState& s, Env& env, const Block& block, uint32_t& pc, uint64_t limit,
                                             Stop& stop) {
    if (block.poll_loop != 0) [[unlikely]] {
        return run_poll_passes<kObserved>(s, env, block, pc, limit, stop);
    }
    return run_block_once<kObserved>(s, env, block, pc, limit, stop);
}

// An instruction by itself, out of the engine's loop so that its `pc` stays in a register.
template <bool kObserved, class Env>
[[gnu::noinline]] Flow run_undecoded(CpuState& s, Env& env, uint32_t& pc, uint64_t limit, Stop& stop) {
    if (++s.cycles > limit) {
        stop = stop_at(s, pc, StopKind::Limit);
        return Flow::Stopped;
    }
    return fetch_and_execute<kObserved>(s, env, pc, stop);
}

// What interpret() does.
template <bool kObserved, class Env>
Stop run_blocks(CpuState& s, Env& env, uint32_t pc, uint64_t limit) {
    Stop stop;
    for (;;) {
        const Block* const block = find_or_build_block(env, pc);
        if (block == nullptr) [[unlikely]] {
            uint32_t next = pc;
            const Flow flow = run_undecoded<kObserved>(s, env, next, limit, stop);
            pc = next;
            if (flow == Flow::Stopped) {
                return stop;
            }
        } else if (run_block<kObserved>(s, env, *block, pc, limit, stop) == Flow::Stopped) {
            return stop;
        }
    }
}

}  // namespace sim::mcore
