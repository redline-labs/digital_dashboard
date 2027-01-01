# The MC68HC908GZ60's on-chip modules around a CPU08 core: SIM (system
# integration), CGM (clock generator), ports, COP, the two timers and the
# timebase, the ADC, flash, MSCAN08 -- the CAN controller -- and monitor mode,
# composed into one SoC. A board model (sims/boards/pdm32) wires its pins to the world.
add_library(gz60 STATIC
    src/adc.cpp
    src/cgm.cpp
    src/cop.cpp
    src/flash.cpp
    src/monitor.cpp
    src/mscan.cpp
    src/ports.cpp
    src/sim_module.cpp
    src/soc.cpp
    src/stub.cpp
    src/tim.cpp
    src/timebase.cpp
)
target_include_directories(gz60 PUBLIC include)
target_link_libraries(gz60 PUBLIC hc08 can sim_mscan)

# The modules register by register, and MSCAN's acceptance filter, buffers and
# frame timing against a bus.
add_executable(gz60_test_modules
    tests/test_mcu.cpp
    tests/test_mscan.cpp
)
target_link_libraries(gz60_test_modules PRIVATE gz60 mctest)
add_project_test(TARGET gz60_test_modules LABELS gz60 unit)

# Monitor mode: what a programmer gets to see, and, given a dump of a part that
# includes its monitor ROM (kept outside the tree), the model against that ROM
# edge by edge. Without one those tests skip.
set(GZ60_MONITOR_ROM "" CACHE FILEPATH "S-records of an MC68HC908GZ60 that include its monitor ROM, $FE20-$FF7F")
add_executable(gz60_test_monitor tests/test_monitor.cpp)
target_link_libraries(gz60_test_monitor PRIVATE gz60 mctest)
add_project_test(TARGET gz60_test_monitor LABELS gz60 unit ARGS "--monitor-rom=${GZ60_MONITOR_ROM}")
