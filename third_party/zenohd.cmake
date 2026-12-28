# The zenoh router, built from the revision of zenoh that zenoh-c's Cargo.lock
# names -- read from the lockfile, not written here, so the router and the
# library cannot drift apart.
#
# transport_ws needs no flag: it is in the `zenoh` crate's default feature set,
# and zenohd's own default is ["zenoh/default"]. The ws listener is what the web
# console's browser client connects to; a browser cannot be a zenoh peer.
#
# This file must be included AFTER zenoh-c.cmake, which defines zenohc_SOURCE_DIR.

# redline_install_program() lives here. Included by a path relative to this
# file, not by module name: third_party is configured at root line 68, and the
# root does not include(ProjectInstall) until line ~127.
include(${CMAKE_CURRENT_LIST_DIR}/../cmake/ProjectInstall.cmake)

# OFF by default: it is a second clone and a 300+ crate cargo build, and a
# developer running the cluster on a laptop has no use for a router. The image
# turns it on (EXTRA_OECMAKE in redline-dashboard_1.0.bb).
option(REDLINE_BUILD_ZENOHD "Build the zenoh router at the revision zenoh-c uses" OFF)

if(REDLINE_BUILD_ZENOHD)
    find_program(REDLINE_CARGO cargo REQUIRED)

    file(STRINGS ${zenohc_SOURCE_DIR}/Cargo.lock zenoh_lock_sources
         REGEX "^source = \"git\\+https://github.com/eclipse-zenoh/zenoh\\.git")
    list(REMOVE_DUPLICATES zenoh_lock_sources)
    if(NOT zenoh_lock_sources MATCHES "^[^;]*#([0-9a-f]+)\"$")
        message(FATAL_ERROR
            "zenohd: expected exactly one zenoh revision in ${zenohc_SOURCE_DIR}/Cargo.lock, "
            "found: ${zenoh_lock_sources}")
    endif()
    set(zenoh_rust_commit ${CMAKE_MATCH_1})

    FetchContent_Declare(
        zenoh_rust
        GIT_REPOSITORY https://github.com/eclipse-zenoh/zenoh.git
        GIT_TAG ${zenoh_rust_commit}
    )
    FetchContent_MakeAvailable(zenoh_rust)

    # A target directory of its own. Sharing zenoh-c's would buy almost nothing:
    # zenohd resolves `zenoh` with internal/plugins/runtime_plugins/unstable on
    # top of the defaults, cargo keys artifacts on the exact feature set, and the
    # two are separate workspaces where no feature unification applies. Keeping
    # them apart also keeps zenohd's features from ever reaching the library
    # build, which deliberately sets ZENOHC_BUILD_WITH_UNSTABLE_API OFF.
    set(zenohd_target_dir ${CMAKE_BINARY_DIR}/zenohd-target)

    # WHERE CARGO ACTUALLY PUTS IT depends on whether it was told a target
    # triple. Given one, cargo writes <target-dir>/<triple>/release/; given
    # none, <target-dir>/release/. The Yocto recipe exports
    # CARGO_BUILD_TARGET=${RUST_TARGET_SYS} -- deliberately through the
    # environment rather than a bare --target, because that is what zenoh-c
    # already reads -- so the cross build takes the first form and a desktop
    # build the second.
    #
    # Hardcoding the desktop layout is exactly the bug this replaces: the image
    # built zenohd fine and then failed do_install with
    #
    #   file INSTALL cannot find ".../zenohd-target/release/zenohd"
    #
    # while the binary sat in .../zenohd-target/x86_64-redline-linux-gnu/release/.
    # It could only ever fail in the cross build, which is the one place nobody
    # runs by hand.
    if(NOT "$ENV{CARGO_BUILD_TARGET}" STREQUAL "")
        set(zenohd_binary ${zenohd_target_dir}/$ENV{CARGO_BUILD_TARGET}/release/zenohd)
        message(STATUS "zenohd: cross build, expecting $ENV{CARGO_BUILD_TARGET}/release/zenohd")
    else()
        set(zenohd_binary ${zenohd_target_dir}/release/zenohd)
    endif()

    # ALWAYS RUN, AND LET CARGO DECIDE. An OUTPUT rule with no DEPENDS ran
    # once and never again, so a zenoh bump left the old router installed beside
    # a new library. Listing the inputs instead would mean listing a 300-crate
    # workspace; cargo already fingerprints it, so an up-to-date build is only
    # that check.
    #
    # ALL, because redline_install_program() installs a path rather than a
    # target: nothing else would cause it to be built, and the install would
    # then land on a file that was never written. BYPRODUCTS so Ninja knows
    # where the file comes from.
    add_custom_target(zenohd ALL
        COMMAND ${REDLINE_CARGO} build --release
                -p zenohd
                --manifest-path ${zenoh_rust_SOURCE_DIR}/Cargo.toml
                --target-dir ${zenohd_target_dir}
        BYPRODUCTS ${zenohd_binary}
        COMMENT "Building zenohd (cargo decides what is stale)"
        VERBATIM
    )

    redline_install_program(PROGRAM ${zenohd_binary} COMPONENT nodes)

    file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/licenses/zenohd)
    file(WRITE ${CMAKE_BINARY_DIR}/licenses/zenohd/fetch_info.txt
"Library: zenohd
Repository: https://github.com/eclipse-zenoh/zenoh.git (workspace member `zenohd`)
Tag/Version: ${zenoh_rust_commit} (from zenoh-c's Cargo.lock)
Shallow Clone: FALSE
Patches Applied: None
")
endif()
