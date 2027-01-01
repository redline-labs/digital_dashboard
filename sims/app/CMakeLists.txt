# `sim`: every board in one executable, one board per process (main.cpp has the usage).
#
# The boards stay libraries of their own; boards.h is the table that names them.
add_executable(sim main.cpp)
target_include_directories(sim PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(sim PRIVATE pdm32_verbs m150_verbs grayhill3k_verbs bd992_verbs blackbox_verbs racegrade_tc8_verbs
    mk60e5_verbs cli nlohmann_json::nlohmann_json)

add_executable(sim_test_join_board tests/test_join_board.cpp)
target_include_directories(sim_test_join_board PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(sim_test_join_board PRIVATE pdm32_verbs m150_verbs grayhill3k_verbs bd992_verbs blackbox_verbs racegrade_tc8_verbs
    mk60e5_verbs cli mctest)
add_project_test(TARGET sim_test_join_board LABELS sim unit)
