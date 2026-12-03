# An I2C part that is a bank of registers behind a pointer: what a board puts at an address whose part only holds
# its settings, as far as the simulation goes.
add_library(sim_i2c_regs STATIC src/i2c_regs.cpp)
target_include_directories(sim_i2c_regs PUBLIC include)
target_link_libraries(sim_i2c_regs PUBLIC sim_common)

add_executable(i2c_regs_test_pointer tests/test_i2c_regs.cpp)
target_link_libraries(i2c_regs_test_pointer PRIVATE sim_i2c_regs mctest)
add_project_test(TARGET i2c_regs_test_pointer LABELS i2c_regs unit)
