# The Grayhill 3K CANopen keypad, emulated: its ATmega32C1 (sims/soc/atmega32c1), the keys and the indicators on its
# board, and its verbs (docs/sims/grayhill3k.md).
#
# No target code is in the tree: the images it runs are read off a keypad (tools/grayhill_flash_dump) and kept outside.
#
# Layers, each including only those below it (sims/tools/check_layers.py):
#   board/   the board: its wiring, per variant, as constexpr tables, and what the pins mean
#   top/     the whole system: the debug target, the agent methods, serve

add_library(grayhill3k_board STATIC board/keypad.cpp)
# Included as "grayhill3k/board/keypad.h".
target_include_directories(grayhill3k_board PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(grayhill3k_board PUBLIC atmega32c1)

add_library(grayhill3k_top STATIC top/served.cpp top/target.cpp)
target_link_libraries(grayhill3k_top PUBLIC grayhill3k_board sim_host)

# Its part of the `sim` executable (sims/app).
add_library(grayhill3k_verbs STATIC verbs.cpp)
target_link_libraries(grayhill3k_verbs PUBLIC grayhill3k_top core cli node_health zenoh_pub_sub)

# The board with small programs assembled in the tests: no image needed.
add_executable(grayhill3k_test_board tests/test_board.cpp)
target_link_libraries(grayhill3k_test_board PRIVATE grayhill3k_top mctest)
add_project_test(TARGET grayhill3k_test_board LABELS grayhill3k unit)

# Images read off a keypad, kept outside the tree; the tests that need them skip without.
set(GRAYHILL3K_FLASH "" CACHE FILEPATH "a raw image of a Grayhill 3K keypad's flash")
set(GRAYHILL3K_EEPROM "" CACHE FILEPATH "a raw image of the same 15-key keypad's EEPROM")
set(_grayhill3k_env "GRAYHILL3K_FLASH=${GRAYHILL3K_FLASH};GRAYHILL3K_EEPROM=${GRAYHILL3K_EEPROM}")

add_executable(grayhill3k_test_firmware tests/test_firmware.cpp)
target_link_libraries(grayhill3k_test_firmware PRIVATE grayhill3k_top mctest)
add_project_test(TARGET grayhill3k_test_firmware LABELS grayhill3k unit)
set_tests_properties(grayhill3k_test_firmware PROPERTIES ENVIRONMENT "${_grayhill3k_env}")

# grayhill_keypad_reconfigure's plan for the shipped example, applied to the firmware. The other EEPROM image is of a
# keypad that already is as the example says; with it the two EEPROMs are compared.
set(GRAYHILL3K_EEPROM_CONFIGURED "" CACHE FILEPATH
    "a raw image of the EEPROM of a keypad set up as configs/grayhill_keypad/reconfigure.example.yaml says")
add_executable(grayhill3k_test_reconfigure tests/test_reconfigure.cpp)
target_link_libraries(grayhill3k_test_reconfigure PRIVATE grayhill3k_top grayhill_reconfigure mctest)
target_compile_definitions(grayhill3k_test_reconfigure PRIVATE
    GRAYHILL_EDS_PATH="${CMAKE_SOURCE_DIR}/eds/grayhill/DS401_3K_C.eds"
    GRAYHILL_EXAMPLE_CONFIG="${CMAKE_SOURCE_DIR}/configs/grayhill_keypad/reconfigure.example.yaml")
add_project_test(TARGET grayhill3k_test_reconfigure LABELS grayhill3k grayhill unit)
set_tests_properties(grayhill3k_test_reconfigure PROPERTIES ENVIRONMENT
    "${_grayhill3k_env};GRAYHILL3K_EEPROM_CONFIGURED=${GRAYHILL3K_EEPROM_CONFIGURED}")

# serve in-process over zenoh, with nodes/grayhill_keypad's side of the conversation. Skips without the images or a
# zenoh session.
add_executable(grayhill3k_test_serve tests/test_serve.cpp)
target_link_libraries(grayhill3k_test_serve PRIVATE grayhill3k_top zenoh_pub_sub schemas capnp spdlog::spdlog)
add_project_test(TARGET grayhill3k_test_serve LABELS grayhill3k net slow ENVIRONMENT ${_grayhill3k_env})

find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
    add_test(NAME grayhill3k_test_layers
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/sims/tools/check_layers.py ${CMAKE_CURRENT_SOURCE_DIR})
    set_tests_properties(grayhill3k_test_layers PROPERTIES LABELS "grayhill3k;unit")
endif()

# The engines on the real firmware. A measurement, not a test.
add_executable(grayhill3k_bench bench/bench_core.cpp)
target_link_libraries(grayhill3k_bench PRIVATE grayhill3k_top core)
set_target_properties(grayhill3k_bench PROPERTIES EXCLUDE_FROM_ALL TRUE)
