# The Trimble BD992 (a GNSS receiver on a Zynq-7010), emulated: the board (sims/soc/zynq7000 on sims/cpu/armv7, the
# flash, the parts on its I2C bus, the programmable logic as far as the firmware needs it) and `bd992_sim run`.
#
# No firmware is in the tree: the .timg it runs is the vendor's, kept outside it (BD992_TIMG).
#
# Layers, each including only those below it (sims/tools/check_layers.py):
#   board/   the BD992 board

add_library(bd992_sim_board STATIC board/bd992.cpp board/pl.cpp)
# Included as "bd992/board/bd992.h".
target_include_directories(bd992_sim_board PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(bd992_sim_board PUBLIC zynq7000 sim_spi_nor sim_ns16550 sim_i2c_regs sim_timg)

add_executable(bd992_sim main.cpp verbs.cpp)
target_link_libraries(bd992_sim PRIVATE bd992_sim_board cli)

add_executable(bd992_sim_test_board tests/test_board.cpp)
target_link_libraries(bd992_sim_test_board PRIVATE bd992_sim_board mctest)
add_project_test(TARGET bd992_sim_test_board LABELS bd992_sim unit)

set(BD992_TIMG "" CACHE FILEPATH "a BD992 .timg (the vendor's firmware, kept outside the tree)")
add_executable(bd992_sim_test_boot tests/test_boot.cpp)
target_link_libraries(bd992_sim_test_boot PRIVATE bd992_sim_board mctest)
add_project_test(TARGET bd992_sim_test_boot LABELS bd992_sim slow ENVIRONMENT "BD992_TIMG=${BD992_TIMG}")

find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
    add_test(NAME bd992_sim_test_layers
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_SOURCE_DIR}/sims/tools/check_layers.py ${CMAKE_CURRENT_SOURCE_DIR})
    set_tests_properties(bd992_sim_test_layers PROPERTIES LABELS "bd992_sim;unit")
endif()
