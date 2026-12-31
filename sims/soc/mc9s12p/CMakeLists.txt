# The MC9S12P32's on-chip modules around a CPU12 core (sims/cpu/hcs12): ports, the memory map control, the clock unit,
# flash and D-Flash, the timer, the converter and the CAN controller, composed into one SoC. A board model
# (sims/boards/racegrade_tc8) wires its pins to the world.
add_library(mc9s12p STATIC
    src/atd.cpp
    src/cpmu.cpp
    src/flash.cpp
    src/mmc.cpp
    src/mscan.cpp
    src/ports.cpp
    src/soc.cpp
    src/stub.cpp
    src/tim.cpp
)
target_include_directories(mc9s12p PUBLIC include)
target_link_libraries(mc9s12p PUBLIC hcs12 sim_mscan)

# The modules register by register, and small programs over the whole part.
add_executable(mc9s12p_test_modules
    tests/test_analog_and_timer.cpp
    tests/test_can.cpp
    tests/test_clocks.cpp
    tests/test_flash.cpp
    tests/test_soc.cpp
)
target_link_libraries(mc9s12p_test_modules PRIVATE mc9s12p mctest)
add_project_test(TARGET mc9s12p_test_modules LABELS mc9s12p unit)
