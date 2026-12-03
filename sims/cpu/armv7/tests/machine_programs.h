// Generated from the assembly beside each word, by arm-none-eabi-as (13.3) for a Cortex-A9; the words are
// checked in so the build needs no ARM toolchain. Each program starts at offset 0 of its own section.
#pragma once

#include <cstdint>

namespace sim::armv7::machine_programs {

// locked_increment (A32)
inline constexpr uint32_t locked_increment[] = {
    0xe1903f9f,  // +00 ldrex r3, [r0]
    0xe3530000,  // +04 cmp r3, #0
    0x1320f002,  // +08 wfene
    0x1afffffb,  // +0c bne 0 <.text>
    0xe3a03001,  // +10 mov r3, #1
    0xe1804f93,  // +14 strex r4, r3, [r0]
    0xe3540000,  // +18 cmp r4, #0
    0x1afffff7,  // +1c bne 0 <.text>
    0xf57ff05f,  // +20 dmb sy
    0xe5915000,  // +24 ldr r5, [r1]
    0xe2855001,  // +28 add r5, r5, #1
    0xe5815000,  // +2c str r5, [r1]
    0xf57ff05f,  // +30 dmb sy
    0xe3a03000,  // +34 mov r3, #0
    0xe5803000,  // +38 str r3, [r0]
    0xf57ff04f,  // +3c dsb sy
    0xe320f004,  // +40 sev
    0xe2522001,  // +44 subs r2, r2, #1
    0x1affffec,  // +48 bne 0 <.text>
    0xe320f003,  // +4c wfi
    0xeafffffd,  // +50 b 4c <.text+0x4c>
};

// unlocked_increment (A32)
inline constexpr uint32_t unlocked_increment[] = {
    0xe5915000,  // +00 ldr r5, [r1]
    0xe2855001,  // +04 add r5, r5, #1
    0xe320f000,  // +08 nop {0}
    0xe320f000,  // +0c nop {0}
    0xe5815000,  // +10 str r5, [r1]
    0xe2522001,  // +14 subs r2, r2, #1
    0x1afffff8,  // +18 bne 0 <.text>
    0xe320f003,  // +1c wfi
    0xeafffffd,  // +20 b 1c <.text+0x1c>
};

// wait_for_flag (A32)
inline constexpr uint32_t wait_for_flag[] = {
    0xe5901000,  // +00 ldr r1, [r0]
    0xe3510000,  // +04 cmp r1, #0
    0x0320f002,  // +08 wfeeq
    0x0afffffb,  // +0c beq 0 <.text>
    0xe3a09009,  // +10 mov r9, #9
    0xe320f003,  // +14 wfi
    0xeafffffd,  // +18 b 14 <.text+0x14>
};

// set_flag (A32)
inline constexpr uint32_t set_flag[] = {
    0xe3a01001,  // +00 mov r1, #1
    0xe5801000,  // +04 str r1, [r0]
    0xf57ff04f,  // +08 dsb sy
    0xe320f004,  // +0c sev
    0xe320f003,  // +10 wfi
    0xeafffffd,  // +14 b 10 <.text+0x10>
};

// patch_own_code (A32)
inline constexpr uint32_t patch_own_code[] = {
    0xea000000,  // +00 b 8 <.text+0x8>
    0xe5801000,  // +04 str r1, [r0]
    0xe3a02001,  // +08 mov r2, #1
    0xe2833001,  // +0c add r3, r3, #1
    0xe3530002,  // +10 cmp r3, #2
    0x1afffffa,  // +14 bne 4 <.text+0x4>
    0xeafffffe,  // +18 b 18 <.text+0x18>
};

// sleep_then_count (A32)
inline constexpr uint32_t sleep_then_count[] = {
    0xe320f003,  // +00 wfi
    0xe2866001,  // +04 add r6, r6, #1
    0xeafffffe,  // +08 b 8 <.text+0x8>
};

// irq_handler_count (A32)
inline constexpr uint32_t irq_handler_count[] = {
    0xe2877001,  // +00 add r7, r7, #1
    0xe25ef004,  // +04 subs pc, lr, #4
};

// device_access (A32)
inline constexpr uint32_t device_access[] = {
    0xe5801000,  // +00 str r1, [r0]
    0xe5c02005,  // +04 strb r2, [r0, #5]
    0xe1c030ba,  // +08 strh r3, [r0, #10]
    0xe5904010,  // +0c ldr r4, [r0, #16]
    0xe1d051b2,  // +10 ldrh r5, [r0, #18]
    0xe5906001,  // +14 ldr r6, [r0, #1]
    0xeafffffe,  // +18 b 18 <.text+0x18>
};

}  // namespace sim::armv7::machine_programs
