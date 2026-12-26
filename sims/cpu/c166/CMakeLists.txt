add_library(c166 STATIC
    src/cpu.cpp
    src/disasm.cpp
    src/machine.cpp
    src/recorder.cpp
    src/jit/engine.cpp
    src/jit/trace.cpp
    src/jit/build_ir.cpp
    src/jit/emit_x86_64.cpp
)
target_include_directories(c166 PUBLIC include PRIVATE src)
target_link_libraries(c166
    PUBLIC
        sim_common
        sim_common_profile
        sim_common_jit
        spdlog::spdlog
    PRIVATE
        asmjit::asmjit
)

# The core as the shared debugger sees it, for a board's target to derive from.
add_library(c166_debug STATIC src/target.cpp)
target_link_libraries(c166_debug PUBLIC c166 sim_common_debug)

# The core as the decompiler sees it: its instructions as P-code and its compiler's conventions. Apart from the core, so
# that a simulator that only runs does not carry Ghidra.
add_library(c166_decompile STATIC src/program.cpp)
target_link_libraries(c166_decompile PUBLIC c166 sim_decompile)

# ---------------------------------------------------------------------- tests

add_executable(c166_test_core
    tests/test_isa.cpp
    tests/test_machine.cpp
    tests/test_recorder.cpp
    tests/test_semantics.cpp
)
target_link_libraries(c166_test_core PRIVATE c166 mctest)
add_project_test(TARGET c166_test_core LABELS c166 unit)

add_executable(c166_test_decompile tests/test_decompile.cpp)
target_link_libraries(c166_test_decompile PRIVATE c166_decompile mctest)
add_project_test(TARGET c166_test_decompile LABELS c166 unit)

# Random programs on two engines, compared after every slice. The last run is an engine broken on purpose, which must
# be caught: a checker that cannot fail proves nothing.
add_executable(c166_engine_diff tools/engine_diff.cpp)
target_link_libraries(c166_engine_diff PRIVATE c166)
add_project_test(TARGET c166_engine_diff NAME c166_test_engine_diff_block LABELS c166 slow
    ARGS --engine block --cases 1000)
add_project_test(TARGET c166_engine_diff NAME c166_test_engine_diff_jit LABELS c166 slow
    ARGS --engine jit --cases 6000)
add_project_test(TARGET c166_engine_diff NAME c166_test_engine_diff_recorded LABELS c166 slow
    ARGS --engine recorded --cases 1000)
add_project_test(TARGET c166_engine_diff NAME c166_test_engine_diff_catches_broken LABELS c166 slow
    ARGS --engine broken --cases 500)

add_executable(c166_test_target tests/test_target.cpp)
target_link_libraries(c166_test_target PRIVATE c166_debug sim_common_debug_test mctest)
add_project_test(TARGET c166_test_target LABELS c166 unit)
