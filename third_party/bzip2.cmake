# Fetch bzip2
#
# For libs/pdm_config: one of the three ways PDM Manager compresses the copy of a
# configuration it keeps in the unit. See lzma_sdk.cmake for the other two.
set(BZIP2_GIT_TAG bzip2-1.0.8)

FetchContent_Declare(
    bzip2
    GIT_REPOSITORY https://gitlab.com/bzip2/bzip2.git
    GIT_TAG ${BZIP2_GIT_TAG}
    GIT_SHALLOW TRUE
    # A makefile only.
    SOURCE_SUBDIR none
)
FetchContent_MakeAvailable(bzip2)

set(BZIP2_SOURCES blocksort bzlib compress crctable decompress huffman randtable)
list(TRANSFORM BZIP2_SOURCES PREPEND ${bzip2_SOURCE_DIR}/)
list(TRANSFORM BZIP2_SOURCES APPEND .c)

add_library(redline_bzip2 STATIC EXCLUDE_FROM_ALL ${BZIP2_SOURCES})
add_library(bzip2::bzip2 ALIAS redline_bzip2)
# Not SYSTEM, for the reason in sqlite3.cmake: a system bzlib.h must not win.
target_include_directories(redline_bzip2 PUBLIC ${bzip2_SOURCE_DIR})
target_compile_options(redline_bzip2 PRIVATE -w)

file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/licenses/bzip2)
file(COPY ${bzip2_SOURCE_DIR}/LICENSE DESTINATION ${CMAKE_BINARY_DIR}/licenses/bzip2)
file(WRITE ${CMAKE_BINARY_DIR}/licenses/bzip2/fetch_info.txt
"Library: bzip2
Repository: https://gitlab.com/bzip2/bzip2.git
Tag/Version: ${BZIP2_GIT_TAG}
Shallow Clone: TRUE
Patches Applied: None
")
