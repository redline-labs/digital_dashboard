# The AVR core (AVRe+, up to 32 KB of flash): the instruction set, the machine that runs it with its devices and
# interrupts, a disassembler and a small assembler, and three engines with one contract -- an interpreter, the same
# loop over instructions decoded once, and a JIT that emits x86-64 through asmjit. tools/engine_diff holds the other two
# to the interpreter.
add_library(avr STATIC
    src/assembler.cpp
    src/disasm.cpp
    src/machine.cpp
    src/jit/engine.cpp
    src/jit/build_ir.cpp
    src/jit/trace.cpp
    src/jit/emit_x86_64.cpp
)
target_include_directories(avr PUBLIC include PRIVATE src)
target_link_libraries(avr
    PUBLIC
        sim_common
        sim_common_jit
        spdlog::spdlog
    PRIVATE
        asmjit::asmjit
)

# The core as the shared debugger sees it, for a board's target to derive from.
add_library(avr_debug STATIC src/target.cpp)
target_link_libraries(avr_debug PUBLIC avr sim_common_debug)

# The core as the decompiler sees it: its instructions as P-code and its compiler's conventions. Apart from the core, so
# that a simulator that only runs does not carry Ghidra.
add_library(avr_decompile STATIC src/program.cpp)
target_link_libraries(avr_decompile PUBLIC avr sim_decompile)

# ---------------------------------------------------------------------- tests

add_executable(avr_test_core
    tests/test_isa.cpp
    tests/test_cpu.cpp
    tests/test_machine.cpp
    tests/test_semantics.cpp
)
target_link_libraries(avr_test_core PRIVATE avr mctest)
add_project_test(TARGET avr_test_core LABELS avr unit)

add_executable(avr_test_fuse tests/test_fuse.cpp)
target_link_libraries(avr_test_fuse PRIVATE avr mctest)
add_project_test(TARGET avr_test_fuse LABELS avr unit)

add_executable(avr_test_decompile tests/test_decompile.cpp)
target_link_libraries(avr_test_decompile PRIVATE avr_decompile mctest)
add_project_test(TARGET avr_test_decompile LABELS avr unit)

# Random programs on two engines, compared after every slice. The last run is an engine broken on purpose, which must
# be caught: a checker that cannot fail proves nothing.
add_executable(avr_engine_diff tools/engine_diff.cpp)
target_link_libraries(avr_engine_diff PRIVATE avr)
add_project_test(TARGET avr_engine_diff NAME avr_test_engine_diff_block LABELS avr slow
    ARGS --engine block --cases 4000)
add_project_test(TARGET avr_engine_diff NAME avr_test_engine_diff_jit LABELS avr slow
    ARGS --engine jit --cases 20000)
add_project_test(TARGET avr_engine_diff NAME avr_test_engine_diff_catches_broken LABELS avr slow
    ARGS --engine broken --cases 2000)

add_executable(avr_test_target tests/test_target.cpp)
target_link_libraries(avr_test_target PRIVATE avr_debug sim_common_debug_test mctest)
add_project_test(TARGET avr_test_target LABELS avr unit)
