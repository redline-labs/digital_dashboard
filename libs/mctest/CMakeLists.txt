# TEST(name) { CHECK(...); CHECK_EQ(a, b); } and a runner, for test programs
# with many small cases. Header-only. A program defines no main(): link
# mctest, which runs every TEST (or those whose name contains the argument) and
# exits non-zero on any failure, or PROJECT_TEST_SKIP_CODE when every test that
# ran skipped.
#
# mctest_options is mctest/options.h alone, for a test program with its own main().
add_library(mctest_options INTERFACE)
target_include_directories(mctest_options INTERFACE include)

add_library(mctest INTERFACE)
target_sources(mctest INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp)
target_link_libraries(mctest INTERFACE mctest_options spdlog::spdlog)

# Run with an option set, so that what ctest passes is seen to reach a TEST.
add_executable(mctest_test_options tests/test_options.cpp)
target_link_libraries(mctest_test_options PRIVATE mctest)
add_project_test(TARGET mctest_test_options LABELS mctest unit ARGS "--given=a path/with spaces" --empty=)

# A misspelt option fails the program instead of skipping what needed it.
add_project_test(TARGET mctest_test_options NAME mctest_test_options_unknown LABELS mctest unit
    ARGS --givn=x WILL_FAIL)

add_executable(mctest_test_run tests/test_run.cpp)
target_link_libraries(mctest_test_run PRIVATE mctest)
add_project_test(TARGET mctest_test_run LABELS mctest unit)
