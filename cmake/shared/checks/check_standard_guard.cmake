# check_standard_guard.cmake — every header that a project names refuses each C++ standard before the one it requires, with an
# #error that says "requires C++<STANDARD>".
#
# Run by a project's ctest as
#
#   cmake -DCXX=<compiler> -DINCLUDE_DIR=<dir> -DHEADERS=<glob>;... -DSTANDARD=<n> -DWORK_DIR=<dir> [-DINCLUDE_DIRS=<dir>;...]
#         -P check_standard_guard.cmake
#
# A project that builds as C++<STANDARD> never runs its guards, so nothing else would notice one that does not work: this holds the
# guards themselves. Each glob of HEADERS, relative to INCLUDE_DIR and without . or .. in it, must find a header there: a header added
# later is held with no change here, and a wrong path cannot pass by finding nothing. A glob's * matches any run of characters but /,
# its ? any one character but /, and every other character itself, in exact case on every system: a header is included by its exact
# name on a case-sensitive file system, so a glob that names one in another case finds it on no system. Each header found gets a
# unit of its own that includes it and nothing else, and the unit is preprocessed (-E) at every standard from C++17 below STANDARD,
# which come every three years: -std=c++17 and -std=c++20 for STANDARD=23. Each run must fail, and with "requires C++<STANDARD>": a
# header that preprocesses has no guard, and one that fails for another reason, such as an include that is not found, has not shown
# that it refuses. The guard is an #error, in the header or in one that it includes. A static_assert is no guard here, since
# preprocessing does not reach it; preprocessing is what keeps the headers' own dependencies from being parsed at a standard that
# they need not support.
#
# INCLUDE_DIRS are the include directories of the headers' dependencies, so that the guard is the only thing that can fail; an entry
# that is not a directory is refused. CXX takes GCC's options, as GCC and Clang do. Before the headers, a unit that includes nothing
# is preprocessed at each standard and must pass, so that a compiler that does not run, or that does not know a standard, is named as
# such and not blamed on the headers.
#
# The units go in a directory of their own below WORK_DIR, check_standard_guard-<random>, which it removes when it passes and keeps
# when it fails, so that a unit can be preprocessed again by hand. The name is new each time because on a container's bind mount of a
# host's files, a process that enters a directory removed and made again under the same name can fail to read its working directory.
# Every unit is written before any is preprocessed, and a unit's name is its header's whole path, so that two headers of one file
# name in two directories have a unit each. It reports, in one run, every glob that finds no header and every header that does not
# refuse a standard, naming the standard.
#
# INCLUDE_DIR is a parameter so that a hand-made change can be made to a scratch copy of a project and must fail here.

cmake_minimum_required(VERSION 4.0)

string(CONCAT usage "usage: cmake -DCXX=<compiler> -DINCLUDE_DIR=<dir> -DHEADERS=<glob>;... -DSTANDARD=<n> -DWORK_DIR=<dir> "
                    "[-DINCLUDE_DIRS=<dir>;...] -P check_standard_guard.cmake")
foreach(var IN ITEMS CXX INCLUDE_DIR HEADERS STANDARD WORK_DIR)
    if("${${var}}" STREQUAL "")
        message(FATAL_ERROR "${var} is not set\n${usage}")
    endif()
endforeach()
if(NOT "${STANDARD}" MATCHES "^[1-9][0-9]$" OR "${STANDARD}" LESS_EQUAL 17)
    message(FATAL_ERROR "STANDARD is '${STANDARD}', not the number of a C++ standard after C++17, such as 23\n${usage}")
endif()

# ── the parameters ───────────────────────────────────────────────────────────
get_filename_component(include_dir "${INCLUDE_DIR}" ABSOLUTE)
if(NOT IS_DIRECTORY "${include_dir}")
    message(FATAL_ERROR "INCLUDE_DIR ${INCLUDE_DIR} is not a directory\n${usage}")
endif()

set(wrong "")
set(include_flags "-I${include_dir}")
foreach(entry IN LISTS INCLUDE_DIRS)
    if(entry STREQUAL "")
        continue()
    endif()
    get_filename_component(dir "${entry}" ABSOLUTE)
    if(NOT IS_DIRECTORY "${dir}")
        string(APPEND wrong "  INCLUDE_DIRS ${entry} is not a directory\n")
        continue()
    endif()
    list(APPEND include_flags "-I${dir}")
endforeach()

set(globs "")
foreach(glob IN LISTS HEADERS)
    if(glob STREQUAL "")
        continue()
    endif()
    if(glob MATCHES "^/|^[A-Za-z]:|(^|/)\\.\\.?(/|$)")
        string(APPEND wrong "  HEADERS ${glob} is not a glob relative to INCLUDE_DIR without . or .. in it\n")
        continue()
    endif()
    list(APPEND globs "${glob}")
endforeach()
if(globs STREQUAL "" AND wrong STREQUAL "")
    message(FATAL_ERROR "HEADERS names no glob\n${usage}")
endif()
if(NOT wrong STREQUAL "")
    message(FATAL_ERROR "the parameters are wrong:\n${wrong}${usage}")
endif()

# The standards from C++17 below STANDARD, as the compiler spells them.
set(standards "")
set(number 17)
while(number LESS STANDARD)
    list(APPEND standards "c++${number}")
    math(EXPR number "${number} + 3")
endwhile()
list(TRANSFORM standards PREPEND "-std=" OUTPUT_VARIABLE spelled)
list(POP_BACK spelled last)
string(JOIN ", " standards_text ${spelled})
if(standards_text STREQUAL "")
    set(standards_text "${last}")
else()
    string(APPEND standards_text " and ${last}")
endif()

string(RANDOM LENGTH 8 ALPHABET abcdefghijklmnopqrstuvwxyz0123456789 suffix)
get_filename_component(run "${WORK_DIR}/check_standard_guard-${suffix}" ABSOLUTE)

# ── the compiler ─────────────────────────────────────────────────────────────
file(WRITE "${run}/control/includes_nothing.cpp" "")
foreach(standard IN LISTS standards)
    execute_process(COMMAND "${CXX}" "-std=${standard}" -E "${run}/control/includes_nothing.cpp"
        RESULT_VARIABLE rc OUTPUT_QUIET ERROR_VARIABLE err)
    if(NOT rc STREQUAL "0")
        message(FATAL_ERROR "CXX ${CXX} cannot preprocess a unit that includes nothing at -std=${standard} (${rc}), so it cannot hold "
                            "a header to that standard. CXX is a compiler that takes GCC's options, such as GCC or Clang, and that "
                            "knows each of ${standards_text}:\n${err}")
    endif()
endforeach()

# ── the headers, each in a unit of its own ───────────────────────────────────
# glob_regex(<glob> <out>): the regular expression that matches, in exact case, the paths that <glob> matches.
function(glob_regex glob out)
    set(regex "${glob}")
    foreach(special IN ITEMS "\\" "^" "$" "." "+" "|" "(" ")" "[" "]")
        string(REPLACE "${special}" "\\${special}" regex "${regex}")
    endforeach()
    string(REPLACE "*" "[^/]*" regex "${regex}")
    string(REPLACE "?" "[^/]" regex "${regex}")
    set(${out} "^${regex}$" PARENT_SCOPE)
endfunction()

# Every file below INCLUDE_DIR, named as its directories hold it, which each glob's expression then matches. A glob of CMake's ignores
# case on macOS, not on Linux, and a directory that it names, it returns in the glob's spelling.
file(GLOB_RECURSE below FOLLOW_SYMLINKS LIST_DIRECTORIES false RELATIVE "${include_dir}" "${include_dir}/*")
set(problems "")
set(headers "")
foreach(glob IN LISTS globs)
    glob_regex("${glob}" regex)
    set(found "${below}")
    list(FILTER found INCLUDE REGEX "${regex}")
    if(found STREQUAL "")
        string(APPEND problems "  HEADERS ${glob} finds no header below ${include_dir}, its names matched in exact case\n")
    endif()
    list(APPEND headers ${found})
endforeach()
list(REMOVE_DUPLICATES headers)
list(SORT headers)
list(LENGTH headers count)

set(units "")
foreach(header IN LISTS headers)
    set(unit "${run}/units/${header}.cpp")
    file(WRITE "${unit}" "#include <${header}>\n")
    list(APPEND units "${unit}")
endforeach()

# ── each unit at each standard ───────────────────────────────────────────────
foreach(header unit IN ZIP_LISTS headers units)
    foreach(standard IN LISTS standards)
        execute_process(COMMAND "${CXX}" "-std=${standard}" -E ${include_flags} "${unit}"
            RESULT_VARIABLE rc OUTPUT_QUIET ERROR_VARIABLE err)
        if(rc STREQUAL "0")
            string(APPEND problems "  ${header}: preprocesses at -std=${standard} with no error\n")
        elseif(NOT err MATCHES "requires C\\+\\+${STANDARD}")
            string(STRIP "${err}" err)
            string(SUBSTRING "${err}" 0 1000 shown)
            string(REPLACE "\n" "\n      " shown "${shown}")
            string(APPEND problems "  ${header}: fails at -std=${standard}, but not with 'requires C++${STANDARD}':\n      ${shown}\n")
        endif()
    endforeach()
endforeach()

if(NOT problems STREQUAL "")
    string(JOIN " " flags_text ${include_flags})
    message(FATAL_ERROR "the headers below ${include_dir} must each refuse ${standards_text} with 'requires C++${STANDARD}':\n"
                        "${problems}"
                        "A header refuses a standard with an #error that the preprocessor reaches there, in the header or in one that "
                        "it includes, and that says 'requires C++${STANDARD}'. The units are in ${run}/units: preprocess one again "
                        "with\n"
                        "  ${CXX} -std=<standard> -E ${flags_text} <unit>")
endif()
file(REMOVE_RECURSE "${run}")
if(count EQUAL 1)
    set(held "1 header refuses")
else()
    set(held "${count} headers refuse")
endif()
message(STATUS "standard guard: ${held} ${standards_text} with 'requires C++${STANDARD}'")
