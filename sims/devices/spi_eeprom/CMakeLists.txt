# A small serial EEPROM (ST M95040 and its relatives) on a common::SpiTarget. The board gives it its storage.
add_library(sim_spi_eeprom STATIC src/spi_eeprom.cpp)
target_include_directories(sim_spi_eeprom PUBLIC include)
target_link_libraries(sim_spi_eeprom PUBLIC sim_common)

add_executable(spi_eeprom_test_device tests/test_eeprom.cpp)
target_link_libraries(spi_eeprom_test_device PRIVATE sim_spi_eeprom mctest)
add_project_test(TARGET spi_eeprom_test_device LABELS spi_eeprom unit)
