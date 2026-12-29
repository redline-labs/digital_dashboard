# asmjit, pinned to a master commit by archive hash: it has had no release
# carrying the AArch64 assembler the HC08 JIT needs.
set(ASMJIT_COMMIT dffe1b42b876b15014b0c4b5fb54b125e331ebdb)

FetchContent_Declare(
    asmjit
    URL https://github.com/asmjit/asmjit/archive/${ASMJIT_COMMIT}.tar.gz
    URL_HASH SHA256=6c98c6cebb60df85ab5d99c5b953e9eac6a734d5bb345f4d164d90cf369157fa
    # FALSE so that moving the pin rebuilds; see sqlite3.cmake.
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE
    SYSTEM
)

set(ASMJIT_STATIC ON CACHE INTERNAL "")
set(ASMJIT_TEST OFF CACHE INTERNAL "")
set(ASMJIT_NO_FOREIGN ON CACHE INTERNAL "")
set(ASMJIT_NO_JIT ON CACHE INTERNAL "")
set(ASMJIT_NO_BUILDER ON CACHE INTERNAL "")
set(ASMJIT_NO_COMPILER ON CACHE INTERNAL "")
set(ASMJIT_NO_UJIT ON CACHE INTERNAL "")

FetchContent_MakeAvailable(asmjit)
# Its own warnings are its business; nothing of ours is compiled in that target.
target_compile_options(asmjit PRIVATE -w)

file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/licenses/asmjit)
file(COPY ${asmjit_SOURCE_DIR}/LICENSE.md DESTINATION ${CMAKE_BINARY_DIR}/licenses/asmjit)
file(WRITE ${CMAKE_BINARY_DIR}/licenses/asmjit/fetch_info.txt
"Library: asmjit
Repository: https://github.com/asmjit/asmjit
Tag/Version: ${ASMJIT_COMMIT}
Shallow Clone: N/A (archive)
Patches Applied: None
")
