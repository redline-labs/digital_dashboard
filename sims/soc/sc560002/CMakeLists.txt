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
