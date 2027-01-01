# The MK60E5 brake controller, emulated.
#
# Layers, each including only those below it:
#   plant/   what the unit's hydraulic block is connected to, and the block itself
add_library(mk60e5_plant STATIC
    plant/hydraulic_params.cpp
    plant/hydraulics.cpp
    plant/valve_characteristic.cpp
)
# Included as "mk60e5/plant/hydraulics.h".
target_include_directories(mk60e5_plant PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(mk60e5_plant PUBLIC sim_common vehicle_dynamics)

add_executable(mk60e5_test_hydraulics tests/test_hydraulics.cpp)
target_link_libraries(mk60e5_test_hydraulics PRIVATE mk60e5_plant mctest)
add_project_test(TARGET mk60e5_test_hydraulics LABELS mk60e5 unit)

# board/, the supply group: the safety monitor, the EEPROM, the regulator
add_library(mk60e5_power STATIC
    board/eeprom.cpp
    board/regulator.cpp
    board/safety_monitor.cpp
)
target_include_directories(mk60e5_power PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(mk60e5_power PUBLIC sc560002_serial sc560002_system sim_common)

foreach(subject eeprom regulator safety_monitor)
    add_executable(mk60e5_test_${subject} tests/test_${subject}.cpp)
    target_link_libraries(mk60e5_test_${subject} PRIVATE mk60e5_power mctest)
    add_project_test(TARGET mk60e5_test_${subject} LABELS mk60e5 unit)
endforeach()

# board/, the valve group: the ASIC, the valve latch and the loads they drive
add_library(mk60e5_valves STATIC
    board/asic.cpp
    board/asic_power_up.cpp
    board/coil.cpp
    board/coil_current.cpp
    board/current_regulator.cpp
    board/driver_sense.cpp
    board/pressure_test.cpp
    board/pump_motor.cpp
    board/stage_status.cpp
    board/thermal.cpp
    board/valve_latch.cpp
    board/valve_supply.cpp
    board/valves.cpp
)
target_include_directories(mk60e5_valves PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(mk60e5_valves PUBLIC mk60e5_power sc560002_serial sim_common)

# board/, the whole of it: the schematic, and what its memories hold
add_library(mk60e5_board STATIC
    board/ecu.cpp
    board/eeprom_image.cpp
    board/flash_file.cpp
)
target_include_directories(mk60e5_board PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(mk60e5_board PUBLIC mk60e5_power mk60e5_valves sc560002)

foreach(subject ecu flash_file)
    add_executable(mk60e5_test_${subject} tests/test_${subject}.cpp)
    target_link_libraries(mk60e5_test_${subject} PRIVATE mk60e5_board mctest)
    add_project_test(TARGET mk60e5_test_${subject} LABELS mk60e5 unit)
endforeach()

foreach(subject asic asic_monitor coils driver_sense pressure_test pump_motor thermal valve_supply valves)
    add_executable(mk60e5_test_${subject} tests/test_${subject}.cpp)
    target_link_libraries(mk60e5_test_${subject} PRIVATE mk60e5_valves mctest)
    add_project_test(TARGET mk60e5_test_${subject} LABELS mk60e5 unit)
endforeach()
