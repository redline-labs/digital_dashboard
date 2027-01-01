# Fetch the LZMA SDK (the C directory of 7-Zip)
#
# For libs/pdm_config: PDM Manager keeps a copy of the configuration in the unit
# and compresses it with 7-Zip's raw LZMA or PPMd streams. liblzma writes an end
# marker that PDM Manager rejects and has no PPMd at all, so it is the original
# or nothing.
#
# Only the files listed here are used, and each of them is in the public domain;
# 7-Zip's other files have other licences. Sparse for that reason too, as well as
# for size. A tag can be moved, so the commit it named is checked.
set(LZMA_SDK_GIT_TAG 26.07)
set(LZMA_SDK_GIT_COMMIT c1cca6e5e2f62b5db537c5ab7c2d918e6718cc9b)

FetchContent_Declare(
    lzma_sdk
    DOWNLOAD_COMMAND
        ${CMAKE_COMMAND}
            -DREPOSITORY=https://github.com/ip7z/7zip.git
            -DTAG=${LZMA_SDK_GIT_TAG}
            -DCOMMIT=${LZMA_SDK_GIT_COMMIT}
            -DPATHS=C
            -DDESTINATION=<SOURCE_DIR>
            -P ${CMAKE_CURRENT_LIST_DIR}/sparse_clone.cmake
    # there is no CMake project in it
    SOURCE_SUBDIR none
)
FetchContent_MakeAvailable(lzma_sdk)

set(LZMA_SDK_SOURCES CpuArch LzFind LzmaDec LzmaEnc Ppmd7 Ppmd7Dec Ppmd7Enc)
list(TRANSFORM LZMA_SDK_SOURCES PREPEND ${lzma_sdk_SOURCE_DIR}/C/)
list(TRANSFORM LZMA_SDK_SOURCES APPEND .c)

add_library(lzma_sdk STATIC EXCLUDE_FROM_ALL ${LZMA_SDK_SOURCES})
add_library(lzma_sdk::lzma_sdk ALIAS lzma_sdk)
target_include_directories(lzma_sdk SYSTEM PUBLIC ${lzma_sdk_SOURCE_DIR}/C)
# Single-threaded: the data is a few hundred kilobytes. PUBLIC, because it
# changes the headers.
target_compile_definitions(lzma_sdk PUBLIC Z7_ST)
target_compile_options(lzma_sdk PRIVATE -w)

file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/licenses/lzma_sdk)
file(WRITE ${CMAKE_BINARY_DIR}/licenses/lzma_sdk/LICENSE
"The files used here (C/CpuArch.c, LzFind.c, LzmaDec.c, LzmaEnc.c, Ppmd7.c,
Ppmd7Dec.c, Ppmd7Enc.c and their headers) are by Igor Pavlov and in the public
domain, as each of them states in its first lines. PPMd is based on PPMd var.H
by Dmitry Shkarin, and its range coder on that of Dmitry Subbotin, both public
domain as well.
")
file(WRITE ${CMAKE_BINARY_DIR}/licenses/lzma_sdk/fetch_info.txt
"Library: LZMA SDK (C directory of 7-Zip)
Repository: https://github.com/ip7z/7zip.git
Tag/Version: ${LZMA_SDK_GIT_TAG} (${LZMA_SDK_GIT_COMMIT})
Shallow Clone: TRUE
Patches Applied: None
")
