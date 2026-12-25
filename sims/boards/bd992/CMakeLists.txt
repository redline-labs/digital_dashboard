# The Trimble BD992 (a GNSS receiver on a Zynq-7010), emulated: the board (sims/soc/zynq7000 on sims/cpu/armv7, the
# flash, the parts on its I2C bus, the programmable logic as far as the firmware needs it) and its verbs.
#
# No firmware is in the tree: the .timg it runs is the vendor's, kept outside it (BD992_TIMG).
#
# Layers, each including only those below it (sims/tools/check_layers.py):
#   board/   the BD992 board
#   top/     the whole system: the debug target, the agent methods, serve

add_library(bd992_sim_board STATIC board/baseband.cpp board/bd992.cpp board/pl.cpp)
# Included as "bd992/board/bd992.h".
target_include_directories(bd992_sim_board PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(bd992_sim_board PUBLIC zynq7000 sim_spi_nor sim_ns16550 sim_i2c_regs sim_eth_phy sim_timg)

add_library(bd992_sim_top STATIC top/served.cpp top/target.cpp)
target_link_libraries(bd992_sim_top PUBLIC bd992_sim_board sim_host sim_host_net)

# Its part of the `sim` executable (sims/app).
add_library(bd992_verbs STATIC verbs.cpp)
target_link_libraries(bd992_verbs PUBLIC bd992_sim_top core cli node_health zenoh_pub_sub)

add_executable(bd992_sim_test_board tests/test_board.cpp)
target_link_libraries(bd992_sim_test_board PRIVATE bd992_sim_board sim_timg_synthetic mctest)
add_project_test(TARGET bd992_sim_test_board LABELS bd992_sim unit)

set(BD992_TIMG "" CACHE FILEPATH "a BD992 .timg (the vendor's firmware, kept outside the tree)")
add_executable(bd992_sim_test_boot tests/test_boot.cpp)
target_link_libraries(bd992_sim_test_boot PRIVATE bd992_sim_board mctest)
add_project_test(TARGET bd992_sim_test_boot LABELS bd992_sim slow ENVIRONMENT "BD992_TIMG=${BD992_TIMG}")

# The firmware's CAN: moved onto the pins by its own serial command, then its J1939 address claim and an answer
# to a request. Slow; skips without BD992_TIMG.
add_executable(bd992_sim_test_can tests/test_can.cpp)
target_link_libraries(bd992_sim_test_can PRIVATE bd992_sim_board mctest)
add_project_test(TARGET bd992_sim_test_can LABELS bd992_sim slow ENVIRONMENT "BD992_TIMG=${BD992_TIMG}")

# The firmware's Ethernet: its MAC from the EEPROM, a DHCP lease, a TCP connection to its stream port. Slow;
# skips without BD992_TIMG.
add_executable(bd992_sim_test_ethernet tests/test_ethernet.cpp)
target_link_libraries(bd992_sim_test_ethernet PRIVATE bd992_sim_board sim_host_net mctest)
add_project_test(TARGET bd992_sim_test_ethernet LABELS bd992_sim slow ENVIRONMENT "BD992_TIMG=${BD992_TIMG}")

# The JIT held to the block engine on the vendor's firmware, register for register, into the application. Slow;
# skips without BD992_TIMG.
add_executable(bd992_sim_test_engines tests/test_engines.cpp)
target_link_libraries(bd992_sim_test_engines PRIVATE bd992_sim_board mctest)
add_project_test(TARGET bd992_sim_test_engines LABELS bd992_sim slow ENVIRONMENT "BD992_TIMG=${BD992_TIMG}")

# The shared debugger on the BD992 through its agent methods: a breakpoint at the application's entry, registers
# and disassembly on the core that stopped, a step, a data watch on a PL UART register, a snapshot that replays the
# same. Slow; skips without BD992_TIMG.
add_executable(bd992_sim_test_debug tests/test_debug.cpp)
target_link_libraries(bd992_sim_test_debug PRIVATE bd992_sim_top sim_timg mctest)
add_project_test(TARGET bd992_sim_test_debug LABELS bd992_sim slow ENVIRONMENT "BD992_TIMG=${BD992_TIMG}")

find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
    add_test(NAME bd992_sim_test_layers
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/sims/tools/check_layers.py ${CMAKE_CURRENT_SOURCE_DIR})
    set_tests_properties(bd992_sim_test_layers PROPERTIES LABELS "bd992_sim;unit")
endif()
