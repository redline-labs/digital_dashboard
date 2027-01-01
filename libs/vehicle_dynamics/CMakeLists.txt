cmake_minimum_required(VERSION 3.24)

project(vehicle_dynamics)

# A car on four tyres for closed-loop simulation: body, load transfer, Magic
# Formula tyres with their relaxation, a locking rear differential and a
# trailer. Pure computation: the caller gives drive torque, steering, brake
# torques and the road. See docs/libs/vehicle_dynamics.md.
add_library(vehicle_dynamics STATIC
    src/body_step.cpp
    src/contact_slips.cpp
    src/engine.cpp
    src/hitch.cpp
    src/loads.cpp
    src/magic_formula.cpp
    src/parameters.cpp
    src/physics_check.cpp
    src/presets.cpp
    src/rear_axle.cpp
    src/spin.cpp
    src/steering.cpp
    src/tir_file.cpp
    src/tyre_catalogue.cpp
    src/tyre_transient.cpp
    src/vehicle.cpp
)

target_include_directories(vehicle_dynamics PUBLIC include)

# PUBLIC: tir_format.h reads a .tir while compiling, which takes text_parse's
# raised constexpr limits.
target_link_libraries(vehicle_dynamics PUBLIC text_parse)

# The .tir the catalogue embeds.
set_source_files_properties(src/tyre_catalogue.cpp PROPERTIES
    OBJECT_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/data/continental_sportcontact5_255_35R19.tir)

function(vehicle_dynamics_test name)
    add_executable(vehicle_dynamics_test_${name} tests/test_${name}.cpp)
    target_include_directories(vehicle_dynamics_test_${name} PRIVATE tests)
    target_link_libraries(vehicle_dynamics_test_${name} PRIVATE vehicle_dynamics mctest)
    add_project_test(TARGET vehicle_dynamics_test_${name} LABELS vehicle_dynamics ${ARGN})
endfunction()

vehicle_dynamics_test(tyre unit)
vehicle_dynamics_test(tyre_additions unit)
vehicle_dynamics_test(tyre_transient unit)
vehicle_dynamics_test(tyre_files unit)
target_compile_definitions(vehicle_dynamics_test_tyre_files PRIVATE
    TYRE_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src/data")
vehicle_dynamics_test(parameters unit)
vehicle_dynamics_test(dynamics slow)
vehicle_dynamics_test(handling slow)
vehicle_dynamics_test(references slow)
vehicle_dynamics_test(integration slow)
vehicle_dynamics_test(physics_check slow)
vehicle_dynamics_test(trailer slow)
vehicle_dynamics_test(overrun slow)
vehicle_dynamics_test(hitch slow)
vehicle_dynamics_test(convergence slow)
vehicle_dynamics_test(road_limits slow)
