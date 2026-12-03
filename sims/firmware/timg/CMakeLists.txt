# Trimble's .timg firmware container: the preamble and its section table, the boot region the Zynq starts from,
# and the zlib-compressed application with its sub-header. Every length and checksum is checked; the inflate is
# bounded by the claimed size.
find_package(ZLIB REQUIRED)
add_library(sim_timg STATIC src/timg.cpp)
target_include_directories(sim_timg PUBLIC include)
target_link_libraries(sim_timg PRIVATE ZLIB::ZLIB)

# Synthetic containers, one fault at a time; no vendor image.
add_executable(timg_test_container tests/test_timg.cpp)
target_link_libraries(timg_test_container PRIVATE sim_timg mctest ZLIB::ZLIB)
add_project_test(TARGET timg_test_container LABELS timg unit)
