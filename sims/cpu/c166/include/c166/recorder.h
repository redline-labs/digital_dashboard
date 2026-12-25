// Records what the program does (common/profile.h) while a machine has it: Machine::record(). The machine then runs its
// instructions one at a time, whatever its engine, with the same results; the JIT's code has nowhere to look from.
//
// Not recorded: the system stack, what the compiler's own stack holds (through R0, below), and instruction
// fetches.
#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

#include "c166/core.h"
#include "c166/isa.h"
#include "common/profile.h"

namespace sim::c166 {

class Recorder {
   public:
    // `in`, at `pc`, ran, and `next` is what comes after it.
    void executed(const Core& core, uint32_t pc, const Insn& in, uint32_t next);
    // `in`, at `pc`, accesses `size` bytes.
    void accessed(uint32_t pc, const Insn& in, uint32_t address, uint8_t size, bool write) {
        // Keil keeps variables on a stack that R0 points to. Its addresses mean something else at every call.
        const Operand& o = write ? in.a : in.b;
        if (o.r == 0 && indirect(o.mode)) {
            return;
        }
        Site& site = site_at(pc);
        Last& last = write ? site.write : site.read;
        if (last.count == nullptr || last.address != address || last.size != size) {
            last = {address, size, &accesses_[key(pc, address, size, write)]};
        }
        ++*last.count;
    }

    // The PEC moved something.
    void moved(uint32_t from, uint32_t to, uint8_t size) {
        moves_[uint64_t{size} << 48 | uint64_t{from & 0xFF'FFFF} << 24 | (to & 0xFF'FFFF)]++;
    }

    void clear();
    uint64_t instructions() const;  // different ones that ran
    size_t branches() const { return branches_.size(); }
    size_t accesses() const { return accesses_.size(); }

    // In order. What it is of is for the caller to say.
    common::Profile profile() const;

   private:
    // An instruction mostly goes on with the address it had last: that one's count is kept at hand.
    struct Last {
        uint32_t address = 0;
        uint8_t size = 0;
        uint64_t* count = nullptr;  // in accesses_, whose elements stay where they are
    };
    struct Site {
        uint64_t count = 0;
        uint64_t taken = 0;
        bool conditional = false;
        Last read;
        Last write;
    };
    static constexpr bool indirect(Mode mode) {
        return mode == Mode::Ind || mode == Mode::IndInc || mode == Mode::IndDec || mode == Mode::IndOff;
    }
    static constexpr uint64_t key(uint32_t pc, uint32_t address, uint8_t size, bool write) {
        return uint64_t{pc} << 32 | uint64_t{address & 0xFF'FFFF} << 8 | uint64_t{size} << 1 | (write ? 1U : 0U);
    }
    static constexpr uint64_t key(uint32_t from, uint32_t to) { return uint64_t{from} << 32 | to; }

    Site& site_at(uint32_t pc) {
        const uint32_t k = (pc - kFlashBase) >> 1;
        return k < flash_.size() ? flash_[k] : elsewhere_[pc];
    }

    std::vector<Site> flash_ = std::vector<Site>(kCodeWords);  // by code word
    std::unordered_map<uint32_t, Site> elsewhere_;             // code in RAM
    std::unordered_map<uint64_t, uint64_t> accesses_;
    std::unordered_map<uint64_t, uint64_t> moves_;
    struct Branch {
        common::Profile::Way way{};
        uint64_t count = 0;
    };
    std::unordered_map<uint64_t, Branch> branches_;
};

}  // namespace sim::c166
