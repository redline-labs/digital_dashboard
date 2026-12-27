# `sim study BOARD`: the decompiler (sims/decompile) with what the annotations (sims/annotations) say, for an agent and
# for the command line.
add_library(sim_study STATIC src/changes.cpp src/findings.cpp src/methods.cpp src/run.cpp src/runs.cpp src/study.cpp
                             src/workers.cpp)
target_include_directories(sim_study PUBLIC include)
target_link_libraries(sim_study
    PUBLIC sim_annotations sim_common_profile sim_decompile sim_host agent_control_core cli nlohmann_json::nlohmann_json
    PRIVATE core spdlog::spdlog)

# Over a C166 program that the test assembles.
add_executable(sim_study_test_study tests/test_study.cpp)
target_link_libraries(sim_study_test_study PRIVATE sim_study c166_decompile mctest)
add_project_test(TARGET sim_study_test_study LABELS sim_study unit)

add_executable(sim_study_test_workers tests/test_workers.cpp)
target_link_libraries(sim_study_test_workers PRIVATE sim_study mctest)
add_project_test(TARGET sim_study_test_workers LABELS sim_study unit)

add_executable(sim_study_test_incremental tests/test_incremental.cpp)
target_link_libraries(sim_study_test_incremental PRIVATE sim_study armv7_decompile mctest)
add_project_test(TARGET sim_study_test_incremental LABELS sim_study unit)

add_executable(sim_study_test_findings tests/test_findings.cpp)
target_link_libraries(sim_study_test_findings PRIVATE sim_study mctest)
add_project_test(TARGET sim_study_test_findings LABELS sim_study unit)
