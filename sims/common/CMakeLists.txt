# What every emulator is wired from: simulated time (Clock), the electrical net
# between parts (Net, Part, IrqLine), a CAN bus between simulated controllers
# (CanBus, CanNode, Tap), snapshot I/O, and the record of where a model is known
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

# What a firmware did while it was watched, as text: from any core's recorder to `sim study`.
add_library(sim_common_profile STATIC src/profile.cpp)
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
