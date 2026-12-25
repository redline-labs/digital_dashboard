# The Turbosmart Black Box (TS-0305-1001, an electronic wastegate controller), emulated: its XC2331D
# (sims/soc/xc2300d), the settings EEPROM, the analog, PWM and serial inputs, and its verbs
# (docs/sims/blackbox.md).
#
# No target code is in the tree: the flash it runs is read off a unit and kept outside.
#
# Layers, each including only those below it (sims/tools/check_layers.py):
#   board/   the board: its wiring as constexpr tables, and the parts on it
#   top/     the whole system: the debug target, the agent methods, serve

add_library(blackbox_board STATIC board/blackbox.cpp)
# Included as "blackbox/board/blackbox.h".
target_include_directories(blackbox_board PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(blackbox_board PUBLIC xc2300d sim_spi_eeprom)

add_library(blackbox_top STATIC top/served.cpp top/target.cpp)
target_link_libraries(blackbox_top PUBLIC blackbox_board sim_host)

# Its part of the `sim` executable (sims/app).
add_library(blackbox_verbs STATIC verbs.cpp study.cpp)
target_link_libraries(blackbox_verbs PUBLIC blackbox_top c166_decompile sim_study core cli node_health zenoh_pub_sub)

# The board with small programs written in the tests: no image needed.
add_executable(blackbox_test_board tests/test_board.cpp)
target_link_libraries(blackbox_test_board PRIVATE blackbox_top mctest)
add_project_test(TARGET blackbox_test_board LABELS blackbox unit)

# A flash dump read off a unit, kept outside the tree; the tests that need it skip without.
set(BLACKBOX_DUMP "" CACHE PATH "a directory with a Black Box's flash dump (flash_C00000.bin and the others)")

add_executable(blackbox_test_firmware tests/test_firmware.cpp)
target_link_libraries(blackbox_test_firmware PRIVATE blackbox_top mctest)
add_project_test(TARGET blackbox_test_firmware LABELS blackbox unit)
set_tests_properties(blackbox_test_firmware PROPERTIES ENVIRONMENT "BLACKBOX_DUMP=${BLACKBOX_DUMP}")

# serve in-process over zenoh. Skips without the dump or a zenoh session.
add_executable(blackbox_test_serve tests/test_serve.cpp)
target_link_libraries(blackbox_test_serve PRIVATE blackbox_top zenoh_pub_sub schemas capnp spdlog::spdlog)
add_project_test(TARGET blackbox_test_serve LABELS blackbox net slow ENVIRONMENT "BLACKBOX_DUMP=${BLACKBOX_DUMP}")

find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
    add_test(NAME blackbox_test_layers
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/sims/tools/check_layers.py ${CMAKE_CURRENT_SOURCE_DIR})
    set_tests_properties(blackbox_test_layers PROPERTIES LABELS "blackbox;unit")
endif()

# The engines on the real firmware. A measurement, not a test.
add_executable(blackbox_bench bench/bench_core.cpp)
target_link_libraries(blackbox_bench PRIVATE blackbox_top)
set_target_properties(blackbox_bench PROPERTIES EXCLUDE_FROM_ALL TRUE)
