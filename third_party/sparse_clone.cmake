# A clone of one directory of a large repository, at a tag whose commit is known.
#
#   cmake -DREPOSITORY=... -DTAG=... -DCOMMIT=... -DPATHS=dir;dir -DDESTINATION=... -P sparse_clone.cmake
#
# Files at the top of the repository (its licence) come along: sparse checkouts have them always.
function(run)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        list(JOIN ARGN " " command)
        message(FATAL_ERROR "failed (${result}): ${command}")
    endif()
endfunction()

find_program(GIT git REQUIRED)
file(REMOVE_RECURSE ${DESTINATION})
run(${GIT} -c advice.detachedHead=false clone --quiet --depth 1 --filter=blob:none --sparse --branch ${TAG}
    ${REPOSITORY} ${DESTINATION})
run(${GIT} -C ${DESTINATION} sparse-checkout set ${PATHS})

execute_process(COMMAND ${GIT} -C ${DESTINATION} rev-parse HEAD OUTPUT_VARIABLE head OUTPUT_STRIP_TRAILING_WHITESPACE)
if(NOT head STREQUAL COMMIT)
    message(FATAL_ERROR "${REPOSITORY}: ${TAG} is ${head}, not ${COMMIT}: the tag was moved")
endif()
