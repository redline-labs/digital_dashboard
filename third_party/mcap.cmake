# Fetch mcap
#
# The container format for `bag`. Chosen because it is the only widely-used
# format that already speaks our serialization: "capnproto" is a REGISTERED
# value for both schema_encoding and message_encoding in the MCAP format
# registry (https://mcap.dev/spec/registry), so a recorded payload goes in
# byte-for-byte and Foxglove Studio opens the result with no work from us.
#
# It also has the two structural properties a multi-gigabyte recording needs:
# per-chunk compression, and a summary section carrying ChunkIndex (time range
# -> file offset) plus Statistics -- so `bag info` reads counts and duration
# without scanning, and seeking is a seek rather than a skip.
get_filename_component(REDLINE_PATCH_DIR "${CMAKE_CURRENT_LIST_DIR}/../patches" ABSOLUTE)
set(MCAP_GIT_TAG releases/cpp/v2.2.0)

# Populate WITHOUT configuring. mcap's repository is a monorepo -- Go, Python,
# Rust, TypeScript, docs and conformance suites -- and nothing in it builds with
# CMake. There is nothing to add_subdirectory(); we want the headers and nothing
# else.
#
# SOURCE_SUBDIR is how that is spelled: MakeAvailable only configures when the
# named subdirectory holds a CMakeLists.txt, and cpp/mcap -- the directory we
# actually consume -- has none, so population happens and configuration does not.
# Naming the real directory rather than a sentinel keeps the declaration honest,
# and means an upstream that starts shipping a build there is a decision we get
# to make rather than one that lands silently.
#
# The older spelling was a bare FetchContent_Populate(mcap) behind an
# if(NOT mcap_POPULATED) guard. CMP0169 (CMake 3.30) deprecates calling it that
# way and a future release removes it outright.
FetchContent_Declare(
    mcap
    GIT_REPOSITORY https://github.com/foxglove/mcap.git
    GIT_TAG ${MCAP_GIT_TAG}
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR cpp/mcap
    PATCH_COMMAND git apply ${REDLINE_PATCH_DIR}/mcap_zstd_default_level.patch
)

FetchContent_MakeAvailable(mcap)

# Header-only upstream: the implementation lives in .inl files included by the
# headers, guarded by MCAP_IMPLEMENTATION so exactly one translation unit
# compiles them. libs/bag/mcap_impl.cpp is that translation unit, which keeps
# the ~10k lines of implementation out of every file that merely reads an
# mcap::Message.
#
# Deliberately NOT using olympus-robotics/mcap_builder, which mcap.dev suggests:
# it tracks GIT_TAG main, and an unpinned dependency is incompatible with how
# everything else in this directory is fetched. exprtk already taught this tree
# what an unpinned upstream costs (see exprtk.cmake).
add_library(mcap INTERFACE)
target_include_directories(mcap SYSTEM INTERFACE ${mcap_SOURCE_DIR}/cpp/mcap/include)

# Both codecs. Without these definitions mcap compiles its compression support
# out entirely, and a reader built that way cannot open a file recorded by
# anything else -- which is a far worse limitation than the two dependencies.
target_link_libraries(mcap INTERFACE zstd::libzstd lz4::lz4)

# Copy mcap license
file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/licenses/mcap)
file(COPY ${mcap_SOURCE_DIR}/LICENSE DESTINATION ${CMAKE_BINARY_DIR}/licenses/mcap)

file(WRITE ${CMAKE_BINARY_DIR}/licenses/mcap/fetch_info.txt
"Library: mcap
Repository: https://github.com/foxglove/mcap.git
Tag/Version: ${MCAP_GIT_TAG}
Shallow Clone: TRUE
Patches Applied: mcap_zstd_default_level.patch
Note: header-only; MCAP_IMPLEMENTATION is defined in libs/bag/mcap_impl.cpp.
")
file(COPY ${REDLINE_PATCH_DIR}/mcap_zstd_default_level.patch DESTINATION ${CMAKE_BINARY_DIR}/licenses/mcap/patches)
