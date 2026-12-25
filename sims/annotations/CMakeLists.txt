# What has been worked out about a firmware -- names, types, comments -- in an SQLite file outside the tree, with its
# history. It knows no core and no decompiler; sims/study brings those together.
add_library(sim_annotations STATIC src/store.cpp src/text.cpp)
target_include_directories(sim_annotations PUBLIC include)
target_link_libraries(sim_annotations PRIVATE core sqlite3 nlohmann_json::nlohmann_json)

add_executable(sim_annotations_test_store tests/test_store.cpp)
target_link_libraries(sim_annotations_test_store PRIVATE sim_annotations sim_common sqlite3 mctest)
add_project_test(TARGET sim_annotations_test_store LABELS sim_annotations unit)
