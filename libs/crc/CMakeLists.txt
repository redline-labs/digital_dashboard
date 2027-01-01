# CRCs as data: a constexpr Profile each, checked against its published value by
# the compiler. Header-only. See docs/libs/crc.md.
add_library(crc INTERFACE)
target_include_directories(crc INTERFACE include)
target_compile_features(crc INTERFACE cxx_std_23)

add_executable(crc_test_crc tests/test_crc.cpp)
target_link_libraries(crc_test_crc PRIVATE crc mctest)
add_project_test(TARGET crc_test_crc LABELS crc unit)
