# The Freescale/NXP e200 core as the MPC55xx carry it (e200z6: 32-bit Book E,
# isel, the MAS-register MMU, the SPE's scalar single precision): the
# instruction set, the interrupts and the MMU, a disassembler and a small
# assembler for programs written in C++, and the machine that runs it with its
# devices on a 32-bit physical bus. The engines share one contract with the
# HC08's: an interpreter, a decode-caching block engine and a JIT.
add_library(e200 STATIC
    src/isa.cpp
    src/machine.cpp
    src/spe.cpp
    src/jit/assembler_aarch64.cpp
    src/jit/build_ir.cpp
    src/jit/emit_x86_64.cpp
    src/jit/engine.cpp
    src/jit/trace.cpp
    src/jit/translator.cpp
)
target_include_directories(e200 PUBLIC include PRIVATE src)
target_link_libraries(e200
    PUBLIC
        sim_common
        sim_common_jit
        spdlog::spdlog
    PRIVATE
        asmjit::asmjit
)

# The core as the shared debugger sees it, for a board's target to derive from.
add_library(e200_debug STATIC src/target.cpp)
target_link_libraries(e200_debug PUBLIC e200 sim_common_debug)

# The core as the decompiler sees it: its instructions as P-code and its compilers' conventions. Apart from the core, so
# that what only runs a program does not link Ghidra.
add_library(e200_decompile STATIC src/program.cpp)
target_link_libraries(e200_decompile PUBLIC e200 sim_decompile)

# ---------------------------------------------------------------------- tests

# The ISA, interrupts, MMU and SPE against a flat memory, from programs
# assembled in the tests.
add_executable(e200_test_core
    tests/test_cpu.cpp
    tests/test_machine.cpp
)
target_link_libraries(e200_test_core PRIVATE e200 mctest)
add_project_test(TARGET e200_test_core LABELS e200 unit)

# What each instruction computes, against the manuals, and its P-code against that.
add_executable(e200_test_semantics tests/test_semantics.cpp)
target_link_libraries(e200_test_semantics PRIVATE e200 mctest)
add_project_test(TARGET e200_test_semantics LABELS e200 unit)

# Random programs on the interpreter and another engine, compared at random
# points. The third run is an engine with a register corrupted on purpose, which
# must be caught: a checker that cannot fail proves nothing.
add_executable(e200_engine_diff tools/engine_diff.cpp)
target_link_libraries(e200_engine_diff PRIVATE e200)
add_project_test(TARGET e200_engine_diff NAME e200_test_engine_diff_block LABELS e200 slow
    ARGS --engine block --cases 20000)
add_project_test(TARGET e200_engine_diff NAME e200_test_engine_diff_jit LABELS e200 slow
    ARGS --engine jit --cases 20000)
add_project_test(TARGET e200_engine_diff NAME e200_test_engine_diff_catches_broken LABELS e200 slow
    ARGS --engine broken --cases 50)

add_executable(e200_test_target tests/test_target.cpp)
target_link_libraries(e200_test_target PRIVATE e200_debug sim_common_debug_test mctest)
add_project_test(TARGET e200_test_target LABELS e200 unit)

add_executable(e200_test_decompile tests/test_decompile.cpp)
target_link_libraries(e200_test_decompile PRIVATE e200_decompile mctest)
add_project_test(TARGET e200_test_decompile LABELS e200 unit)
