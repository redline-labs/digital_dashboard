# The XC2331D-20F: the C166S V2 core with this chip's peripherals at their addresses and its interrupt nodes, from the
# public user's manual. A board model (sims/boards/blackbox) wires its pins to the world.
add_library(xc2300d STATIC
    src/adc.cpp
    src/capcom2.cpp
    src/ccu6.cpp
    src/gpt.cpp
    src/multican.cpp
    src/ports.cpp
    src/scu.cpp
    src/soc.cpp
    src/usic.cpp
)
target_include_directories(xc2300d PUBLIC include)
target_link_libraries(xc2300d PUBLIC c166 sim_common)

add_executable(xc2300d_test_modules
    tests/test_can.cpp
    tests/test_modules.cpp
)
target_link_libraries(xc2300d_test_modules PRIVATE xc2300d mctest)
add_project_test(TARGET xc2300d_test_modules LABELS xc2300d unit)
