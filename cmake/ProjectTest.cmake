# SPDX-License-Identifier: GPL-3.0-or-later
#
# One way to register a test, so `ctest` sees all of them and they can be
# selected as a group.
#
#     add_project_test(TARGET airplay_test_hid LABELS airplay unit)
#
# Targets are named <component>_test_<subject> throughout, so `ctest -N` reads
# as a grouped list and `ctest -R <component>` selects one library's tests.
#
# Labels are how you pick a subset. Every test carries its component -- the
# part of its name before `_test_`, which this function checks -- plus at least
# one of:
#
#   unit   pure logic. No sockets, no clock, no hardware, no display.
#          Deterministic and fast. This is the set to run on every build.
#   net    opens a zenoh session, so it talks to the loopback network and pays
#          the runtime's startup and teardown. It can no longer be perturbed by
#          another session on the machine: every test runs with peer discovery
#          off, so it neither finds nor is found by anything. See the
#          PUB_SUB_NO_DISCOVERY note below.
#   gui    constructs Qt widgets. Forced onto the offscreen platform here so it
#          does not need a display.
#   slow   takes more than a second, usually because it measures real elapsed
#          time. Excluded by `ctest -LE slow` when you want a quick answer.
#
# A test registered here must FAIL by exit code. A program that only prints and
# always returns 0 is a demo, not a test -- register it as a target if it is
# useful, but do not add_project_test() it, because a green ctest run would then
# be telling you nothing.
#
# One binary may be registered more than once, when the same assertions are
# worth running under a different environment:
#
#     add_project_test(TARGET map_test_widget NAME map_test_widget_hidpi
#                      LABELS dashboard map gui ENVIRONMENT QT_SCALE_FACTOR=2)
#
# ARGS are passed to the program. WILL_FAIL inverts the result, for the test that
# proves a checker can fail at all.
#
# NEEDS_GL is for a test that draws on the GPU. On Linux it then runs through
# with_display.sh, which gives it an Xvfb where there is no display.
#
# NAME defaults to TARGET, and must be given when registering a target twice --
# ctest test names are unique. ENVIRONMENT entries are APPENDED to the ones this
# function sets, never replacing them.
#
# A test that cannot run here -- no zenoh session, no codec, a data file that is
# deliberately not in the repository -- returns PROJECT_TEST_SKIP_CODE, which
# this function defines for the target. ctest then reports it as skipped rather
# than passed, so a green run says what it actually exercised:
#
#     if (!pub_sub::SessionManager::getOrCreate())
#     {
#         SPDLOG_WARN("SKIP: no zenoh session on this host");
#         return PROJECT_TEST_SKIP_CODE;
#     }

function(add_project_test)
    cmake_parse_arguments(PT "WILL_FAIL;NEEDS_GL" "TARGET;NAME;TIMEOUT" "LABELS;ENVIRONMENT;ARGS" ${ARGN})

    if(NOT PT_TARGET)
        message(FATAL_ERROR "add_project_test: TARGET is required")
    endif()
    if(NOT TARGET ${PT_TARGET})
        message(FATAL_ERROR "add_project_test: no such target '${PT_TARGET}'")
    endif()
    if(NOT PT_LABELS)
        message(FATAL_ERROR "add_project_test(${PT_TARGET}): at least one LABEL is required")
    endif()

    if(NOT PT_NAME)
        set(PT_NAME ${PT_TARGET})
    endif()

    # The conventions above, checked rather than hoped for: every test carries a
    # tier, so `-L unit` really is every quick deterministic test, and the
    # component its name starts with, so `-L <component>` finds all of them.
    # Both had drifted -- widget tests labelled only `dashboard`, map_server's
    # labelled `map`.
    set(_tiers unit net gui slow)
    set(_has_tier FALSE)
    foreach(_tier IN LISTS _tiers)
        if(_tier IN_LIST PT_LABELS)
            set(_has_tier TRUE)
        endif()
    endforeach()
    if(NOT _has_tier)
        message(FATAL_ERROR "add_project_test(${PT_NAME}): LABELS needs one of unit, net, gui or slow")
    endif()
    if(NOT PT_NAME MATCHES "^([a-z0-9_]+)_test_[a-z0-9_]+$")
        message(FATAL_ERROR "add_project_test(${PT_NAME}): name it <component>_test_<subject>")
    endif()
    if(NOT CMAKE_MATCH_1 IN_LIST PT_LABELS)
        message(FATAL_ERROR "add_project_test(${PT_NAME}): LABELS must include its component, '${CMAKE_MATCH_1}'")
    endif()

    # Defined whether or not tests are built, so a test source compiles the same
    # way either way. 77 is the automake convention for "skipped".
    set(PROJECT_TEST_SKIP_CODE 77)
    target_compile_definitions(${PT_TARGET} PRIVATE PROJECT_TEST_SKIP_CODE=${PROJECT_TEST_SKIP_CODE})

    # -DBUILD_TESTING=OFF, in one place rather than in the forty-odd CMakeLists
    # that declare a test. The target stays DECLARED but drops out of `all`.
    # Checked after the argument validation above on purpose: a bad registration
    # must fail the same way whether or not tests are being built.
    if(NOT BUILD_TESTING)
        set_target_properties(${PT_TARGET} PROPERTIES EXCLUDE_FROM_ALL TRUE)
        return()
    endif()

    set(_launcher)
    if(PT_NEEDS_GL AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
        set(_launcher "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/with_display.sh")
    endif()
    # $<TARGET_FILE:>, because add_test only resolves a target's name when it
    # comes first.
    add_test(NAME ${PT_NAME} COMMAND ${_launcher} $<TARGET_FILE:${PT_TARGET}> ${PT_ARGS})
    set_tests_properties(${PT_NAME} PROPERTIES LABELS "${PT_LABELS}")

    # A test that proves a checker can fail: it passes only when the program
    # reports failure. Pair it with the same checker run for real.
    if(PT_WILL_FAIL)
        set_tests_properties(${PT_NAME} PROPERTIES WILL_FAIL TRUE)
    endif()

    # Default is generous: these are correctness tests, not benchmarks, and a
    # hang should be reported as a hang rather than by wedging the whole run.
    if(NOT PT_TIMEOUT)
        set(PT_TIMEOUT 120)
    endif()
    set_tests_properties(${PT_NAME} PROPERTIES TIMEOUT ${PT_TIMEOUT})
    set_tests_properties(${PT_NAME} PROPERTIES SKIP_RETURN_CODE ${PROJECT_TEST_SKIP_CODE})

    # ACCUMULATED, because set_tests_properties(ENVIRONMENT) REPLACES rather than
    # appends -- setting it twice silently drops the first one.
    # Seeded with the caller's, so a registration that asks for an extra
    # variable keeps the ones below rather than choosing between them.
    set(PT_ENVIRONMENT ${PT_ENVIRONMENT})

    # A Qt test must not need a display. The test binaries set this themselves
    # before constructing QApplication, but setting it here too means running
    # one by hand behaves the same way as running it under ctest.
    if("gui" IN_LIST PT_LABELS)
        list(APPEND PT_ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endif()

    # NO TEST JOINS THE MACHINE'S BUS, whether or not it is labelled `net`.
    #
    # Applied to every test rather than to the ones that look like they open a
    # zenoh session, because the test this was found on -- scope_test_panels --
    # is labelled `gui scope` and opens one anyway, through a window that builds
    # a live source three layers down. A rule that depends on remembering to
    # label a test correctly is a rule that fails exactly when someone forgets.
    #
    # Two sessions that find each other and then close together DEADLOCK in
    # zenoh's teardown, which is what `ctest -j8` was doing: an intermittent
    # 120 s timeout on whichever test happened to overlap another. They also
    # share a bus, so one test's samples land in another's subscriber. See the
    # note in pub_sub/session_manager.cpp.
    list(APPEND PT_ENVIRONMENT "PUB_SUB_NO_DISCOVERY=1")

    # Under REDLINE_SANITIZE, a finding fails the test with a stack. Leak
    # detection stays off because LeakSanitizer is unsupported on macOS, where
    # this build is run; turn it on by hand on Linux if a leak is the question.
    if(REDLINE_SANITIZE)
        list(APPEND PT_ENVIRONMENT
            "ASAN_OPTIONS=detect_leaks=0:abort_on_error=0:halt_on_error=1"
            "UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1")
    endif()

    set_tests_properties(${PT_NAME} PROPERTIES ENVIRONMENT "${PT_ENVIRONMENT}")
endfunction()
