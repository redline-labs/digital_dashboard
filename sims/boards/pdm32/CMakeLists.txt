# The MoTeC PDM32, emulated: its application firmware on a GZ60 (sims/soc/gz60),
# the board and what is wired to its connector, and the whole-system assembly
# that runs scenarios and answers the agent interface.
#
# The firmware is MoTeC's and is not in the tree: `sim` takes it as --firmware,
# and so do the tests, from PDM_FIRMWARE_HEX here (PDM Manager's pdm.hex). The
# tests that need it skip without.
set(PDM_FIRMWARE_HEX "$ENV{HOME}/src/motec/MoTeC/PDM Manager/1.9/pdm.hex"
    CACHE FILEPATH "MoTeC PDM32 application image (S-records), from PDM Manager 1.9")

# Layers, each including only those below it:
#   board/   the PDM32 board: output switches, input conditioning, sense
#            multiplexers, supply, the boot ROM stand-in
#   plant/   the loads and sources outside the connector
#   config/  the flash images the bootloader would hold: configuration,
#            current calibration, factory data
#   top/     the whole system: instance, scenarios, stimulus, the debug
#            target, and the board as the host takes it (spec.h)
# config/ on its own: the compiled-in calibrations are what tools/pdmtool
# regenerates, without the emulator.
add_library(pdm32_config STATIC
    config/current_cal.cpp
    config/image_set.cpp
)
target_include_directories(pdm32_config PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(pdm32_config PUBLIC pdm_config sim_common nlohmann_json::nlohmann_json)

add_library(pdm32_sim_core STATIC
    board/boot_hle.cpp
    board/hi_side_switch.cpp
    board/pdm32.cpp
    board/wiring.cpp
    plant/loads.cpp
    top/instance.cpp
    top/probe.cpp
    top/scenario.cpp
    top/spec.cpp
    top/stimulus.cpp
    top/target.cpp
)
# Included as "pdm32/board/pdm32.h".
target_include_directories(pdm32_sim_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(pdm32_sim_core
    PUBLIC
        pdm32_config
        sim_host
        can
        gz60
        hc08
        hc08_debug
        sim_common
        agent_control_core
        dbc_parser
        nlohmann_json::nlohmann_json
        spdlog::spdlog
    PRIVATE
        core
)

# Its part of the `sim` executable (sims/app).
add_library(pdm32_verbs STATIC study.cpp verbs.cpp)
target_link_libraries(pdm32_verbs PUBLIC pdm32_sim_core hc08_decompile sim_study sim_host_verbs core cli)

# ---------------------------------------------------------------------- tests

set(_pdm32_firmware "--firmware=${PDM_FIRMWARE_HEX}")

# The board, the synthetic flash images, and what libs/pdm_config compiles run
# on the CPU core, without firmware.
add_executable(pdm32_test_board
    tests/test_board.cpp
    tests/test_config.cpp
    tests/test_logic.cpp
)
target_link_libraries(pdm32_test_board PRIVATE pdm32_sim_core mctest)
# flat_env.h: the flat memory map the HC08 tests run programs in.
target_include_directories(pdm32_test_board PRIVATE ${CMAKE_SOURCE_DIR}/sims/cpu/hc08/tests)
add_project_test(TARGET pdm32_test_board LABELS pdm32 unit ARGS ${_pdm32_firmware})

# The board as the host takes it, running a few instructions written in the test: no firmware needed.
add_executable(pdm32_test_spec tests/test_spec.cpp)
target_link_libraries(pdm32_test_spec PRIVATE pdm32_sim_core mctest)
target_compile_definitions(pdm32_test_spec PRIVATE PDM32_SCENARIO_DIR="${CMAKE_CURRENT_SOURCE_DIR}/scenarios")
add_project_test(TARGET pdm32_test_spec LABELS pdm32 unit)

# libs/pdm_protocol's other end: the firmware itself, scanned, read, backed up
# and programmed over the board's CAN bus. Skips without the firmware image.
add_executable(pdm32_test_flash tests/test_flash.cpp)
target_link_libraries(pdm32_test_flash PRIVATE pdm32_sim_core pdm_protocol mctest)
add_project_test(TARGET pdm32_test_flash LABELS pdm32 pdm_protocol slow ARGS ${_pdm32_firmware})

# The firmware running on the whole system: the delivery scenario, the agent
# methods. Skips without the firmware image.
add_executable(pdm32_test_system
    tests/test_system.cpp
    tests/test_rpc.cpp
)
target_link_libraries(pdm32_test_system PRIVATE pdm32_sim_core mctest)
target_compile_definitions(pdm32_test_system PRIVATE PDM32_SCENARIO_DIR="${CMAKE_CURRENT_SOURCE_DIR}/scenarios")
add_project_test(TARGET pdm32_test_system LABELS pdm32 slow ARGS ${_pdm32_firmware})

# serve in-process on a real zenoh session: the data stream at its rate on the
# rx topic, a tx frame into the PDM, the methods answering from the running
# simulation. Skips without the firmware image.
add_executable(pdm32_test_serve tests/test_serve.cpp)
target_link_libraries(pdm32_test_serve PRIVATE pdm32_sim_core mctest_options sim_host zenoh_pub_sub schemas capnp spdlog::spdlog)
target_include_directories(pdm32_test_serve PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
target_compile_definitions(pdm32_test_serve PRIVATE PDM32_SCENARIO_DIR="${CMAKE_CURRENT_SOURCE_DIR}/scenarios")
add_project_test(TARGET pdm32_test_serve LABELS pdm32 net slow ARGS ${_pdm32_firmware})

# The sim_* MCP tools against this build's `sim`, through the supervisor
# (tools/mcp_dashboard/tests), and the other boards' simulators. Needs uv; each skips
# without its image.
find_program(UV_PROGRAM uv)
if(UV_PROGRAM)
    add_test(NAME pdm32_test_mcp
        COMMAND ${UV_PROGRAM} run --with pytest pytest -q tests
            "--pdm32-firmware=${PDM_FIRMWARE_HEX}"
            "--m150-image=${M150_IMAGE}" "--m150-symbols=${M150_SYMBOLS}"
            "--bd992-timg=${BD992_TIMG}"
            "--grayhill3k-flash=${GRAYHILL3K_FLASH}" "--grayhill3k-eeprom=${GRAYHILL3K_EEPROM}"
            "--blackbox-dump=${BLACKBOX_DUMP}"
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/tools/mcp_dashboard)
    set_tests_properties(pdm32_test_mcp PROPERTIES LABELS "pdm32;slow"
        ENVIRONMENT "REDLINE_BUILD_DIR=${CMAKE_BINARY_DIR};PUB_SUB_NO_DISCOVERY=1")
endif()

# The engines on the real firmware. A measurement, not a test.
add_executable(pdm32_bench bench/bench_core.cpp)
target_link_libraries(pdm32_bench PRIVATE pdm32_sim_core core)
target_compile_definitions(pdm32_bench PRIVATE PDM32_SCENARIO_DIR="${CMAKE_CURRENT_SOURCE_DIR}/scenarios")
set_target_properties(pdm32_bench PROPERTIES EXCLUDE_FROM_ALL TRUE)
