# What every emulator is wired from: simulated time (Clock), the electrical net
# between parts (Net, Part, IrqLine), a CAN bus between simulated controllers
# (CanBus, CanNode, Tap), a K-line (KLine), named places for faults (faults.h), snapshot I/O, and the record of where a model is known
# to be incomplete (model_gap), files and time conversions. No CPU and no device in particular -- sims/cpu/hc08,
# sims/cpu/e200 and sims/soc/gz60 sit on it, and sims/ assembles a whole product from
# them.
add_library(sim_common INTERFACE)
target_include_directories(sim_common INTERFACE include)
target_link_libraries(sim_common INTERFACE helpers spdlog::spdlog)

add_executable(sim_common_test_timed tests/test_timed.cpp)
target_link_libraries(sim_common_test_timed PRIVATE sim_common mctest)
add_project_test(TARGET sim_common_test_timed LABELS sim_common unit)

add_executable(sim_common_test_snapshot_io tests/test_snapshot_io.cpp)
target_link_libraries(sim_common_test_snapshot_io PRIVATE sim_common mctest)
add_project_test(TARGET sim_common_test_snapshot_io LABELS sim_common unit)

add_executable(sim_common_test_files_time tests/test_files_time.cpp)
target_link_libraries(sim_common_test_files_time PRIVATE sim_common mctest)
add_project_test(TARGET sim_common_test_files_time LABELS sim_common unit)

add_executable(sim_common_test_soc_map tests/test_soc_map.cpp)
target_link_libraries(sim_common_test_soc_map PRIVATE sim_common mctest)
add_project_test(TARGET sim_common_test_soc_map LABELS sim_common unit)

add_executable(sim_common_test_engine_diff tests/test_engine_diff.cpp)
target_link_libraries(sim_common_test_engine_diff PRIVATE sim_common mctest)
add_project_test(TARGET sim_common_test_engine_diff LABELS sim_common unit)

add_executable(sim_common_test_faults tests/test_faults.cpp)
target_link_libraries(sim_common_test_faults PRIVATE sim_common mctest)
add_project_test(TARGET sim_common_test_faults LABELS sim_common unit)

add_executable(sim_common_test_kline tests/test_kline.cpp)
target_link_libraries(sim_common_test_kline PRIVATE sim_common mctest)
add_project_test(TARGET sim_common_test_kline LABELS sim_common unit)

# What a debugger asks of a simulated device, and the names it uses: a DebugTarget, the firmware's symbols and C, the
# board's signals. The debugger itself is sims/host/debug; this is down here so that each core can have its own target
# (cpu/*/target.h) without knowing of it.
add_library(sim_common_debug STATIC
    src/debug/number.cpp
    src/debug/signals.cpp
    src/debug/source.cpp
    src/debug/symbols.cpp
)
target_link_libraries(sim_common_debug PUBLIC sim_common nlohmann_json::nlohmann_json)

add_executable(sim_common_test_core_target tests/test_core_target.cpp)
target_link_libraries(sim_common_test_core_target PRIVATE sim_common_debug mctest)
add_project_test(TARGET sim_common_test_core_target LABELS sim_common unit)

# tests/target_contract.h: what each core's target is held to.
add_library(sim_common_debug_test INTERFACE)
target_include_directories(sim_common_debug_test INTERFACE tests)
target_link_libraries(sim_common_debug_test INTERFACE sim_common_debug mctest)

# What a firmware did while it was watched: what every core's recorder is made of, and the text that goes from there to
# `sim study`.
add_library(sim_common_profile STATIC
    src/profile.cpp
    src/recorder.cpp
)
target_link_libraries(sim_common_profile PUBLIC sim_common)

add_executable(sim_common_test_profile tests/test_profile.cpp)
target_link_libraries(sim_common_test_profile PRIVATE sim_common_profile mctest)
add_project_test(TARGET sim_common_test_profile LABELS sim_common unit)

# The JIT's host side, shared by every core's JIT: W^X code memory (MAP_JIT on
# macOS, a double mapping elsewhere), the error the JIT layer throws, and a probe
# that assembles and runs a tiny host function -- so a host whose JIT cannot work
# fails one small test before any translator's.
add_library(sim_common_jit STATIC
    src/jit/code_memory.cpp
    src/jit/host_probe.cpp
)
target_include_directories(sim_common_jit PUBLIC include)
target_link_libraries(sim_common_jit PUBLIC spdlog::spdlog PRIVATE asmjit::asmjit)

add_executable(sim_common_test_jit_probe tests/test_jit_probe.cpp)
target_link_libraries(sim_common_test_jit_probe PRIVATE sim_common_jit mctest)
add_project_test(TARGET sim_common_test_jit_probe LABELS sim_common unit)
