# The Motorola/Freescale M·CORE M340: the instruction set, a disassembler and a small assembler for programs written in
# C++, and the interpreter.
add_library(mcore STATIC
    src/bad_access.cpp
    src/cache.cpp
    src/code_scan.cpp
    src/data_access.cpp
    src/isa.cpp
    src/jit/asmjit_support.cpp
    src/jit/assembler_aarch64.cpp
    src/jit/assembler_x86_64.cpp
    src/jit/chain_links.cpp
    src/jit/cost_analysis.cpp
    src/jit/engine.cpp
    src/jit/native_forms.cpp
    src/jit/translator.cpp
    src/last_bus_word.cpp
    src/machine.cpp
    src/memory_map.cpp
    src/mpu.cpp
)
target_include_directories(mcore PUBLIC include PRIVATE src)
target_link_libraries(mcore
    PUBLIC
        sim_common
        sim_common_jit
        sim_common_profile
    PRIVATE
        asmjit::asmjit
)

# The core as the shared debugger sees it, for a board's target to derive from.
add_library(mcore_debug STATIC src/target.cpp)
target_link_libraries(mcore_debug PUBLIC mcore sim_common_debug)

# The core as the decompiler sees it: its instructions as P-code and its compilers' conventions. Apart from the core, so
# that what only runs a program does not link Ghidra.
add_library(mcore_decompile STATIC src/program.cpp)
target_link_libraries(mcore_decompile PUBLIC mcore sim_decompile)

# ---------------------------------------------------------------------- tests

# Each instruction against the manual, from programs assembled in the tests.
add_executable(mcore_test_core tests/test_cpu.cpp)
target_link_libraries(mcore_test_core PRIVATE mcore mctest)
add_project_test(TARGET mcore_test_core LABELS mcore unit)

# What each instruction is as P-code, against the interpreter.
add_executable(mcore_test_semantics tests/test_semantics.cpp)
target_link_libraries(mcore_test_semantics PRIVATE mcore mctest)
add_project_test(TARGET mcore_test_semantics LABELS mcore unit)

add_executable(mcore_test_decompile tests/test_decompile.cpp)
target_link_libraries(mcore_test_decompile PRIVATE mcore_decompile mctest)
add_project_test(TARGET mcore_test_decompile LABELS mcore unit)

# The machine: what its exceptions do, and time, devices, protection and debugging.
add_executable(mcore_test_exceptions tests/test_exceptions.cpp)
target_link_libraries(mcore_test_exceptions PRIVATE mcore mctest)
add_project_test(TARGET mcore_test_exceptions LABELS mcore unit)

add_executable(mcore_test_machine tests/test_machine.cpp)
target_link_libraries(mcore_test_machine PRIVATE mcore mctest)
add_project_test(TARGET mcore_test_machine LABELS mcore unit)

# What the cost model charges: with the code uncached, and with the cache on.
add_executable(mcore_test_cost tests/test_cost.cpp)
target_link_libraries(mcore_test_cost PRIVATE mcore mctest)
add_project_test(TARGET mcore_test_cost LABELS mcore unit)

add_executable(mcore_test_cache tests/test_cache.cpp)
target_link_libraries(mcore_test_cache PRIVATE mcore mctest)
add_project_test(TARGET mcore_test_cache LABELS mcore unit)

# The engines that keep what they made of the code, where the code changes.
add_executable(mcore_test_block_engine tests/test_block_engine.cpp)
target_link_libraries(mcore_test_block_engine PRIVATE mcore mctest)
add_project_test(TARGET mcore_test_block_engine LABELS mcore unit)

# The JIT: its translator and what its code holds back, and its engine in lockstep with the others.
add_executable(mcore_test_jit tests/test_jit.cpp)
target_include_directories(mcore_test_jit PRIVATE src)
target_link_libraries(mcore_test_jit PRIVATE mcore mctest asmjit::asmjit)
add_project_test(TARGET mcore_test_jit LABELS mcore unit)

add_executable(mcore_test_jit_lockstep tests/test_jit_lockstep.cpp)
target_link_libraries(mcore_test_jit_lockstep PRIVATE mcore mctest)
add_project_test(TARGET mcore_test_jit_lockstep LABELS mcore unit)

# Random programs on two engines, compared after every slice. The last run is an engine broken on purpose, which must be
# caught.
add_executable(mcore_engine_diff tools/engine_diff.cpp)
target_link_libraries(mcore_engine_diff PRIVATE mcore)
add_project_test(TARGET mcore_engine_diff NAME mcore_test_engine_diff_block LABELS mcore slow
    ARGS --engine block --cases 4000)
add_project_test(TARGET mcore_engine_diff NAME mcore_test_engine_diff_jit LABELS mcore slow
    ARGS --engine jit --cases 8000)
add_project_test(TARGET mcore_engine_diff NAME mcore_test_engine_diff_recorded LABELS mcore slow
    ARGS --engine recorded --cases 2000)
add_project_test(TARGET mcore_engine_diff NAME mcore_test_engine_diff_catches_broken LABELS mcore slow
    ARGS --engine broken --cases 200)

# The debugger's target, and what is recorded for `sim study`.
add_executable(mcore_test_target tests/test_target.cpp)
target_link_libraries(mcore_test_target PRIVATE mcore_debug sim_common_debug_test mctest)
add_project_test(TARGET mcore_test_target LABELS mcore unit)
