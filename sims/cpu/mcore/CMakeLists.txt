# The Motorola/Freescale M·CORE M340: the instruction set, a disassembler and a small assembler for programs written in
# C++, and the interpreter.
add_library(mcore STATIC
    src/isa.cpp
)
target_include_directories(mcore PUBLIC include PRIVATE src)
target_link_libraries(mcore PUBLIC sim_common)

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
