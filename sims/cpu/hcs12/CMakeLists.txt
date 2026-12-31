# The Freescale HCS12 core (CPU12, as the S12CPUV2 runs it): the instruction
# set, the machine that runs it with its devices and interrupts, a
# disassembler, and three engines with one contract -- an interpreter, a
# decode-caching block engine, and a JIT that emits x86-64 through asmjit.
# tools/engine_diff holds the other two to the interpreter.
add_library(hcs12 STATIC
    src/disasm.cpp
    src/machine.cpp
    src/recorder.cpp
    src/jit/jit_cache.cpp
)
target_include_directories(hcs12 PUBLIC include)
target_link_libraries(hcs12
    PUBLIC
        sim_common
        sim_common_jit
        sim_common_profile
        spdlog::spdlog
    PRIVATE
        asmjit::asmjit
)

# The core as the shared debugger sees it, for a board's target to derive from.
add_library(hcs12_debug STATIC src/target.cpp)
target_link_libraries(hcs12_debug PUBLIC hcs12 sim_common_debug)

# The core as the decompiler sees it: its instructions as P-code, its compiler's conventions, and the routines of that
# compiler's library. Apart from the core, so that a simulator that only runs does not carry Ghidra.
add_library(hcs12_decompile STATIC
    src/program.cpp
    src/routines.cpp
)
target_link_libraries(hcs12_decompile PUBLIC hcs12 sim_decompile)

# ---------------------------------------------------------------------- tests

# The ISA, the three engines and the machine, without any firmware:
# hand-assembled programs and a flat memory map.
add_executable(hcs12_test_core
    tests/test_isa.cpp
    tests/test_semantics.cpp
    tests/test_engines.cpp
    tests/test_machine.cpp
    tests/test_recorder.cpp
)
target_link_libraries(hcs12_test_core PRIVATE hcs12 mctest)
add_project_test(TARGET hcs12_test_core LABELS hcs12 unit)

add_executable(hcs12_test_target tests/test_target.cpp)
target_link_libraries(hcs12_test_target PRIVATE hcs12_debug sim_common_debug_test mctest)
add_project_test(TARGET hcs12_test_target LABELS hcs12 unit)

add_executable(hcs12_test_lift tests/test_lift.cpp)
target_link_libraries(hcs12_test_lift PRIVATE hcs12 mctest)
add_project_test(TARGET hcs12_test_lift LABELS hcs12 unit)

add_executable(hcs12_test_decompile tests/test_decompile.cpp)
target_link_libraries(hcs12_test_decompile PRIVATE hcs12_decompile mctest)
add_project_test(TARGET hcs12_test_decompile LABELS hcs12 unit)

# Random programs on two engines, compared after every slice. The third run is
# an engine broken on purpose, which must be caught: a checker that cannot fail
# proves nothing.
add_executable(hcs12_engine_diff tools/engine_diff.cpp)
target_link_libraries(hcs12_engine_diff PRIVATE hcs12)
add_project_test(TARGET hcs12_engine_diff NAME hcs12_test_engine_diff_block LABELS hcs12 slow
    ARGS --engine block --cases 20000)
add_project_test(TARGET hcs12_engine_diff NAME hcs12_test_engine_diff_jit LABELS hcs12 slow
    ARGS --engine jit --cases 20000)
add_project_test(TARGET hcs12_engine_diff NAME hcs12_test_engine_diff_recorded LABELS hcs12 slow
    ARGS --engine recorded --cases 20000)
add_project_test(TARGET hcs12_engine_diff NAME hcs12_test_engine_diff_catches_broken LABELS hcs12 slow
    ARGS --engine broken --cases 2000)
