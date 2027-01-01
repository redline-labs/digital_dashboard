// Accesses a program makes that the hardware has no proper answer for: to an address nothing is mapped at, into the
// flash, past a module's last register. Each is counted with what came of it, and logged once for its instruction.
//
// What comes of it is an exception where the manual has one. Where it does not say, it is a fallback of the model:
// dropped, filled with zeros or split.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace sim::mcore {

enum class BadAccessKind : uint8_t {
    Unmapped,           // no memory or device has the address
    RomWrite,           // a store into the flash
    RegionStraddle,     // one access to two regions: a misaligned one, with PSR.MM set
    WiderThanRegister,  // more bytes than the register has
    PastBlock,          // beyond the last register of a device's register file
    BeyondRegisters,    // in a device's window, past all the registers the model has
    UserToSupervisor,   // a user's program at a register for supervisors only
    Count_
};

enum class BadAccessReaction : uint8_t {
    AccessError,  // the exception that a transfer error gives
    Dropped,      // the write has no effect
    ZeroFilled,   // the bytes nothing answers for read 0
    Split,        // made byte by byte
};

std::string_view bad_access_kind_name(BadAccessKind kind);
std::string_view bad_access_reaction_name(BadAccessReaction reaction);

struct BadAccess {
    BadAccessKind kind;
    BadAccessReaction reaction;
    bool write;
    uint8_t size;
    uint32_t pc;
    uint32_t address;
    std::string_view where;  // the region or device, which outlives the log
};

// One machine's. An instruction that walks through memory (a stack's scan) is one line in the log, and keeps at most
// kSitesPerInstruction of its addresses, which leaves room for the others'.
class BadAccessLog {
   public:
    static constexpr uint32_t kSitesPerInstruction = 64;
    static constexpr size_t kKeptFirst = 100;
    static constexpr size_t kTrackedSites = 4096;

    void report(const BadAccess& access);
    void clear() {
        *this = BadAccessLog{};
    }

    uint64_t count() const {
        return count_;
    }
    uint64_t count(BadAccessKind kind) const {
        return by_kind_[size_t(kind)];
    }
    // Instructions logged, one for each of its kinds and directions.
    size_t logged() const {
        return instructions_.size();
    }
    // The first ones, in order.
    const std::vector<BadAccess>& first() const {
        return first_;
    }

    // An instruction and an address: the first report of it, and how many there were.
    struct Site {
        BadAccess first;
        uint64_t count = 0;
    };
    // In the order they first came.
    const std::vector<Site>& sites() const {
        return sites_;
    }

   private:
    uint64_t count_ = 0;
    std::array<uint64_t, size_t(BadAccessKind::Count_)> by_kind_{};
    std::unordered_map<uint64_t, uint32_t> seen_;          // a site's key: where it is in sites_
    std::unordered_map<uint64_t, uint32_t> instructions_;  // pc, kind and direction: how many sites it has
    std::vector<Site> sites_;
    std::vector<BadAccess> first_;
    bool warned_full_ = false;
};

// How a device says, while it serves an access, that the access went beyond what it has. It knows neither the address
// nor the pc: the machine, which does, collects this and reports it. Each thread has its own, as it has its machine.
namespace bus_note {

inline thread_local uint32_t pending = 0;  // a bit for each kind

inline void raise(BadAccessKind kind) {
    pending |= 1u << unsigned(kind);
}
inline void beyond_registers() {
    raise(BadAccessKind::BeyondRegisters);
}
inline bool has(BadAccessKind kind) {
    return ((pending >> unsigned(kind)) & 1u) != 0;
}

}  // namespace bus_note

}  // namespace sim::mcore
