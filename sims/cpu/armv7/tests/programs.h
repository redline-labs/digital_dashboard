// Generated from the assembly beside each word, by arm-none-eabi-as (13.3) for a Cortex-A9; the words are
// checked in so the build needs no ARM toolchain. Each program starts at offset 0 of its own section.
#pragma once

#include <cstdint>

namespace sim::armv7::programs {

// load_store (A32)
inline constexpr uint32_t load_store[] = {
    0xe5901004,  // +00 ldr r1, [r0, #4]
    0xe5b02008,  // +04 ldr r2, [r0, #8]!
    0xe4903004,  // +08 ldr r3, [r0], #4
    0xe5401001,  // +0c strb r1, [r0, #-1]
    0xe1d040f2,  // +10 ldrsh r4, [r0, #2]
    0xe1c060d0,  // +14 ldrd r6, [r0]
    0xe92d400e,  // +18 push {r1, r2, r3, lr}
    0xe8bd0f00,  // +1c pop {r8, r9, sl, fp}
    0xe110c0b5,  // +20 ldrh ip, [r0, -r5]
};

// ldm_pc_thumb (A32)
inline constexpr uint32_t ldm_pc_thumb[] = {
    0xe8918004,  // +00 ldm r1, {r2, pc}
};

// unaligned_load (A32)
inline constexpr uint32_t unaligned_load[] = {
    0xe5901000,  // +00 ldr r1, [r0]
};

// svc_call (A32)
inline constexpr uint32_t svc_call[] = {
    0xe3a00001,  // +00 mov r0, #1
    0xef000012,  // +04 svc 0x00000012
    0xe3a01002,  // +08 mov r1, #2
};

// svc_return (A32)
inline constexpr uint32_t svc_return[] = {
    0xe1a0500e,  // +00 mov r5, lr
    0xe1b0f00e,  // +04 movs pc, lr
};

// banked (A32)
inline constexpr uint32_t banked[] = {
    0xe3a0da01,  // +00 mov sp, #4096 @ 0x1000
    0xe3a08001,  // +04 mov r8, #1
    0xf1020012,  // +08 cps #18
    0xe3a0da02,  // +0c mov sp, #8192 @ 0x2000
    0xf1020011,  // +10 cps #17
    0xe3a08002,  // +14 mov r8, #2
    0xe3a0da03,  // +18 mov sp, #12288 @ 0x3000
    0xf1020013,  // +1c cps #19
    0xe1a0900d,  // +20 mov r9, sp
    0xe1a0a008,  // +24 mov sl, r8
};

// irq_handler (A32)
inline constexpr uint32_t irq_handler[] = {
    0xe3a07007,  // +00 mov r7, #7
    0xe25ef004,  // +04 subs pc, lr, #4
};

// nops (A32)
inline constexpr uint32_t nops[] = {
    0xe3a00001,  // +00 mov r0, #1
    0xe3a01002,  // +04 mov r1, #2
    0xe3a02003,  // +08 mov r2, #3
};

// mmu_on (A32)
inline constexpr uint32_t mmu_on[] = {
    0xee020f10,  // +00 mcr 15, 0, r0, cr2, cr0, {0}
    0xee031f10,  // +04 mcr 15, 0, r1, cr3, cr0, {0}
    0xee112f10,  // +08 mrc 15, 0, r2, cr1, cr0, {0}
    0xe3822001,  // +0c orr r2, r2, #1
    0xee012f10,  // +10 mcr 15, 0, r2, cr1, cr0, {0}
    0xe5943000,  // +14 ldr r3, [r4]
    0xe5965000,  // +18 ldr r5, [r6]
};

// store_r1 (A32)
inline constexpr uint32_t store_r1[] = {
    0xe5801000,  // +00 str r1, [r0]
};

// load_r1 (A32)
inline constexpr uint32_t load_r1[] = {
    0xe5901000,  // +00 ldr r1, [r0]
};

// exclusives (A32)
inline constexpr uint32_t exclusives[] = {
    0xe1901f9f,  // +00 ldrex r1, [r0]
    0xe1802f93,  // +04 strex r2, r3, [r0]
    0xe1804f93,  // +08 strex r4, r3, [r0]
    0xe1905f9f,  // +0c ldrex r5, [r0]
    0xf57ff01f,  // +10 clrex
    0xe1806f93,  // +14 strex r6, r3, [r0]
};

// vfp_add (A32)
inline constexpr uint32_t vfp_add[] = {
    0xee300a81,  // +00 vadd.f32 s0, s1, s2
};

// vmrs_fpexc (A32)
inline constexpr uint32_t vmrs_fpexc[] = {
    0xeef80a10,  // +00 vmrs r0, fpexc
};

// neon_d64 (A32)
inline constexpr uint32_t neon_d64[] = {
    0xf2310802,  // +00 vadd.i64 d0, d1, d2
    0xf3313802,  // +04 vsub.i64 d3, d1, d2
    0xf3314011,  // +08 vqadd.u64 d4, d1, d1
    0xf2bc5091,  // +0c vshr.s64 d5, d1, #4
    0xf2276708,  // +10 vabd.s32 d6, d7, d8
    0xf2279718,  // +14 vaba.s32 d9, d7, d8
};

// neon_ldst (A32)
inline constexpr uint32_t neon_ldst[] = {
    0xf4200a8d,  // +00 vld1.32 {d0-d1}, [r0]!
    0xf401270f,  // +04 vst1.8 {d2}, [r1]
    0xf422434f,  // +08 vld2.16 {d4-d7}, [r2]
    0xf4a38c8f,  // +0c vld1.32 {d8[]}, [r3]
    0xf4a3948f,  // +10 vld1.16 {d9[2]}, [r3]
    0xf424a405,  // +14 vld3.8 {d10-d12}, [r4], r5
};

// neon_align (A32)
inline constexpr uint32_t neon_align[] = {
    0xf42007df,  // +00 vld1.64 {d0}, [r0 :64]
};

// cp15_ids (A32)
inline constexpr uint32_t cp15_ids[] = {
    0xee100f10,  // +00 mrc 15, 0, r0, cr0, cr0, {0}
    0xe3a01001,  // +04 mov r1, #1
    0xee401f10,  // +08 mcr 15, 2, r1, cr0, cr0, {0}
    0xee302f10,  // +0c mrc 15, 1, r2, cr0, cr0, {0}
    0xe3a01000,  // +10 mov r1, #0
    0xee401f10,  // +14 mcr 15, 2, r1, cr0, cr0, {0}
    0xee303f10,  // +18 mrc 15, 1, r3, cr0, cr0, {0}
    0xee104fb0,  // +1c mrc 15, 0, r4, cr0, cr0, {5}
};

// it_block (T32)
inline constexpr uint32_t it_block[] = {
    0xbf082000,  // +00 movs r0, #0 ; it eq
    0xbf142101,  // +04 moveq r1, #1 ; ite ne
    0x23032202,  // +08 movne r2, #2 ; moveq r3, #3
    0x43c6bf08,  // +0c it eq ; mvneq r6, r0
    0x2404bf1c,  // +10 itt ne ; movne r4, #4
    0x00003501,  // +14 addne r5, #1
};

// thumb_bl_blx (T32)
inline constexpr uint32_t thumb_bl_blx[] = {
    0xf801f000,  // +00 bl 6 <.text+0x6>
    0xf000bf00,  // +04 nop ; blx c <.text+0xc>
    0xbf00e802,  // +08 nop
    0xe3a09009,  // +0c mov r9, #9
};

// tbb (T32)
inline constexpr uint32_t tbb[] = {
    0xf000e8df,  // +00 tbb [pc, r0]
    0x05040302,  // +04 .word 0x05040302
    0x22022101,  // +08 movs r1, #1 ; movs r2, #2
    0x00002303,  // +0c movs r3, #3
};

}  // namespace sim::armv7::programs
