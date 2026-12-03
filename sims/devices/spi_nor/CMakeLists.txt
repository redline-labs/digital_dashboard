# A serial NOR flash on a common::SpiTarget: the command set the 128 Mbit-and-up Micron, Spansion and Winbond parts
# share. The board gives it its JEDEC ID and its storage.
add_library(sim_spi_nor STATIC src/spi_nor.cpp)
target_include_directories(sim_spi_nor PUBLIC include)
target_link_libraries(sim_spi_nor PUBLIC sim_common)

add_executable(spi_nor_test_commands tests/test_spi_nor.cpp)
target_link_libraries(spi_nor_test_commands PRIVATE sim_spi_nor mctest)
add_project_test(TARGET spi_nor_test_commands LABELS spi_nor unit)
