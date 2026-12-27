# Fetch Ghidra's decompiler (sims/decompile)
#
# Only the C++ of it: the checkout is sparse and its blobs are fetched on demand, because the whole repository is some
# 400 MB and this directory is 9. Only its bugs are patched; what we need different is a subclass in sims/decompile.
# Ghidra's own makefile builds more than the engine (the SLEIGH compiler, a console, the process Ghidra
# talks to), so the list of files is ours: CORE and DECCORE of its Makefile, without the SLEIGH runtime. Our own ISA
# definitions stand where SLEIGH does. The generated parsers (grammar.cc, xml.cc) are in the repository, so neither
# bison nor flex is needed.
#
# A tag can be moved, so the commit it named is checked as well.
#
# Patches resolve against THIS file, not CMAKE_SOURCE_DIR; see spdlog.cmake.
get_filename_component(REDLINE_PATCH_DIR "${CMAKE_CURRENT_LIST_DIR}/../patches" ABSOLUTE)
set(GHIDRA_GIT_TAG Ghidra_12.2_build)
set(GHIDRA_GIT_COMMIT 8ca9077040cc43cd790babcfccf19475622a3e9a)
set(GHIDRA_CPP_DIR Ghidra/Features/Decompiler/src/decompile/cpp)

FetchContent_Declare(
    ghidra
    DOWNLOAD_COMMAND
        ${CMAKE_COMMAND}
            -DREPOSITORY=https://github.com/NationalSecurityAgency/ghidra.git
            -DTAG=${GHIDRA_GIT_TAG}
            -DCOMMIT=${GHIDRA_GIT_COMMIT}
            -DPATHS=${GHIDRA_CPP_DIR}
            -DDESTINATION=<SOURCE_DIR>
            -P ${CMAKE_CURRENT_LIST_DIR}/sparse_clone.cmake
    PATCH_COMMAND git apply ${REDLINE_PATCH_DIR}/ghidra_short_call_argument.patch
    # there is no CMake project in it
    SOURCE_SUBDIR none
)
FetchContent_MakeAvailable(ghidra)

set(GHIDRA_DECOMPILER_SOURCES
    # CORE
    xml marshal space float address pcoderaw translate opcodes globalcontext
    # DECCORE
    capability architecture options graph cover block cast typeop database cpool comment stringmanage modelrules
    fspec action loadimage grammar varnode op type variable varmap jumptable emulate emulateutil flow userop
    expression multiprecision funcdata funcdata_block funcdata_op funcdata_varnode unionresolve pcodeinject heritage
    prefersplit rangeutil ruleaction subflow blockaction merge double transform constseq bitfield coreaction condexe
    override dynamic crc32 prettyprint printlanguage printc printjava memstate opbehavior paramid signature
)
list(TRANSFORM GHIDRA_DECOMPILER_SOURCES PREPEND ${ghidra_SOURCE_DIR}/${GHIDRA_CPP_DIR}/)
list(TRANSFORM GHIDRA_DECOMPILER_SOURCES APPEND .cc)

# An object library: actions, print languages and capabilities register themselves from static constructors, which a
# linker drops from an archive when nothing names their file.
add_library(ghidra_decompiler OBJECT EXCLUDE_FROM_ALL ${GHIDRA_DECOMPILER_SOURCES})
add_library(ghidra::decompiler ALIAS ghidra_decompiler)
target_include_directories(ghidra_decompiler SYSTEM PUBLIC ${ghidra_SOURCE_DIR}/${GHIDRA_CPP_DIR})
target_compile_options(ghidra_decompiler PRIVATE -w)
set_target_properties(ghidra_decompiler PROPERTIES POSITION_INDEPENDENT_CODE ON)

# Copy the licence
file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/licenses/ghidra)
file(COPY ${ghidra_SOURCE_DIR}/LICENSE ${ghidra_SOURCE_DIR}/NOTICE DESTINATION ${CMAKE_BINARY_DIR}/licenses/ghidra)
file(WRITE ${CMAKE_BINARY_DIR}/licenses/ghidra/fetch_info.txt
"Library: Ghidra (the decompiler's C++ only: ${GHIDRA_CPP_DIR})
Repository: https://github.com/NationalSecurityAgency/ghidra.git
Tag/Version: ${GHIDRA_GIT_TAG} (${GHIDRA_GIT_COMMIT})
Patches Applied: ghidra_short_call_argument.patch
")
file(COPY ${REDLINE_PATCH_DIR}/ghidra_short_call_argument.patch DESTINATION ${CMAKE_BINARY_DIR}/licenses/ghidra/patches)
