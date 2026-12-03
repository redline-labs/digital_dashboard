// The short-descriptor translation (ARMv7-A B3.5): TTBR0/TTBR1 by TTBCR.N, sections, supersections, large and small
// pages, domains, the access permissions with and without SCTLR.AFE, execute-never, and the memory type (which
// decides whether an unaligned access faults). The A9 has no LPAE, so the long-descriptor format is not here.
//
// The walk reads its descriptors through `read_phys` (a functor: bool(uint32_t pa, uint32_t* value)); a read that
// finds nothing is a synchronous external abort on the walk, as the part reports it.
#pragma once

#include <cstdint>

#include "armv7/cpu_state.h"

namespace sim::armv7 {

// Why an access did not happen: the fault status (DFSR/IFSR FS, the short-descriptor encoding) and the domain.
struct Fault {
    uint8_t status = 0;  // 0: none
    uint8_t domain = 0;

    explicit operator bool() const {
        return status != 0;
    }
};

namespace fs {
inline constexpr uint8_t kAlignment = 0x01;
inline constexpr uint8_t kAccessFlagSection = 0x03;
inline constexpr uint8_t kTranslationSection = 0x05;
inline constexpr uint8_t kAccessFlagPage = 0x06;
inline constexpr uint8_t kTranslationPage = 0x07;
inline constexpr uint8_t kExternal = 0x08;
inline constexpr uint8_t kDomainSection = 0x09;
inline constexpr uint8_t kDomainPage = 0x0B;
inline constexpr uint8_t kWalkExternalL1 = 0x0C;
inline constexpr uint8_t kPermissionSection = 0x0D;
inline constexpr uint8_t kWalkExternalL2 = 0x0E;
inline constexpr uint8_t kPermissionPage = 0x0F;
}  // namespace fs

enum class Access : uint8_t { Read, Write, Execute };

enum class MemType : uint8_t { StronglyOrdered, Device, Normal };

// What a successful walk found: the physical address, and enough of the descriptor to answer for every access and
// privilege without walking again (the machine's software TLB is filled from it).
struct Translation {
    uint32_t pa = 0;
    uint32_t page_mask = 0xFFF;  // the size of the region the descriptor maps, minus one (at least 4 KB)
    MemType type = MemType::Normal;
    bool priv_read = true, priv_write = true, user_read = true, user_write = true;
    bool execute = true;   // XN clear
    bool manager = false;  // a manager domain: no permission checks
};

// The memory type of a TEX[0]:C:B combination (with SCTLR.TRE, through PRRR).
inline MemType memory_type(const CpuState& s, uint32_t tex, uint32_t c, uint32_t b) {
    if (s.cp15.sctlr & kSctlrTre) {
        const uint32_t n = ((tex & 1) << 2) | (c << 1) | b;
        switch ((s.cp15.prrr >> (2 * n)) & 3) {
            case 0: return MemType::StronglyOrdered;
            case 1: return MemType::Device;
            default: return MemType::Normal;
        }
    }
    if (tex == 0 && c == 0) {
        return b == 0 ? MemType::StronglyOrdered : MemType::Device;
    }
    if (tex == 2 && c == 0 && b == 0) {
        return MemType::Device;
    }
    return MemType::Normal;
}

// The permissions AP[2:0] give (B3.7.1), or with SCTLR.AFE the simplified model where AP[0] is the access flag.
inline void set_permissions(const CpuState& s, Translation& t, uint32_t ap2, uint32_t ap10) {
    if (s.cp15.sctlr & kSctlrAfe) {
        const bool ro = ap2 != 0;
        const bool user = (ap10 & 2) != 0;
        t.priv_read = true;
        t.priv_write = !ro;
        t.user_read = user;
        t.user_write = user && !ro;
        return;
    }
    switch ((ap2 << 2) | ap10) {
        case 0: t.priv_read = t.priv_write = t.user_read = t.user_write = false; break;
        case 1: t.priv_read = t.priv_write = true; t.user_read = t.user_write = false; break;
        case 2: t.priv_read = t.priv_write = t.user_read = true; t.user_write = false; break;
        case 3: t.priv_read = t.priv_write = t.user_read = t.user_write = true; break;
        case 5: t.priv_read = true; t.priv_write = t.user_read = t.user_write = false; break;
        case 6:
        case 7: t.priv_read = t.user_read = true; t.priv_write = t.user_write = false; break;
        default: t.priv_read = t.priv_write = t.user_read = t.user_write = false; break;  // 100: reserved
    }
}

// Whether `t` allows `access` at the given privilege (a manager domain allows everything but execute-never).
inline bool permitted(const Translation& t, Access access, bool user) {
    if (access == Access::Execute) {
        return t.execute && (t.manager || (user ? t.user_read : t.priv_read));
    }
    if (t.manager) {
        return true;
    }
    if (access == Access::Write) {
        return user ? t.user_write : t.priv_write;
    }
    return user ? t.user_read : t.priv_read;
}

// Translates `va`. With the MMU off, VA = PA and every data access is Strongly-ordered (B3.2.1); instruction fetches
// are Normal. A fault leaves `out` unspecified.
template <class ReadPhys>
Fault translate(const CpuState& s, uint32_t va, Access access, bool user, ReadPhys&& read_phys, Translation* out) {
    Translation t;
    if ((s.cp15.sctlr & kSctlrM) == 0) {
        t.pa = va;
        t.page_mask = 0xFFF;
        t.type = access == Access::Execute ? MemType::Normal : MemType::StronglyOrdered;
        *out = t;
        return {};
    }
    // TTBCR.N splits the space: VAs whose top N bits are clear walk TTBR0's table (16 KB >> N, indexed by
    // VA[31-N:20]); the rest walk TTBR1's full 16 KB table (indexed by VA[31:20]).
    const uint32_t n = s.cp15.ttbcr & 7;
    uint32_t l1_addr = 0;
    if (n != 0 && (va >> (32 - n)) != 0) {
        l1_addr = (s.cp15.ttbr1 & 0xFFFFC000) | ((va >> 20) << 2);
    } else {
        const uint32_t base_mask = ~((uint32_t(1) << (14 - n)) - 1);
        l1_addr = (s.cp15.ttbr0 & base_mask) | (((va << n) >> (20 + n)) << 2);
    }
    uint32_t l1 = 0;
    if (!read_phys(l1_addr, &l1)) {
        return {fs::kWalkExternalL1, 0};
    }
    uint32_t domain = 0;
    uint32_t ap2 = 0, ap10 = 0, tex = 0, c = 0, b = 0;
    bool section = true;
    switch (l1 & 3) {
        case 0:
            return {fs::kTranslationSection, 0};
        case 1: {
            section = false;
            domain = (l1 >> 5) & 0xF;
            const uint32_t l2_addr = (l1 & 0xFFFFFC00) | (((va >> 12) & 0xFF) << 2);
            uint32_t l2 = 0;
            if (!read_phys(l2_addr, &l2)) {
                return {fs::kWalkExternalL2, static_cast<uint8_t>(domain)};
            }
            if ((l2 & 3) == 0) {
                return {fs::kTranslationPage, static_cast<uint8_t>(domain)};
            }
            if ((l2 & 3) == 1) {  // large page, 64 KB
                t.pa = (l2 & 0xFFFF0000) | (va & 0xFFFF);
                t.page_mask = 0xFFFF;
                t.execute = (l2 & 0x8000) == 0;
                tex = (l2 >> 12) & 7;
            } else {  // small page, 4 KB
                t.pa = (l2 & 0xFFFFF000) | (va & 0xFFF);
                t.page_mask = 0xFFF;
                t.execute = (l2 & 1) == 0;
                tex = (l2 >> 6) & 7;
            }
            ap2 = (l2 >> 9) & 1;
            ap10 = (l2 >> 4) & 3;
            c = (l2 >> 3) & 1;
            b = (l2 >> 2) & 1;
            break;
        }
        default: {
            if (l1 & 0x40000) {  // supersection, 16 MB (domain 0)
                t.pa = (l1 & 0xFF000000) | (va & 0x00FFFFFF);
                t.page_mask = 0x00FFFFFF;
                domain = 0;
            } else {
                t.pa = (l1 & 0xFFF00000) | (va & 0x000FFFFF);
                t.page_mask = 0x000FFFFF;
                domain = (l1 >> 5) & 0xF;
            }
            t.execute = (l1 & 0x10) == 0;
            ap2 = (l1 >> 15) & 1;
            ap10 = (l1 >> 10) & 3;
            tex = (l1 >> 12) & 7;
            c = (l1 >> 3) & 1;
            b = (l1 >> 2) & 1;
            break;
        }
    }
    const auto dom = static_cast<uint8_t>(domain);
    switch ((s.cp15.dacr >> (2 * domain)) & 3) {
        case 1:
            break;
        case 3:
            t.manager = true;
            break;
        default:
            return {section ? fs::kDomainSection : fs::kDomainPage, dom};
    }
    if ((s.cp15.sctlr & kSctlrAfe) && (ap10 & 1) == 0) {
        return {section ? fs::kAccessFlagSection : fs::kAccessFlagPage, dom};
    }
    set_permissions(s, t, ap2, ap10);
    t.type = memory_type(s, tex, c, b);
    if (!permitted(t, access, user)) {
        return {section ? fs::kPermissionSection : fs::kPermissionPage, dom};
    }
    *out = t;
    return {};
}

}  // namespace sim::armv7
