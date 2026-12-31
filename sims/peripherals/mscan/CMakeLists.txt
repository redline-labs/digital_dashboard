# What Freescale's MSCANs have in common whatever CPU they are beside: the message buffer, the acceptance filters, the
# bit timing and the order of transmission. The registers around them differ and belong to each SoC (gz60/mscan.h,
# mc9s12p/mscan.h).
add_library(sim_mscan INTERFACE)
target_include_directories(sim_mscan INTERFACE include)
target_link_libraries(sim_mscan INTERFACE sim_common)

add_executable(mscan_test_buffer tests/test_buffer.cpp)
target_link_libraries(mscan_test_buffer PRIVATE sim_mscan mctest)
add_project_test(TARGET mscan_test_buffer LABELS mscan unit)
