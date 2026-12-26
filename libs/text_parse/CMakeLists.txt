cmake_minimum_required(VERSION 3.24)

project(text_parse)

# What a hand-written parser for a small text format needs under its grammar:
# character tests, lines with their numbers, integers, diagnostics. All of it is
# constexpr, so a file pulled in with #embed can be read by the compiler.
#
# Header-only. See docs/libs/text_parse.md.
add_library(text_parse INTERFACE)
target_include_directories(text_parse INTERFACE include)
target_compile_features(text_parse INTERFACE cxx_std_23)

# Reading a file during compilation outruns clang's default step budget (2^20)
# at about 15 KB. The values are csym's on purpose: a target that links both
# gets both flags and the last one wins.
target_compile_options(text_parse INTERFACE
    $<$<CXX_COMPILER_ID:Clang,AppleClang>:-fconstexpr-steps=2000000000>
    $<$<CXX_COMPILER_ID:GNU>:-fconstexpr-ops-limit=4294967296 -fconstexpr-loop-limit=2147483647>
)

add_executable(text_parse_test_primitives tests/test_primitives.cpp)
target_link_libraries(text_parse_test_primitives PRIVATE text_parse mctest)
add_project_test(TARGET text_parse_test_primitives LABELS text_parse unit)
