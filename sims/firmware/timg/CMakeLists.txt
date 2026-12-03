# Trimble's .timg firmware container: the preamble and its section table, the boot region the Zynq starts from,
# and the zlib-compressed application with its sub-header. Every length and checksum is checked; the inflate is
# bounded by the claimed size.
find_package(ZLIB REQUIRED)
add_library(sim_timg STATIC src/timg.cpp)
target_include_directories(sim_timg PUBLIC include)
target_link_libraries(sim_timg PRIVATE ZLIB::ZLIB)

# A synthetic container, for tests here and of what installs one; included as "timg/synthetic.h".
add_library(sim_timg_synthetic INTERFACE)
target_include_directories(sim_timg_synthetic INTERFACE testing)
target_link_libraries(sim_timg_synthetic INTERFACE sim_timg ZLIB::ZLIB)

# Synthetic containers, one fault at a time; no vendor image.
add_executable(timg_test_container tests/test_timg.cpp)
target_link_libraries(timg_test_container PRIVATE sim_timg sim_timg_synthetic mctest)
add_project_test(TARGET timg_test_container LABELS timg unit)
