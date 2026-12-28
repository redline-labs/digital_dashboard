# A COMMIT ON main, NOT A RELEASE, for one fix: eclipse-zenoh/zenoh#2897. Without
# it, closing a session while it is still connecting to a peer waits for that
# connect: 1.10.2 stalls for 10 s and the close fails, 1.10.0 could hang for
# good. No release has the fix as of 1.10.2; go back to a tag at the first one
# that does.
#
# The fix is in the Rust `zenoh` crate, which cargo fetches at the revision in
# zenoh-c's Cargo.lock, so that is what decides whether we have it. When moving
# this pin, check the lockfile's revision rather than the date of zenoh-c's own.
set(ZENOHC_GIT_COMMIT 9608340e5ee4cb7f16797b7342e311d608664963)

# THE DEPLOYMENT TARGET HAS TO REACH CARGO, and a cargo config file is the only
# place it can be said from here. zenoh-c runs cargo from an add_custom_command
# (its CMakeLists.txt, `cmake -E env OPAQUE_TYPES_BUILD_DIR=... cargo build`),
# which is a *build* step: it inherits the environment of make or ninja, not the
# one CMake had while configuring. A set(ENV{MACOSX_DEPLOYMENT_TARGET}) up here
# -- which is what this file used to do -- therefore reaches nothing. It was
# measured: with CMAKE_OSX_DEPLOYMENT_TARGET pinned to 15.0, cargo still emitted
# objects built for 26.5.
#
# Without it the archive carries three different targets at once. rustc defaults
# to 11.0 for aarch64-apple-darwin, the `cc` crate compiling ring's and aws-lc's
# C sources defaults to the host's full version, and our C++ sits whereever
# CMAKE_OSX_DEPLOYMENT_TARGET puts it. Whenever the C objects come out highest,
# every link that touches zenoh reports it -- 700 "object file was built for
# newer macOS version" warnings on a 26.5 host.
#
# Cargo's [env] table applies to build scripts and rustc alike, so one entry
# covers both halves. force, because the invariant wanted here is that everything
# in the link agrees; a stale MACOSX_DEPLOYMENT_TARGET left in the developer's
# shell would otherwise win for cargo while our C++ used the CMake value, which
# is precisely the split this exists to close.
#
# The value to match is whatever the C++ side ends up at, so ask the compiler
# rather than recompute it. CMAKE_OSX_DEPLOYMENT_TARGET wins when it is set, and
# when it is not, clang has already picked something -- the host version
# truncated to major.0, currently, though that rule has changed before and is not
# ours to depend on. __ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__ reports the
# answer either way, as MMmmpp: 260000 for 26.0, 150300 for 15.3.
if(APPLE)
    set(zenoh_deployment_target "${CMAKE_OSX_DEPLOYMENT_TARGET}")

    if(NOT zenoh_deployment_target)
        execute_process(
            COMMAND ${CMAKE_CXX_COMPILER} -dM -E -x c++ /dev/null
            OUTPUT_VARIABLE zenoh_compiler_defines
            ERROR_QUIET
        )
        if(zenoh_compiler_defines MATCHES
                "__ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__ ([0-9]+)")
            math(EXPR zenoh_dt_major "${CMAKE_MATCH_1} / 10000")
            math(EXPR zenoh_dt_minor "(${CMAKE_MATCH_1} / 100) % 100")
            set(zenoh_deployment_target "${zenoh_dt_major}.${zenoh_dt_minor}")
        endif()
    endif()

    if(zenoh_deployment_target)
        set(zenoh_cargo_config ${CMAKE_BINARY_DIR}/zenoh-cargo-config.toml)
        file(WRITE ${zenoh_cargo_config}
            "[env]\n"
            "MACOSX_DEPLOYMENT_TARGET = { value = \"${zenoh_deployment_target}\", force = true }\n")
        message(STATUS "zenoh: cargo deployment target ${zenoh_deployment_target}")

        # AND THE DEPLOYMENT TARGET IS WHY PROC MACROS MUST NOT BE STRIPPED.
        # zenoh-c's release profile sets debug = false, from which cargo infers
        # `-C strip=debuginfo`, and rustc's strip on macOS leaves the dylib's
        # LINKEDIT string pool mis-aligned. dyld tolerates that in a binary built
        # for an old OS and rejects it in one built for a current one, so setting
        # the deployment target above is what turns it into a failure:
        #
        #   dlopen(libpaste-<hash>.dylib): mis-aligned LINKEDIT string pool
        #
        # A proc macro is a dylib that rustc dlopens, and a proc macro rustc
        # cannot load is reported as a crate that does not exist -- "error[E0463]:
        # can't find crate for `paste`", pointing at token-cell, whose only sin is
        # depending on it. Nothing in the message mentions strip, dyld or the
        # deployment target, and the file it names is sitting right there.
        #
        # build-override is the narrow lever: it covers build scripts, proc macros
        # and their dependencies -- exactly the artifacts this host has to load --
        # and leaves libzenohc, the thing we actually ship, stripped as before.
        file(APPEND ${zenoh_cargo_config}
            "\n[profile.release.build-override]\n"
            "strip = \"none\"\n")

        # Guarded, because this appends to a cache variable: cargo rejects the
        # same --config given twice with "config `include` cycle detected", and
        # only on a later reconfigure.
        if(NOT "${ZENOHC_CARGO_FLAGS}" MATCHES "zenoh-cargo-config")
            list(APPEND ZENOHC_CARGO_FLAGS --config ${zenoh_cargo_config})
            set(ZENOHC_CARGO_FLAGS "${ZENOHC_CARGO_FLAGS}" CACHE STRING "Additional cargo flags" FORCE)
        endif()
    else()
        # Not fatal, but say so: the build still works, it just links a mix of
        # deployment targets and reports every one of them.
        message(WARNING
            "Could not determine the macOS deployment target to hand cargo. "
            "Expect \"object file was built for newer macOS version\" warnings "
            "from libzenohc.a; set CMAKE_OSX_DEPLOYMENT_TARGET to silence them.")
    endif()
endif()

# Fetch zenoh-c
FetchContent_Declare(
    zenohc
    GIT_REPOSITORY https://github.com/eclipse-zenoh/zenoh-c.git
    GIT_TAG ${ZENOHC_GIT_COMMIT}
    OVERRIDE_FIND_PACKAGE
)

# SHARED MEMORY, FOR THE MAP PATH AND NOTHING ELSE SO FAR. zenoh 1.10 can move
# a large payload between two processes on one host through an SHM pool instead
# of the socket, and since 1.10 it does so WITHOUT any application code: the
# `shared-memory` cargo feature plus `transport/shared_memory/transport_optimization`
# is the whole mechanism. The explicit ShmProvider API is a different thing,
# needs the unstable API as well, and is not used here.
#
# MEASURED, two processes on one host, real map_server answering a real 64-tile
# MapTileRequest:
#
#     9.4 MB reply (downtown block)   4.30 ms -> 2.15 ms, client CPU -72%
#     888 KB reply                    0.87 ms -> 0.62 ms, client CPU -34%
#
# It is not free everywhere, which is why SessionManager raises the size
# threshold: below roughly 100 KB the pool bookkeeping costs more than the
# socket copy it saves. On the real carplay video stream (15 KB median frame)
# turning it on cost 29% more subscriber CPU for no latency gain. See
# pub_sub/session_manager.cpp.
#
# Costs: libzenohc.a grows ~16 MB -> ~19 MB, and each session that actually uses
# the optimization maps a 16 MB pool.
set(ZENOHC_BUILD_WITH_SHARED_MEMORY ON CACHE BOOL "" FORCE)

# Configure zenoh-c options
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(ZENOHC_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ZENOHC_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(ZENOHC_INSTALL OFF CACHE BOOL "" FORCE)

FetchContent_MakeAvailable(zenohc)

# Copy zenoh-c license
file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/licenses/zenohc)
file(COPY ${zenohc_SOURCE_DIR}/LICENSE ${zenohc_SOURCE_DIR}/README.md
     DESTINATION ${CMAKE_BINARY_DIR}/licenses/zenohc)

# Write version info
file(WRITE ${CMAKE_BINARY_DIR}/licenses/zenohc/fetch_info.txt
"Library: zenoh-c
Repository: https://github.com/eclipse-zenoh/zenoh-c.git
Tag/Version: ${ZENOHC_GIT_COMMIT} (main, after 1.10.2)
Shallow Clone: FALSE
Patches Applied: None
")
