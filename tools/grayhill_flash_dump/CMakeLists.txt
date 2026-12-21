# Reads a Grayhill 3K CAN keypad's flash and EEPROM over any can:: channel, through the running application's SDO
# service: no bootloader, nothing written to the unit's memory.
#
# What it reads from a unit is Grayhill's and the owner's, and stays out of the tree (dumps/ is ignored).
add_library(grayhill_flash_dump_lib STATIC
    src/reader.cpp
)
target_include_directories(grayhill_flash_dump_lib PUBLIC include)
target_link_libraries(grayhill_flash_dump_lib
    PUBLIC
        canopen
    PRIVATE
        spdlog::spdlog  # fmt
)

add_executable(grayhill_flash_dump main.cpp)
target_link_libraries(grayhill_flash_dump PRIVATE
    grayhill_flash_dump_lib canopen_can can_backends cli nlohmann_json::nlohmann_json spdlog::spdlog)

# The reader against a fake keypad that serves the service object the way the firmware does, including lost and
# late replies, a firmware without the service, and a device that is not a keypad.
add_executable(grayhill_flash_dump_test_reader tests/test_reader.cpp)
target_link_libraries(grayhill_flash_dump_test_reader PRIVATE grayhill_flash_dump_lib mctest)
add_project_test(TARGET grayhill_flash_dump_test_reader LABELS grayhill_flash_dump unit)
