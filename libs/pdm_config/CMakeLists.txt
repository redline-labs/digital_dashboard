# MoTeC PDM configurations: the .pdm file, the compiler that turns it into the
# block the firmware runs, and the copy of it PDM Manager keeps in the unit.
# No I/O -- pdm_protocol is the one that talks to a unit. See
# docs/libs/pdm_config.md.
#
# Everything but the codecs is constexpr and in headers, so that the tests can
# put a configuration to the compiler.
add_library(pdm_config STATIC
    src/codecs.cpp
    src/stored_config.cpp
)
target_include_directories(pdm_config PUBLIC include)
target_link_libraries(pdm_config
    PUBLIC
        crc
    PRIVATE
        lzma_sdk::lzma_sdk
        bzip2::bzip2
)

# The tests put whole configurations through constant evaluation; both compilers'
# defaults stop short of one.
set(PDM_CONFIG_CONSTEXPR_LIMITS
    $<$<CXX_COMPILER_ID:Clang,AppleClang>:-fconstexpr-steps=200000000>
    $<$<CXX_COMPILER_ID:GNU>:-fconstexpr-ops-limit=4294967296 -fconstexpr-loop-limit=2147483647>)

# Number conversion against printf and strtod; the XML reader, mostly on input
# that is wrong; every older schema; the checks a compilation can fail.
add_executable(pdm_config_test_file tests/test_decimal.cpp tests/test_xml.cpp tests/test_pdm_file.cpp)
target_link_libraries(pdm_config_test_file PRIVATE pdm_config mctest)
target_compile_options(pdm_config_test_file PRIVATE ${PDM_CONFIG_CONSTEXPR_LIMITS})
add_project_test(TARGET pdm_config_test_file LABELS pdm_config unit)

add_executable(pdm_config_test_compiler tests/test_compiler.cpp)
target_link_libraries(pdm_config_test_compiler PRIVATE pdm_config mctest)
target_compile_options(pdm_config_test_compiler PRIVATE ${PDM_CONFIG_CONSTEXPR_LIMITS})
add_project_test(TARGET pdm_config_test_compiler LABELS pdm_config unit)

add_executable(pdm_config_test_stored tests/test_stored_config.cpp)
target_link_libraries(pdm_config_test_stored PRIVATE pdm_config mctest)
add_project_test(TARGET pdm_config_test_stored LABELS pdm_config unit)

# What PDM Manager 1.9 itself made of 60 random configurations (the SHA-256 of
# each image, or that it refused) and four configurations as it stored them. The
# configurations are synthetic.
find_package(OpenSSL REQUIRED)
add_executable(pdm_config_test_pdm_manager tests/test_pdm_manager.cpp)
target_link_libraries(pdm_config_test_pdm_manager
    PRIVATE
        pdm_config
        mctest
        nlohmann_json::nlohmann_json
        zstd::libzstd
        OpenSSL::Crypto
)
target_compile_definitions(pdm_config_test_pdm_manager PRIVATE
    PDM_MANAGER_DATA="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/pdm_manager.json.zst")
add_project_test(TARGET pdm_config_test_pdm_manager LABELS pdm_config unit)
