# The ARM Cortex-A9 core as the Zynq-7000 carries it (ARMv7-A: ARM and Thumb-2, the short-descriptor MMU, VFPv3-D32
# and Advanced SIMD): the instruction set, the exceptions and the MMU, a disassembler, the interpreter, and the machine
# that runs one to four cores on a 32-bit little-endian bus with the block engine and, on AArch64 and x86-64 hosts, a JIT.
add_library(armv7 STATIC
    src/decode_arm.cpp
    src/decode_thumb.cpp
    src/decode_vfp.cpp
    src/decode_neon.cpp
    src/disasm.cpp
    src/fp.cpp
    src/neon.cpp
    src/cpu_check.cpp
    src/machine.cpp
    src/profile.cpp
    src/jit/jit_cache.cpp
    src/jit/translator_aarch64.cpp
    src/jit/translator_x86_64.cpp
)
target_include_directories(armv7 PUBLIC include PRIVATE src)
target_link_libraries(armv7
    PUBLIC
        sim_common
        sim_common_jit
        spdlog::spdlog
    PRIVATE
        asmjit::asmjit
)
# The A9 has no fused multiply-add: a contracted a*b+c would round once where the part rounds twice.
target_compile_options(armv7 PRIVATE -ffp-contract=off)

# The core as the shared debugger sees it, for a board's target to derive from.
add_library(armv7_debug STATIC src/target.cpp)
target_link_libraries(armv7_debug PUBLIC armv7 sim_common_debug)

# The core as the decompiler sees it: its instructions as P-code and its compilers' conventions. Apart from the core, so
# that what only runs a program does not link Ghidra.
add_library(armv7_decompile STATIC src/program.cpp)
target_link_libraries(armv7_decompile PUBLIC armv7 sim_decompile)

add_executable(armv7_test_core tests/test_core.cpp)
target_link_libraries(armv7_test_core PRIVATE armv7 mctest)
add_project_test(TARGET armv7_test_core LABELS armv7 unit)

add_executable(armv7_test_decompile tests/test_decompile.cpp)
target_link_libraries(armv7_test_decompile PRIVATE armv7_decompile mctest)
add_project_test(TARGET armv7_test_decompile LABELS armv7 unit)

add_executable(armv7_test_semantics tests/test_semantics.cpp)
target_link_libraries(armv7_test_semantics PRIVATE armv7 mctest)
add_project_test(TARGET armv7_test_semantics LABELS armv7 unit)

add_executable(armv7_test_machine tests/test_machine.cpp)
target_link_libraries(armv7_test_machine PRIVATE armv7 mctest)
add_project_test(TARGET armv7_test_machine LABELS armv7 unit)

# The block engine and the JIT held to the interpreter on random two-core programs; `broken` proves the comparison
# can fail.
add_executable(armv7_engine_diff tools/engine_diff.cpp)
target_link_libraries(armv7_engine_diff PRIVATE armv7)
add_project_test(TARGET armv7_engine_diff NAME armv7_test_engine_diff_block LABELS armv7 slow
    ARGS --engine block --cases 3000)
add_project_test(TARGET armv7_engine_diff NAME armv7_test_engine_diff_jit LABELS armv7 slow
    ARGS --engine jit --cases 20000)
add_project_test(TARGET armv7_engine_diff NAME armv7_test_engine_diff_catches_broken LABELS armv7 slow
    ARGS --engine broken --cases 20)

add_executable(armv7_test_target tests/test_target.cpp)
target_link_libraries(armv7_test_target PRIVATE armv7_debug sim_common_debug_test mctest)
add_project_test(TARGET armv7_test_target LABELS armv7 unit)
