# Ghidra's decompiler over a core's own ISA definition: P-code from the core's lifter (common/pcode.h), the processor and
# the calling convention from constexpr tables (language.h). No SLEIGH, no XML files.
add_library(sim_decompile STATIC src/decompiler.cpp src/fetched.cpp src/source_map.cpp
    $<TARGET_OBJECTS:ghidra_decompiler>)
target_include_directories(sim_decompile PUBLIC include)
target_link_libraries(sim_decompile PUBLIC sim_common PRIVATE spdlog::spdlog)
target_include_directories(sim_decompile SYSTEM PRIVATE
    $<TARGET_PROPERTY:ghidra::decompiler,INTERFACE_INCLUDE_DIRECTORIES>)
