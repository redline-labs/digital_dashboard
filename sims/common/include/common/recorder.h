// What a core tells of its program while somebody records it, on the way to a Profile. A core derives its recorder from
// this and adds what its instructions mean: which are conditional, which go where a register says, and which memory is a
// stack, whose addresses mean something else at every call.
#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "common/profile.h"

namespace sim::common {

class Recorder {
   public:
    // The hardware moved something, on a peripheral's request.
    void moved(uint32_t from, uint32_t to, uint8_t size) {
        moves_[uint64_t{size} << 48 | uint64_t{from & 0xFF'FFFF} << 24 | (to & 0xFF'FFFF)]++;
    }

    void clear();
    uint64_t instructions() const;  // different ones that ran
    size_t branches() const { return branches_.size(); }
    size_t accesses() const { return accesses_.size(); }

    // In order. What it is of is for the caller to say.
    Profile profile() const;

   protected:
    // Most code is in `slots` places from `code` on, 1 << shift bytes apart: those are found without a search.
    Recorder(uint32_t code, size_t slots, unsigned shift) : code_(code), shift_(shift), sites_(slots) {}
    ~Recorder() = default;

    void ran(uint32_t pc) { site_at(pc).count++; }
    void ran(uint32_t pc, bool taken) {
        Site& site = site_at(pc);
        site.count++;
        site.conditional = true;
        site.taken += taken ? 1U : 0U;
    }
    void went(Profile::Way way, uint32_t from, uint32_t to) {
        Branch& b = branches_[uint64_t{from} << 32 | to];
        b.way = way;
        b.count++;
    }
    // The instruction at `pc` used `size` bytes; addresses have 24 bits.
    void used(uint32_t pc, uint32_t address, uint8_t size, bool write) {
        Site& site = site_at(pc);
        Last& last = write ? site.write : site.read;
        if (last.count == nullptr || last.address != address || last.size != size) {
            last = {address, size, &accesses_[key(pc, address, size, write)]};
        }
        ++*last.count;
    }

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
    struct Branch {
        Profile::Way way{};
        uint64_t count = 0;
    };
    static constexpr uint64_t key(uint32_t pc, uint32_t address, uint8_t size, bool write) {
        return uint64_t{pc} << 32 | uint64_t{address & 0xFF'FFFF} << 8 | uint64_t{size} << 1 | (write ? 1U : 0U);
    }
    Site& site_at(uint32_t pc) {
        const uint32_t k = (pc - code_) >> shift_;
        return k < sites_.size() ? sites_[k] : elsewhere_[pc];
    }

    uint32_t code_;
    unsigned shift_;
    std::vector<Site> sites_;
    std::unordered_map<uint32_t, Site> elsewhere_;
    std::unordered_map<uint64_t, uint64_t> accesses_;
    std::unordered_map<uint64_t, uint64_t> moves_;
    std::unordered_map<uint64_t, Branch> branches_;
};

}  // namespace sim::common
