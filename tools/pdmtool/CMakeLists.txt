# A MoTeC PDM's configuration: compiled from a .pdm file, put into a unit and
# read back out of it. Also reads a whole unit, and turns a dumped current
# calibration into the header sims/boards/pdm32 compiles in.
#
# What it reads from a unit is MoTeC's and the owner's, and stays out of the
# tree (dumps/ and *.s19 are ignored).
add_library(pdmtool_lib STATIC
    src/cal_header.cpp
    src/dump.cpp
    src/file_verbs.cpp
    src/files.cpp
    src/flash.cpp
    src/unit_verbs.cpp
)
target_include_directories(pdmtool_lib PUBLIC include)
target_link_libraries(pdmtool_lib
    PUBLIC
        cli
        nlohmann_json::nlohmann_json
        pdm_config
        pdm_protocol
    PRIVATE
        can_backends
        core
        crc
        spdlog::spdlog
)

add_executable(pdmtool main.cpp)
target_link_libraries(pdmtool PRIVATE pdmtool_lib)

# ---------------------------------------------------------------------- tests

set(_pdm_example "${CMAKE_SOURCE_DIR}/configs/motec_pdm/example.pdm")

# The verbs on files, the block checks and the S-record writer.
add_executable(pdmtool_test_files tests/test_files.cpp)
target_link_libraries(pdmtool_test_files PRIVATE pdmtool_lib crc mctest)
target_compile_definitions(pdmtool_test_files PRIVATE PDM_EXAMPLE="${_pdm_example}")
add_project_test(TARGET pdmtool_test_files LABELS pdmtool unit)

# What `flash` does around the programming, against libs/pdm_protocol's fake unit.
add_executable(pdmtool_test_flash tests/test_flash.cpp)
target_link_libraries(pdmtool_test_flash PRIVATE pdmtool_lib crc mctest)
target_include_directories(pdmtool_test_flash PRIVATE "${CMAKE_SOURCE_DIR}/libs/pdm_protocol/tests")
target_compile_definitions(pdmtool_test_flash PRIVATE PDM_EXAMPLE="${_pdm_example}")
add_project_test(TARGET pdmtool_test_flash LABELS pdmtool unit)

# cal-header regenerates the committed sims/boards/pdm32 calibration table exactly.
add_executable(pdmtool_test_cal_header tests/test_cal_header.cpp)
target_link_libraries(pdmtool_test_cal_header PRIVATE pdmtool_lib pdm32_config mctest)
target_compile_definitions(pdmtool_test_cal_header PRIVATE
    CURRENT_CAL_HEADER="${CMAKE_SOURCE_DIR}/sims/boards/pdm32/config/current_cal_dumped.h")
add_project_test(TARGET pdmtool_test_cal_header LABELS pdmtool unit)

# The firmware itself, in the simulator: the example flashed and doing what it
# says, and every other verb over zenoh:. Skips without the firmware.
add_executable(pdmtool_test_sim tests/test_sim.cpp)
target_link_libraries(pdmtool_test_sim PRIVATE pdmtool_lib pdm32_sim_core mctest_options sim_host can_zenoh spdlog::spdlog)
target_include_directories(pdmtool_test_sim PRIVATE "${CMAKE_SOURCE_DIR}/sims/boards/pdm32/tests")
target_compile_definitions(pdmtool_test_sim PRIVATE PDM_EXAMPLE="${_pdm_example}")
add_project_test(TARGET pdmtool_test_sim LABELS pdmtool net slow ARGS "--firmware=${PDM_FIRMWARE_HEX}")
