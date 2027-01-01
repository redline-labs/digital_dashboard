#include "mcore/bad_access.h"

#include <spdlog/spdlog.h>

namespace sim::mcore {

namespace {

uint64_t tag_of(const BadAccess& access) {
    return (uint64_t(access.kind) << 1) | (access.write ? 1 : 0);
}

uint64_t site_key(const BadAccess& access) {
    // (the pc and the address fill all 64 bits)
    return ((uint64_t(access.pc) << 32) | access.address) ^ (tag_of(access) * 0x9E37'79B9'7F4A'7C15);
}

uint64_t instruction_key(const BadAccess& access) {
    return (uint64_t(access.pc) << 32) | tag_of(access);
}

}  // namespace

std::string_view bad_access_kind_name(BadAccessKind kind) {
    switch (kind) {
        case BadAccessKind::Unmapped: return "unmapped address";
        case BadAccessKind::RomWrite: return "store into the flash";
        case BadAccessKind::RegionStraddle: return "access across two regions";
        case BadAccessKind::WiderThanRegister: return "access wider than the register";
        case BadAccessKind::PastBlock: return "access past the last register";
        case BadAccessKind::BeyondRegisters: return "address beyond the module's registers";
        case BadAccessKind::UserToSupervisor: return "user-mode access to a supervisor-only register";
        case BadAccessKind::Count_: break;
    }
    return "?";
}

std::string_view bad_access_reaction_name(BadAccessReaction reaction) {
    switch (reaction) {
        case BadAccessReaction::AccessError: return "access error exception";
        case BadAccessReaction::Dropped: return "dropped";
        case BadAccessReaction::ZeroFilled: return "zero-filled";
        case BadAccessReaction::Split: return "made byte by byte";
    }
    return "?";
}

void BadAccessLog::report(const BadAccess& access) {
    count_++;
    by_kind_[size_t(access.kind)]++;
    if (first_.size() < kKeptFirst) {
        first_.push_back(access);
    }

    const uint64_t key = site_key(access);
    if (const auto known = seen_.find(key); known != seen_.end()) {
        sites_[known->second].count++;
        return;
    }

    const auto [instruction, is_new] = instructions_.try_emplace(instruction_key(access), 0);
    if (is_new) {
        SPDLOG_ERROR("bad access ({}): {} of {} bytes at 0x{:08x} by pc 0x{:06x} in {}: {}; more by this instruction are "
                     "only counted",
                     bad_access_kind_name(access.kind), access.write ? "write" : "read", access.size, access.address,
                     access.pc, access.where, bad_access_reaction_name(access.reaction));
    }
    if (instruction->second >= kSitesPerInstruction) {
        return;
    }
    if (sites_.size() >= kTrackedSites) {
        if (!warned_full_) {
            warned_full_ = true;
            SPDLOG_ERROR("bad accesses: more than {} different ones, the rest are only counted", kTrackedSites);
        }
        return;
    }
    instruction->second++;
    seen_.emplace(key, uint32_t(sites_.size()));
    sites_.push_back({access, 1});
}

}  // namespace sim::mcore
