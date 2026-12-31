# The RaceGrade TC8 thermocouple amplifier, emulated: its MC9S12P32 (sims/soc/mc9s12p), what is on its converter's
# inputs, and its verbs (docs/sims/racegrade_tc8.md).
#
# No target code is in the tree: the images it runs are read off a unit and kept outside.
#
# Layers, each including only those below it:
#   board/   the board: the amplifiers and the thermistor, what is wired to which input, and its signals
#   top/     the whole system: the debug target, and the board as the host takes it (spec.h)

add_library(racegrade_tc8_board STATIC board/tc8.cpp)
# Included as "racegrade_tc8/board/tc8.h".
target_include_directories(racegrade_tc8_board PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(racegrade_tc8_board PUBLIC mc9s12p)

add_library(racegrade_tc8_top STATIC top/spec.cpp)
target_link_libraries(racegrade_tc8_top PUBLIC racegrade_tc8_board hcs12_debug sim_host)

# Its part of the `sim` executable (sims/app).
add_library(racegrade_tc8_verbs STATIC study.cpp)
target_link_libraries(racegrade_tc8_verbs PUBLIC racegrade_tc8_top hcs12_decompile sim_study sim_host_verbs core cli)

# The board with small programs assembled in the tests: no image needed.
add_executable(racegrade_tc8_test_board tests/test_board.cpp)
target_link_libraries(racegrade_tc8_test_board PRIVATE racegrade_tc8_top mctest)
add_project_test(TARGET racegrade_tc8_test_board LABELS racegrade_tc8 unit)

# An image read off a unit, kept outside the tree; the tests that need it skip without.
set(RACEGRADE_TC8_FLASH "" CACHE FILEPATH "a raw image of a RaceGrade TC8's flash, $8000-$FFFF")
set(_racegrade_tc8_images "--flash=${RACEGRADE_TC8_FLASH}")

# The firmware against the maker's specification sheet and the E888 DBC.
add_executable(racegrade_tc8_test_firmware tests/test_firmware.cpp)
target_link_libraries(racegrade_tc8_test_firmware PRIVATE racegrade_tc8_top dbc_motec_e888_rev1 mctest)
add_project_test(TARGET racegrade_tc8_test_firmware LABELS racegrade_tc8 unit ARGS ${_racegrade_tc8_images})

# serve in-process over zenoh. Skips without the image or a zenoh session.
add_executable(racegrade_tc8_test_serve tests/test_serve.cpp)
target_link_libraries(racegrade_tc8_test_serve PRIVATE racegrade_tc8_top dbc_motec_e888_rev1 mctest_options zenoh_pub_sub schemas capnp spdlog::spdlog)
add_project_test(TARGET racegrade_tc8_test_serve LABELS racegrade_tc8 net slow ARGS ${_racegrade_tc8_images})

# The engines on the real firmware. A measurement, not a test.
add_executable(racegrade_tc8_bench bench/bench_core.cpp)
target_link_libraries(racegrade_tc8_bench PRIVATE racegrade_tc8_top core)
set_target_properties(racegrade_tc8_bench PROPERTIES EXCLUDE_FROM_ALL TRUE)
