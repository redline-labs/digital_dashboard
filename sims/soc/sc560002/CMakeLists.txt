# The SC560002 around the M·CORE core.
# ---- timers: interrupt controller, MIOS
add_library(sc560002_timers STATIC src/edge_train.cpp src/intc.cpp src/mios.cpp src/mios_counter.cpp src/pwm_compare.cpp)
target_include_directories(sc560002_timers PUBLIC include)
target_link_libraries(sc560002_timers PUBLIC mcore sim_common)

foreach(subject intc mios interrupt_timing)
  add_executable(sc560002_test_${subject} tests/test_${subject}.cpp)
  target_link_libraries(sc560002_test_${subject} PRIVATE sc560002_timers mctest)
  add_project_test(TARGET sc560002_test_${subject} LABELS sc560002 unit)
endforeach()
# (the machine that the core's own tests run programs on)
target_include_directories(sc560002_test_interrupt_timing PRIVATE ../../cpu/mcore/tests)
# ---- serial: queued SPI, SCI, ports, edge port
add_library(sc560002_serial STATIC
    src/edge_port.cpp
    src/ports.cpp
    src/qspi.cpp
    src/sci.cpp
)
target_include_directories(sc560002_serial PUBLIC include)
target_link_libraries(sc560002_serial PUBLIC mcore sim_common)

add_executable(sc560002_test_qspi
    tests/test_qspi.cpp
    tests/test_qspi_poll.cpp
)
target_link_libraries(sc560002_test_qspi PRIVATE sc560002_serial mctest)
add_project_test(TARGET sc560002_test_qspi LABELS sc560002 unit)

add_executable(sc560002_test_sci tests/test_sci.cpp)
target_link_libraries(sc560002_test_sci PRIVATE sc560002_serial mctest)
add_project_test(TARGET sc560002_test_sci LABELS sc560002 unit)

add_executable(sc560002_test_ports
    tests/test_edge_port.cpp
    tests/test_ports.cpp
)
target_link_libraries(sc560002_test_ports PRIVATE sc560002_serial mctest)
add_project_test(TARGET sc560002_test_ports LABELS sc560002 unit)

# ---- system: flash, memory errors, reset, clock
add_library(sc560002_system STATIC
    src/error_logic.cpp
    src/flash_array.cpp
    src/flash_controller.cpp
    src/memory_upsets.cpp
    src/misr.cpp
    src/plain_page.cpp
    src/pll.cpp
    src/reset_controller.cpp
    src/test_words.cpp
)
target_include_directories(sc560002_system PUBLIC include)
target_link_libraries(sc560002_system PUBLIC mcore sim_common)

foreach(subject errors flash pages pll reset)
    add_executable(sc560002_test_${subject} tests/test_${subject}.cpp)
    target_link_libraries(sc560002_test_${subject} PRIVATE sc560002_system mctest)
    add_project_test(TARGET sc560002_test_${subject} LABELS sc560002 unit)
endforeach()

# ---- can: peripherals/flexcan on this part's bus
add_library(sc560002_can STATIC src/can.cpp)
target_include_directories(sc560002_can PUBLIC include)
target_link_libraries(sc560002_can PUBLIC mcore sim_flexcan sim_common)

add_executable(sc560002_test_can tests/test_can.cpp)
target_link_libraries(sc560002_test_can PRIVATE sc560002_can mctest)
add_project_test(TARGET sc560002_test_can LABELS sc560002 flexcan unit)
# ---- soc: all of it
add_library(sc560002 STATIC src/soc.cpp)
target_include_directories(sc560002 PUBLIC include)
target_link_libraries(sc560002 PUBLIC sc560002_timers sc560002_serial sc560002_system sc560002_can)

add_executable(sc560002_test_soc tests/test_soc.cpp)
target_link_libraries(sc560002_test_soc PRIVATE sc560002 mctest)
target_include_directories(sc560002_test_soc PRIVATE ../../cpu/mcore/tests)
add_project_test(TARGET sc560002_test_soc LABELS sc560002 unit)
