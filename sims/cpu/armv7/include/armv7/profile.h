// What ran, for a firmware whose code nobody has a map of: every instruction executed (by virtual address and
// instruction set), and every indirect branch taken with where it went. Static analysis finds a direct call's target
// by reading it; the targets of `blx r3`, `ldr pc, [r2, r1, lsl #2]` and `tbb` are only known by running them, and
// they are exactly where a disassembler loses functions, jump tables and vtables.
//
// A Machine records into a Profile while one is attached (Machine::set_profile), on every core. Recording runs the
// block engine's loop with a check after each instruction, whatever engine is configured: the JIT chains blocks in
// generated code, where no indirect branch can be seen. So a profiled run is the block engine's speed, and the same
// instructions run as without it -- every engine agrees, which engine_diff holds them to.
//
// Returns (`bx lr`, a pop or LDM of the pc from the stack, `mov pc, lr`) are counted, not kept: there is one per call
// and its target is the instruction after the call. Exception returns are neither.
#pragma once

#include <array>
#include <bitset>
#include <cstdint>
#include <memory>
#include <ostream>
#include <unordered_map>
#include <vector>

#include "armv7/isa.h"

namespace sim::armv7 {

enum class BranchKind : uint8_t {
    None,    // not an indirect branch (direct, or an exception return)
    Call,    // BLX register
    Jump,    // BX/LDR/LDM/ALU to the pc, TBB/TBH: a tail call, a jump table, a computed goto
    Return,  // BX LR, POP {pc}, LDR pc from SP, MOV pc, LR
};

// What an instruction is, as an indirect branch, when it changes the pc.
BranchKind indirect_kind(const Insn& insn);

const char* branch_kind_name(BranchKind kind);

class Profile {
   public:
    // The instruction at `pc` ran (or was reached: a conditional instruction whose condition failed counts). An ARM
    // instruction marks its address; a Thumb one each of its halfwords on the page.
    void executed(uint32_t pc, bool thumb, uint32_t length) {
        Page*& p = (*pages_)[pc >> 12];
        if (!p) [[unlikely]] {
            p = new_page();
        }
        const uint32_t half = (pc & 0xFFF) >> 1;
        if (!thumb) {
            p->arm.set(half);
            return;
        }
        p->thumb.set(half);
        if (length == 4 && half + 1 < 2048) {
            p->thumb.set(half + 1);
        }
    }
    // An indirect branch at `site` went to `target` (bit 0: the target's instruction set is Thumb).
    void branch(uint32_t site, bool thumb, uint32_t target, BranchKind kind);

    void clear();

    uint64_t bytes() const;  // of distinct instructions executed
    uint64_t edge_count() const {
        return edges_.size();
    }
    uint64_t returns() const {
        return returns_;
    }

    // One line per run of consecutive executed halfwords in one set, and one per indirect edge:
    //   R <start> <end> arm|thumb               (hex VAs, end exclusive)
    //   E <site> <target> call|jump <count> arm|thumb   (target with bit 0 set for Thumb)
    void write(std::ostream& out) const;

   private:
    struct Page {
        std::bitset<2048> arm;  // by halfword (ARM instructions use the even ones)
        std::bitset<2048> thumb;
    };
    struct Edge {
        uint64_t count = 0;
        BranchKind kind = BranchKind::None;
        bool thumb = false;
    };
    Page* new_page();

    using Index = std::array<Page*, (size_t(1) << 20)>;  // by 4 KB page of the address space; 8 MB
    std::unique_ptr<Index> pages_ = std::make_unique<Index>();
    std::vector<std::unique_ptr<Page>> storage_;
    std::unordered_map<uint64_t, Edge> edges_;  // site << 32 | target
    uint64_t returns_ = 0;
};

}  // namespace sim::armv7
