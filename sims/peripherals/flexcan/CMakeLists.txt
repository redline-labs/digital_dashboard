# FlexCAN2, the CAN controller Freescale put on the MPC5554 and on other parts of its time: what differs between them
# is a flexcan::Variant the SoC describes.
add_library(sim_flexcan STATIC src/flexcan.cpp src/bus.cpp src/buffers.cpp src/faults.cpp)
target_include_directories(sim_flexcan PUBLIC include PRIVATE src)
target_link_libraries(sim_flexcan PUBLIC sim_common helpers)

foreach(subject frame modes buffers bus errors)
    add_executable(flexcan_test_${subject} tests/test_${subject}.cpp)
    target_link_libraries(flexcan_test_${subject} PRIVATE sim_flexcan mctest)
    add_project_test(TARGET flexcan_test_${subject} LABELS flexcan unit)
endforeach()
