cmake_minimum_required(VERSION 3.10)

project(grayhill_keypad)

# The runtime node: PDO only, long-running, never touches the object dictionary.
add_executable(grayhill_keypad
    main.cpp
    node_config.cpp
)

target_link_libraries(grayhill_keypad
    PRIVATE
    
    cli
    core
        canopen_grayhill
        canopen
        canopen_zenoh

        zenoh_pub_sub
        spdlog::spdlog
        cxxopts::cxxopts
        yaml-cpp::yaml-cpp
        capnp
        schemas
        helpers
    node_health
)

target_compile_definitions(grayhill_keypad PRIVATE
    GRAYHILL_DEFAULT_CONFIG="${CMAKE_SOURCE_DIR}/configs/grayhill_keypad/grayhill_keypad.yaml"
)

# The reconfiguration tool: SDO/LSS/NMT only, one-shot, and writing non-volatile
# memory is its whole job. Deliberately a separate binary from the runtime node
# -- neither has to reason about the other's state because neither does the
# other's work.
#
# All of it but main() is a library, so the simulator's test can run a config
# against the keypad's own firmware (sims/boards/grayhill3k).
add_library(grayhill_reconfigure STATIC
    reconfigure_apply.cpp
    reconfigure_config.cpp
    reconfigure_plan.cpp
)
target_include_directories(grayhill_reconfigure PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(grayhill_reconfigure
    PUBLIC
        canopen
    PRIVATE
        spdlog::spdlog
        yaml-cpp::yaml-cpp
)

add_executable(grayhill_keypad_reconfigure
    reconfigure_main.cpp
)

target_link_libraries(grayhill_keypad_reconfigure
    PRIVATE
    core
        grayhill_reconfigure
        canopen_zenoh
        spdlog::spdlog
        cxxopts::cxxopts
)

target_compile_definitions(grayhill_keypad_reconfigure PRIVATE
    GRAYHILL_EDS_PATH="${CMAKE_SOURCE_DIR}/eds/grayhill/DS401_3K_C.eds"
)

# Config parsing and plan building, which is where the tool's judgment lives:
# what an absent key means, which values the EDS forbids, and the ordering that
# keeps a half-applied configuration recoverable.
add_executable(grayhill_test_reconfigure
    test_reconfigure.cpp
)

target_link_libraries(grayhill_test_reconfigure
    PRIVATE
        grayhill_reconfigure
        spdlog::spdlog
)

target_compile_definitions(grayhill_test_reconfigure PRIVATE
    GRAYHILL_EDS_PATH="${CMAKE_SOURCE_DIR}/eds/grayhill/DS401_3K_C.eds"
    GRAYHILL_EXAMPLE_CONFIG="${CMAKE_SOURCE_DIR}/configs/grayhill_keypad/reconfigure.example.yaml"
)

add_project_test(TARGET grayhill_test_reconfigure LABELS grayhill canopen unit)

# SHIPPED. See cmake/ProjectInstall.cmake for what that means and what it excludes.
redline_install(TARGET grayhill_keypad COMPONENT nodes)

# SHIPPED. It had a component of its own until 2026-09-16, because its --eds default was a
# path on the build machine and the image's QA waiver for an embedded build path can only be
# applied per package. The default is core::paths::resource() now, the binary embeds no such
# path, and it packages like any other tool.
redline_install(TARGET grayhill_keypad_reconfigure COMPONENT nodes)
