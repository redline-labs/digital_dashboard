# The Trimble BD992 (a GNSS receiver on a Zynq-7010), emulated: the board (sims/soc/zynq7000 on sims/cpu/armv7, the
# flash, the parts on its I2C bus, the programmable logic as far as the firmware needs it) and its verbs.
#
# No firmware is in the tree: the .timg it runs is the vendor's, kept outside it (BD992_TIMG).
#
# Layers, each including only those below it:
#   board/   the BD992 board
#   top/     the whole system: the debug target, and the board as the host takes it (spec.h)

add_library(bd992_sim_board STATIC board/baseband.cpp board/bd992.cpp board/pl.cpp)
# Included as "bd992/board/bd992.h".
target_include_directories(bd992_sim_board PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(bd992_sim_board PUBLIC zynq7000 sim_spi_nor sim_ns16550 sim_i2c_regs sim_eth_phy sim_timg)

add_library(bd992_sim_top STATIC top/spec.cpp top/target.cpp)
target_link_libraries(bd992_sim_top PUBLIC bd992_sim_board armv7_debug sim_host sim_host_net)

# Its part of the `sim` executable (sims/app).
add_library(bd992_verbs STATIC study.cpp verbs.cpp)
target_link_libraries(bd992_verbs PUBLIC bd992_sim_top armv7_decompile sim_study sim_timg sim_host_verbs core cli)

add_executable(bd992_sim_test_board tests/test_board.cpp)
target_link_libraries(bd992_sim_test_board PRIVATE bd992_sim_board sim_timg_synthetic mctest)
add_project_test(TARGET bd992_sim_test_board LABELS bd992_sim unit)

# The board as the host takes it, on a container made up in the test: no firmware needed.
add_executable(bd992_sim_test_spec tests/test_spec.cpp)
target_link_libraries(bd992_sim_test_spec PRIVATE bd992_sim_top sim_timg_synthetic mctest)
add_project_test(TARGET bd992_sim_test_spec LABELS bd992_sim unit)

# `sim study bd992`, on an application of three functions made up in the test.
add_executable(bd992_sim_test_study tests/test_study.cpp)
target_link_libraries(bd992_sim_test_study PRIVATE bd992_verbs sim_timg_synthetic mctest)
add_project_test(TARGET bd992_sim_test_study LABELS bd992_sim study unit)

set(BD992_TIMG "" CACHE FILEPATH "a BD992 .timg (the vendor's firmware, kept outside the tree)")
add_executable(bd992_sim_test_boot tests/test_boot.cpp)
target_link_libraries(bd992_sim_test_boot PRIVATE bd992_sim_board mctest)
add_project_test(TARGET bd992_sim_test_boot LABELS bd992_sim slow ARGS "--timg=${BD992_TIMG}")

# The firmware's CAN: moved onto the pins by its own serial command, then its J1939 address claim and an answer
# to a request. Slow; skips without BD992_TIMG.
add_executable(bd992_sim_test_can tests/test_can.cpp)
target_link_libraries(bd992_sim_test_can PRIVATE bd992_sim_board mctest)
add_project_test(TARGET bd992_sim_test_can LABELS bd992_sim slow ARGS "--timg=${BD992_TIMG}")

# The firmware's Ethernet: its MAC from the EEPROM, a DHCP lease, a TCP connection to its stream port. Slow;
# skips without BD992_TIMG.
add_executable(bd992_sim_test_ethernet tests/test_ethernet.cpp)
target_link_libraries(bd992_sim_test_ethernet PRIVATE bd992_sim_board sim_host_net mctest)
add_project_test(TARGET bd992_sim_test_ethernet LABELS bd992_sim slow ARGS "--timg=${BD992_TIMG}")

# The JIT held to the block engine on the vendor's firmware, register for register, into the application. Slow;
# skips without BD992_TIMG.
add_executable(bd992_sim_test_engines tests/test_engines.cpp)
target_link_libraries(bd992_sim_test_engines PRIVATE bd992_sim_board mctest)
add_project_test(TARGET bd992_sim_test_engines LABELS bd992_sim slow ARGS "--timg=${BD992_TIMG}")

# The shared debugger on the BD992 through its agent methods: a breakpoint at the application's entry, registers
# and disassembly on the core that stopped, a step, a data watch on a PL UART register, a snapshot that replays the
# same. Slow; skips without BD992_TIMG.
add_executable(bd992_sim_test_debug tests/test_debug.cpp)
target_link_libraries(bd992_sim_test_debug PRIVATE bd992_sim_top sim_timg mctest)
add_project_test(TARGET bd992_sim_test_debug LABELS bd992_sim slow ARGS "--timg=${BD992_TIMG}")
