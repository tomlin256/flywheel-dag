# check_strict_flags.cmake — the files of a project that state its CI's strict configure flags state them as
# -Werror=author -Werror=deprecated.
#
# Run by a project's ctest as
#
#   cmake -DSOURCE_DIR=<dir> -DFILES=<path>;... -P check_strict_flags.cmake
#
# CMake 4.4 calls the "dev" diagnostic category "author": -Werror=dev is deprecated there, and a CMake that does not know a -W option
# ignores it without a word, so a gate spelled wrong still passes. Each file of FILES, a path relative to SOURCE_DIR, must say
# -Werror=author -Werror=deprecated and must not say -Werror=dev. FILES are the project's workflows that configure with the flags, and
# the documents that tell a reader to. A file that is not there is refused, and so is an empty FILES.
#
# SOURCE_DIR is a parameter so that a hand-made change can be made to a scratch copy of a project and must fail here.

cmake_minimum_required(VERSION 4.0)

set(usage "usage: cmake -DSOURCE_DIR=<dir> -DFILES=<path>;... -P check_strict_flags.cmake")
foreach(var IN ITEMS SOURCE_DIR FILES)
    if("${${var}}" STREQUAL "")
        message(FATAL_ERROR "${var} is not set\n${usage}")
    endif()
endforeach()

set(strict_text "-Werror=author -Werror=deprecated")
set(stale_flag -Werror=dev)

set(problems "")
set(count 0)
foreach(file IN LISTS FILES)
    if(file STREQUAL "")
        continue()
    endif()
    math(EXPR count "${count} + 1")
    if(NOT EXISTS "${SOURCE_DIR}/${file}" OR IS_DIRECTORY "${SOURCE_DIR}/${file}")
        string(APPEND problems "  ${file} cannot be read\n")
        continue()
    endif()
    file(READ "${SOURCE_DIR}/${file}" text)
    string(FIND "${text}" "${strict_text}" at)
    if(at EQUAL -1)
        string(APPEND problems "  ${file} does not say ${strict_text}\n")
    endif()
    string(FIND "${text}" "${stale_flag}" at)
    if(NOT at EQUAL -1)
        string(APPEND problems "  ${file} says ${stale_flag}, which CMake 4.4 deprecates\n")
    endif()
endforeach()
if(count EQUAL 0)
    message(FATAL_ERROR "FILES names no file\n${usage}")
endif()

if(NOT problems STREQUAL "")
    message(FATAL_ERROR "the strict configure flags are ${strict_text}, but in ${SOURCE_DIR}:\n${problems}")
endif()
message(STATUS "strict flags: ${count} files say ${strict_text} and none says ${stale_flag}")
