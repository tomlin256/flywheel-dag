# check_copy_tag.cmake — a project's copy of build-tools is the tag that its MANIFEST names: the tag is at the MANIFEST's commit, and the
# copy is the tag's payload, byte for byte.
#
# Run by the project's CI as
#
#   cmake -DCOPY_DIR=<dir> -DSCRATCH_DIR=<dir> [-DREPOSITORY=<url>] -P <dir>/checks/check_copy_tag.cmake
#
# It fetches the tag, with no more history, from REPOSITORY (by default https://github.com/tomlin256/build-tools.git) into a directory
# of its own under SCRATCH_DIR, check_copy_tag-<random>, which it removes when it passes. The name is new each time because on a
# container's bind mount of a host's files, a process that enters a directory removed and made again under the same name can fail to
# read its working directory. It is what catches a file edited together with its line of the MANIFEST, which check_copy.cmake, beside
# it, cannot see. It needs git and the network.
#
# COPY_DIR is a parameter so that a hand-made change can be made to a scratch copy and must fail here.

cmake_minimum_required(VERSION 4.0)

set(usage "usage: cmake -DCOPY_DIR=<dir> -DSCRATCH_DIR=<dir> [-DREPOSITORY=<url>] -P check_copy_tag.cmake")
foreach(var IN ITEMS COPY_DIR SCRATCH_DIR)
    if("${${var}}" STREQUAL "")
        message(FATAL_ERROR "${var} is not set\n${usage}")
    endif()
endforeach()
if("${REPOSITORY}" STREQUAL "")
    set(REPOSITORY https://github.com/tomlin256/build-tools.git)
endif()

# What tools/vendor.cmake copies.
set(payload VERSION LICENSE modules checks)

find_program(git_program NAMES git)
if(NOT git_program)
    message(FATAL_ERROR "check_copy_tag: git is not on PATH")
endif()
# A caller's git environment must not send these commands to another repository, and a fetch must never wait for a password.
foreach(var IN ITEMS GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE GIT_OBJECT_DIRECTORY GIT_COMMON_DIR)
    unset(ENV{${var}})
endforeach()
set(ENV{GIT_TERMINAL_PROMPT} 0)

get_filename_component(copy "${COPY_DIR}" ABSOLUTE)
string(RANDOM LENGTH 8 ALPHABET abcdefghijklmnopqrstuvwxyz0123456789 suffix)
get_filename_component(work "${SCRATCH_DIR}/check_copy_tag-${suffix}" ABSOLUTE)
if(NOT EXISTS "${copy}/MANIFEST")
    message(FATAL_ERROR "check_copy_tag: ${copy} has no MANIFEST, so it is no copy of build-tools")
endif()
file(STRINGS "${copy}/MANIFEST" header LIMIT_COUNT 1)
if(NOT header MATCHES "^build-tools (v[0-9]+\\.[0-9]+\\.[0-9]+|untagged) ([0-9a-f]+)$")
    message(FATAL_ERROR "check_copy_tag: ${copy}/MANIFEST is malformed: its first line is '${header}', not 'build-tools <tag> <commit>'")
endif()
set(tag "${CMAKE_MATCH_1}")
set(commit "${CMAKE_MATCH_2}")
if(tag STREQUAL "untagged")
    message(FATAL_ERROR "check_copy_tag: ${copy} is untagged, a copy of the commit ${commit} made to try it: there is no tag to hold it to")
endif()

# git_run(<what> <output> <arguments>...): git in the scratch clone; a failure ends the check and says <what> failed.
function(git_run what out_var)
    execute_process(COMMAND "${git_program}" -c core.autocrlf=false -c core.eol=lf -C "${work}/clone" ${ARGN}
        RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 300)
    if(NOT rc STREQUAL "0")
        message(FATAL_ERROR "check_copy_tag: cannot ${what} (${rc})\n${err}")
    endif()
    string(STRIP "${out}" out)
    set(${out_var} "${out}" PARENT_SCOPE)
endfunction()

file(MAKE_DIRECTORY "${work}/clone" "${work}/payload")
git_run("make a scratch repository" ignored init --quiet)
git_run("fetch the tag ${tag} from ${REPOSITORY}" ignored fetch --quiet --depth 1 "${REPOSITORY}" "refs/tags/${tag}")
git_run("read the commit of the tag ${tag}" at rev-parse --verify "FETCH_HEAD^{commit}")
git_run("archive the tag ${tag}" ignored archive --format=tar "--output=${work}/payload.tar" "${at}" -- ${payload})
file(ARCHIVE_EXTRACT INPUT "${work}/payload.tar" DESTINATION "${work}/payload")

set(problems "")
if(NOT at STREQUAL commit)
    string(APPEND problems "\n  MANIFEST: says the commit ${commit}, and the tag ${tag} is at ${at}")
endif()

file(GLOB_RECURSE in_tag RELATIVE "${work}/payload" "${work}/payload/*")
foreach(path IN LISTS in_tag)
    if(NOT EXISTS "${copy}/${path}" OR IS_DIRECTORY "${copy}/${path}")
        string(APPEND problems "\n  ${path}: missing, and the tag has it")
        continue()
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${work}/payload/${path}" "${copy}/${path}"
        RESULT_VARIABLE rc OUTPUT_QUIET ERROR_QUIET)
    if(NOT rc STREQUAL "0")
        string(APPEND problems "\n  ${path}: differs from the tag")
    endif()
endforeach()
file(GLOB_RECURSE in_copy RELATIVE "${copy}" "${copy}/*")
foreach(path IN LISTS in_copy)
    get_filename_component(name "${path}" NAME)
    if(path STREQUAL "MANIFEST" OR name STREQUAL ".DS_Store" OR path IN_LIST in_tag)
        continue()
    endif()
    string(APPEND problems "\n  ${path}: not in the tag")
endforeach()

if(NOT problems STREQUAL "")
    message(FATAL_ERROR "check_copy_tag: ${copy} is not build-tools ${tag}:${problems}\n"
                        "The copy is never edited in place: change build-tools, release it, and copy the release with its "
                        "tools/vendor.cmake.")
endif()
file(REMOVE_RECURSE "${work}")
list(LENGTH in_tag count)
message(STATUS "check_copy_tag: ${copy} is the tag ${tag} (${commit}), ${count} files")
