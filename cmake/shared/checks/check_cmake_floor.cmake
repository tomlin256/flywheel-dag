# check_cmake_floor.cmake — a checkout has one CMake floor: its root CMakeLists.txt states it, every other CMake file that states a
# minimum states the same, and README.md says it.
#
# Run by a project's ctest as
#
#   cmake -DSOURCE_DIR=<dir> [-DEXEMPT=<path>;...] -P check_cmake_floor.cmake
#
# The floor is the minimum that the root CMakeLists.txt gives cmake_minimum_required, and it must be one plain version and nothing
# more, as in VERSION 4.0: a <min>...<max> range sets every policy up to <max> to NEW in a CMake that knows them, which needs its own
# audit. Every other minimum in the checkout, in a script, a module, a package template or the project that a script writes, must be
# exactly that text, and README.md must say "CMake <floor> or later". Otherwise the next script copied from another project brings its
# older floor back, and nothing notices.
#
# It reads the whole text, comments and strings included, of every CMakeLists.txt, *.cmake and *.cmake.in below SOURCE_DIR, a name
# compared in any case, so that a checkout gets one verdict on every system: sub/Upper.CMAKE is read on a case-sensitive file system
# as on macOS. It skips the directories at the top of the checkout that hold what is not its own: a build tree (build*/ and
# cmake-build-*/, which hold the dependencies' files), .git/, and .claude/, .cache/ and node_modules/, which hold copies of a checkout
# and other projects' files; a file at the top is read whatever its name. A relative SOURCE_DIR is read from the working directory. A
# call is the command's name in any case, any spaces or tabs, and an open parenthesis, as CMake reads one, wherever the text holds it:
# one that follows a \n in a string is read too. It sets a minimum when VERSION is among its arguments, first or not, and then its
# arguments must be VERSION <floor> alone: FATAL_ERROR, which CMake ignores, is refused too. A refusal names each such call as
# file:line, the line where the call starts, with what it says.
#
# CMakePresets.json is not held to the floor: its cmakeMinimumRequired is the CMake that can read the file, not what the project needs,
# and raising it turns an older CMake's clear refusal at the root into a confusing one.
#
# EXEMPT names what is not read besides: paths relative to SOURCE_DIR, without . or .. in them, each a file, or a directory with
# everything below it. It is for files that state another minimum on purpose, as a copy of build-tools does in a project whose floor
# is above the copy's, 4.0. An entry at which there is no CMake file that this check would read, as after a rename, or one written
# another way, is refused: an exemption never exempts nothing.
#
# SOURCE_DIR is a parameter so that a hand-made change can be made to a scratch copy of a project and must fail here.

cmake_minimum_required(VERSION 4.0)

set(usage "usage: cmake -DSOURCE_DIR=<dir> [-DEXEMPT=<path>;...] -P check_cmake_floor.cmake")
if("${SOURCE_DIR}" STREQUAL "")
    message(FATAL_ERROR "SOURCE_DIR is not set\n${usage}")
endif()
# The files are found and named relative to it, which takes an absolute path.
get_filename_component(SOURCE_DIR "${SOURCE_DIR}" ABSOLUTE)

# A call of the command, as CMake reads one: its name in any case, any spaces or tabs, and an open parenthesis. The group is the text
# between the parentheses.
set(call_regex "[cC][mM][aA][kK][eE]_[mM][iI][nN][iI][mM][uU][mM]_[rR][eE][qQ][uU][iI][rR][eE][dD][ \t]*\\(([^)]*)\\)")

# newlines(<text> <out>): how many line breaks the text holds.
function(newlines text out)
    string(LENGTH "${text}" all)
    string(REPLACE "\n" "" rest "${text}")
    string(LENGTH "${rest}" kept)
    math(EXPR count "${all} - ${kept}")
    set(${out} ${count} PARENT_SCOPE)
endfunction()

# minimum_calls(<file> <prefix>): the calls in the file, comments and strings included, that set a minimum. Sets <prefix>_count and,
# for the i-th of them from 1, <prefix>_line_<i>, the line where it starts, and <prefix>_says_<i>, its arguments with each run of white
# space as one space.
function(minimum_calls file prefix)
    file(READ "${file}" text)
    set(count 0)
    set(line 1)
    while(TRUE)
        string(REGEX MATCH "${call_regex}" call "${text}")
        if(call STREQUAL "")
            break()
        endif()
        set(arguments "${CMAKE_MATCH_1}")
        # The first place the text holds the call is where the match starts: a match anywhere before it would have been found first.
        string(FIND "${text}" "${call}" at)
        string(SUBSTRING "${text}" 0 ${at} before)
        newlines("${before}" passed)
        math(EXPR line "${line} + ${passed}")
        if(arguments MATCHES "(^|[ \t\r\n])VERSION([ \t\r\n]|$)")
            math(EXPR count "${count} + 1")
            string(REGEX REPLACE "[ \t\r\n]+" " " says "${arguments}")
            string(STRIP "${says}" says)
            set(${prefix}_line_${count} ${line} PARENT_SCOPE)
            set(${prefix}_says_${count} "${says}" PARENT_SCOPE)
        endif()
        # The search goes on after the call, on the line where it ends.
        newlines("${call}" spanned)
        math(EXPR line "${line} + ${spanned}")
        string(LENGTH "${call}" length)
        math(EXPR after "${at} + ${length}")
        string(SUBSTRING "${text}" ${after} -1 text)
    endwhile()
    set(${prefix}_count ${count} PARENT_SCOPE)
endfunction()

# ── the floor ────────────────────────────────────────────────────────────────
set(root "${SOURCE_DIR}/CMakeLists.txt")
if(NOT EXISTS "${root}" OR IS_DIRECTORY "${root}")
    message(FATAL_ERROR "${root} is not there: the floor is the minimum that it states\n${usage}")
endif()
minimum_calls("${root}" root)
if(NOT root_count EQUAL 1)
    set(where "")
    if(root_count GREATER 0)
        set(lines "")
        foreach(i RANGE 1 ${root_count})
            list(APPEND lines ${root_line_${i}})
        endforeach()
        list(JOIN lines ", " lines)
        set(where ", at lines ${lines}")
    endif()
    message(FATAL_ERROR "found ${root_count} calls that set a minimum version in ${root}${where}; the floor is its one")
endif()
if(NOT root_says_1 MATCHES "^VERSION ([0-9]+(\\.[0-9]+)*)$")
    message(FATAL_ERROR "the floor, at ${root}:${root_line_1}, says ${root_says_1}: it must be VERSION and one plain version, and "
                        "nothing more")
endif()
set(floor "${CMAKE_MATCH_1}")

# ── the CMake files of the checkout ──────────────────────────────────────────
# Every file is listed, and a CMake file is told by its name in lower case: a glob of CMake's ignores case on macOS, not on Linux.
file(GLOB top RELATIVE "${SOURCE_DIR}" "${SOURCE_DIR}/*")
set(files "")
foreach(entry IN LISTS top)
    if(NOT IS_DIRECTORY "${SOURCE_DIR}/${entry}")
        set(found "${entry}")
    elseif(entry MATCHES "^(build.*|cmake-build-.*|\\.git|\\.claude|\\.cache|node_modules)$")
        continue()
    else()
        file(GLOB_RECURSE found RELATIVE "${SOURCE_DIR}" "${SOURCE_DIR}/${entry}/*")
    endif()
    foreach(path IN LISTS found)
        string(TOLOWER "${path}" name)
        if(name MATCHES "(^|/)(cmakelists\\.txt|[^/]*\\.cmake|[^/]*\\.cmake\\.in)$")
            list(APPEND files "${path}")
        endif()
    endforeach()
endforeach()

# ── the exempt files ─────────────────────────────────────────────────────────
# Each entry is matched against every file found, so that entries may overlap in any order.
set(exempt_files "")
foreach(entry IN LISTS EXEMPT)
    if(entry STREQUAL "")
        continue()
    endif()
    string(REGEX REPLACE "/+$" "" path "${entry}")
    set(here "")
    foreach(file IN LISTS files)
        string(FIND "${file}" "${path}/" at)
        if(file STREQUAL path OR at EQUAL 0)
            list(APPEND here "${file}")
        endif()
    endforeach()
    if(here STREQUAL "")
        message(FATAL_ERROR "EXEMPT ${entry}: it exempts nothing, for this check reads no CMake file at that path below "
                            "${SOURCE_DIR}. An entry is a file, or a directory, relative to SOURCE_DIR and without . or .. in it: "
                            "correct it or take it out")
    endif()
    list(APPEND exempt_files ${here})
endforeach()
set(exempt_count 0)
if(exempt_files)
    list(REMOVE_DUPLICATES exempt_files)
    list(LENGTH exempt_files exempt_count)
    list(REMOVE_ITEM files ${exempt_files})
endif()
list(SORT files)
list(LENGTH files file_count)

# ── every call that sets a minimum ───────────────────────────────────────────
set(problems "")
set(stating 0)
foreach(file IN LISTS files)
    minimum_calls("${SOURCE_DIR}/${file}" found)
    if(found_count EQUAL 0)
        continue()
    endif()
    foreach(i RANGE 1 ${found_count})
        math(EXPR stating "${stating} + 1")
        set(says "${found_says_${i}}")
        if(says STREQUAL "VERSION ${floor}")
            continue()
        elseif(says MATCHES "\\.\\.\\.")
            string(APPEND problems "  ${file}:${found_line_${i}} says ${says}, a range, not VERSION ${floor}\n")
        else()
            string(APPEND problems "  ${file}:${found_line_${i}} says ${says}, not VERSION ${floor}\n")
        endif()
    endforeach()
endforeach()

# ── the README ───────────────────────────────────────────────────────────────
set(phrase "CMake ${floor} or later")
if(NOT EXISTS "${SOURCE_DIR}/README.md" OR IS_DIRECTORY "${SOURCE_DIR}/README.md")
    string(APPEND problems "  README.md is not there, and it must say \"${phrase}\"\n")
else()
    file(READ "${SOURCE_DIR}/README.md" readme)
    string(FIND "${readme}" "${phrase}" at)
    if(at EQUAL -1)
        string(APPEND problems "  README.md does not say \"${phrase}\"\n")
    endif()
endif()

if(NOT problems STREQUAL "")
    message(FATAL_ERROR "the CMake floor is ${floor}, as ${root} states it, but:\n${problems}")
endif()
set(exempted "")
if(exempt_count GREATER 0)
    set(exempted ", ${exempt_count} exempt")
endif()
message(STATUS "the CMake floor is ${floor}: ${stating} calls state it in ${file_count} CMake files${exempted}, and README.md says so")
