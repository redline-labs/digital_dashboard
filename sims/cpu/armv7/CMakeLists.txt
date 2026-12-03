# The ARM Cortex-A9 core as the Zynq-7000 carries it (ARMv7-A: ARM and Thumb-2, the short-descriptor MMU, VFPv3-D32
# and Advanced SIMD): the instruction set, the exceptions and the MMU, a disassembler, and the interpreter. The machine,
# the block engine and the JIT follow the e200's shape and are still to come.
add_library(armv7 STATIC
    src/decode_arm.cpp
    src/decode_thumb.cpp
    src/decode_vfp.cpp
    src/decode_neon.cpp
    src/disasm.cpp
    src/fp.cpp
    src/neon.cpp
    src/cpu_check.cpp
)
target_include_directories(armv7 PUBLIC include)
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

add_executable(armv7_test_core tests/test_core.cpp)
target_link_libraries(armv7_test_core PRIVATE armv7 mctest)
add_project_test(TARGET armv7_test_core LABELS armv7 unit)
