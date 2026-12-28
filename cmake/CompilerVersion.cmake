# Refuse a compiler too old for this tree at configure time, by name, rather than
# as a scatter of template errors half an hour into the build.
#
# What an older one lacks: a computed static_assert message (canopen), clang's
# 2048-deep fold expressions (csym's larger factors; it was 256), and
# std::jthread without a flag (libc++).
#
# Apple numbers its clang separately from LLVM, so it gets its own row: Xcode
# 26.3 is still Apple clang 17, and fails.
set(REDLINE_MIN_GNU 15)
set(REDLINE_MIN_Clang 21)
set(REDLINE_MIN_AppleClang 21)

if(NOT DEFINED REDLINE_MIN_${CMAKE_CXX_COMPILER_ID})
    message(WARNING "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} is not a compiler this tree is built with")
elseif(CMAKE_CXX_COMPILER_VERSION VERSION_LESS REDLINE_MIN_${CMAKE_CXX_COMPILER_ID})
    set(_hint "")
    if(CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
        string(CONCAT _hint "\nWhere a newer Xcode does not run, Homebrew's LLVM does:\n"
            "  brew install llvm\n"
            "  cmake --fresh -S . -B build -DCMAKE_C_COMPILER=$(brew --prefix llvm)/bin/clang -DCMAKE_CXX_COMPILER=$(brew --prefix llvm)/bin/clang++\n"
            "--fresh forgets the build tree's cached options, so pass again any you had set.")
    endif()
    message(FATAL_ERROR
        "${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION} is too old: "
        "this tree needs ${REDLINE_MIN_${CMAKE_CXX_COMPILER_ID}} or newer.\n"
        "  ${CMAKE_CXX_COMPILER}${_hint}")
endif()
