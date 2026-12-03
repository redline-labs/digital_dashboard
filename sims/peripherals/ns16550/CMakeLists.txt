# A 16550-compatible UART: soft IP (Xilinx's AXI UART 16550 and its kind) that a board's programmable logic
# instantiates, so it belongs to no one SoC.
add_library(sim_ns16550 STATIC src/ns16550.cpp)
target_include_directories(sim_ns16550 PUBLIC include)
target_link_libraries(sim_ns16550 PUBLIC sim_common)

add_executable(ns16550_test_uart tests/test_ns16550.cpp)
target_link_libraries(ns16550_test_uart PRIVATE sim_ns16550 mctest)
add_project_test(TARGET ns16550_test_uart LABELS ns16550 unit)
