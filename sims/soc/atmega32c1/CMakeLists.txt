# The ATmega32C1: the AVR core with this chip's peripherals at their addresses and its interrupt wiring, from the public
# data sheet. A board model (sims/boards/grayhill3k) wires its pins to the world.
add_library(atmega32c1 STATIC
    src/can.cpp
    src/eeprom.cpp
    src/ports.cpp
    src/soc.cpp
    src/system.cpp
    src/timer.cpp
)
target_include_directories(atmega32c1 PUBLIC include)
target_link_libraries(atmega32c1 PUBLIC avr can)

# The part as the shared debugger sees it, for a board's target to derive from.
add_library(atmega32c1_debug STATIC src/target.cpp)
target_link_libraries(atmega32c1_debug PUBLIC atmega32c1 avr_debug)

add_executable(atmega32c1_test_modules
    tests/test_can.cpp
    tests/test_modules.cpp
)
target_link_libraries(atmega32c1_test_modules PRIVATE atmega32c1 mctest)
add_project_test(TARGET atmega32c1_test_modules LABELS atmega32c1 unit)
