# Reads a Turbosmart Black Box's flash over its USB serial port, through the ROM bootloader of the XC2331D in it: the
# host's side, and the read server the chip is given, assembled at compile time. Nothing in it writes flash.
#
# What it reads from a unit is Turbosmart's and the owner's, and stays out of the tree (dumps/ is ignored).
add_library(blackbox_flash_dump_lib STATIC
    src/dump.cpp
    src/firmware.cpp
    src/line.cpp
    src/loader.cpp
)
target_include_directories(blackbox_flash_dump_lib PUBLIC include)
target_link_libraries(blackbox_flash_dump_lib
    PUBLIC
        byte_stream
    PRIVATE
        spdlog::spdlog
)

add_executable(blackbox_flash_dump main.cpp)
target_link_libraries(blackbox_flash_dump PRIVATE
    blackbox_flash_dump_lib cli nlohmann_json::nlohmann_json spdlog::spdlog)

# The loader against the emulated chip (sims/soc/xc2300d), which runs the read server itself; and a line that corrupts,
# drops and goes quiet.
add_executable(blackbox_flash_dump_test_loader tests/test_loader.cpp)
target_link_libraries(blackbox_flash_dump_test_loader PRIVATE blackbox_flash_dump_lib xc2300d mctest)
add_project_test(TARGET blackbox_flash_dump_test_loader LABELS blackbox_flash_dump unit)

# The replies of the box's firmware, scripted, malformed ones too.
add_executable(blackbox_flash_dump_test_replies tests/test_replies.cpp)
target_link_libraries(blackbox_flash_dump_test_replies PRIVATE blackbox_flash_dump_lib mctest)
add_project_test(TARGET blackbox_flash_dump_test_replies LABELS blackbox_flash_dump unit)

# ping and --enter against the firmware itself, on the simulated box. Skips without a dump (sims/boards/blackbox).
add_executable(blackbox_flash_dump_test_firmware tests/test_firmware.cpp)
target_link_libraries(blackbox_flash_dump_test_firmware PRIVATE blackbox_flash_dump_lib blackbox_board mctest)
add_project_test(TARGET blackbox_flash_dump_test_firmware LABELS blackbox_flash_dump unit ARGS "--dump=${BLACKBOX_DUMP}")
