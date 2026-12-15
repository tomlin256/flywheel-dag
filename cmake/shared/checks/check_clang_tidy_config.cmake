# check_clang_tidy_config.cmake — a project's .clang-tidy and .clangd are the one configuration that the clang-tidy gate and the
# editor share, and its root registers the gate after the last of its directories.
#
# Run by a project's ctest as
#
#   cmake -DSOURCE_DIR=<dir> -DHEADER_DIRS=<dir>;... -DOWN_HEADER_DIR=<dir> -P check_clang_tidy_config.cmake
#
# It reads SOURCE_DIR's .clang-tidy, .clangd and root CMakeLists.txt and lists the headers below HEADER_DIRS, directories relative
# to SOURCE_DIR. It needs no clang-tidy and no build, so it runs in every tree: the editor reads .clang-tidy whether or not the gate
# is on. OWN_HEADER_DIR is the directory below include/ at which build_tools_add_clang_tidy_tests lays the own header's canary, the
# call's own OWN_HEADER_DIR. What it holds:
#
#   - HeaderFilterRegex: '<regex>', on one line, admits every header (a file whose name ends in .hpp, .h, .hxx or .inl, in that
#     case) below the directories of HEADER_DIRS, of which there is one at least, and the own header's canary at its place below a
#     tree, <tree>/clang_tidy_canary/include/<OWN_HEADER_DIR>/canary_own.hpp. The gate reports a finding in a header only where
#     the header's path is admitted, so a header that is not is checked through its includers and itself silently not, and a
#     canary that is not fails clang_tidy_canary_own_header in every tree with the gate on. It does not admit the canary that the
#     module lays outside them, <tree>/clang_tidy_canary/outside/canary_outside.hpp: a filter that does can admit the own header's
#     canary by a part other than OWN_HEADER_DIR's, as one that '.*' or a directory above the tree matches, so that canary cannot
#     then fail, and clang_tidy_canary_own_header fails where the filter admits it.
#   - ExcludeHeaderFilterRegex is '/_deps/', on one line. It keeps out every fetched dependency's header, even one in a directory
#     that the filter admits, as the dependency canary's <tree>/clang_tidy_canary/_deps/canary-src/tests/canary_dep.hpp is. A
#     header is admitted where the filter matches its path and the exclusion does not, so a header of the project's own below a
#     _deps directory is refused too.
#   - Checks is set, and WarningsAsErrors is not: clangd would show every finding in the editor as an error, and the gate passes
#     --warnings-as-errors=* itself.
#   - The root's last call of build_tools_add_clang_tidy_tests comes after its last call of add_subdirectory. The units are read
#     from the targets, so a directory added after the call has its units left out; clang_tidy_units notices that in a tree with
#     the gate on, and this holds the text of the root in every tree.
#   - .clangd names a CompilationDatabase, a directory and not None or Ancestors, each time that it sets one, and has no ClangTidy
#     section: .clang-tidy is the one list of checks, so the editor and the gate cannot disagree about what is checked.
#
# clang-tidy matches a filter against a header's absolute path, so a path is matched as <checkout>/<path below SOURCE_DIR>, and a
# canary's as <checkout>/<tree>/<place>, with /checkout as the checkout and build/tree as the tree: a filter anchored at the
# checkout's top admits no header, and the verdict does not depend on where the checkout or its tree lives. It matches with
# CMake's regular expressions, which read a filter of directory names as clang-tidy does. The headers are every file below
# HEADER_DIRS whose name ends in one of the four, matched in that case on every host. The two files are read as clang-tidy and
# clangd read their keys: a CR breaks a line, as YAML reads it; a line whose first character other than a space or a tab is # is a
# comment; one of .clang-tidy's keys starts its line, and WarningsAsErrors is refused at any indent; in .clangd, a # after a space
# or a tab starts a comment too, and a key may be indented below its section or follow a { or a , of a flow mapping. The root is
# read as CMake reads it: a CR is a space; a line comment (# to the end of its line) and a bracket comment (#[[ to ]], with as
# many = between the brackets at each end), a quoted argument ("...", where \ escapes the next character) and a bracket argument
# ([[ to ]] where an argument starts) hold no call, and an escaped character outside them, as \# and \", is a letter. A call is a
# command's name in any case at the start of a line, after any spaces and tabs, then any spaces and tabs and an open parenthesis:
# CMake takes no command after another on its line.
#
# SOURCE_DIR is a parameter so that a hand-made change can be made to a scratch copy of a project and must fail here.

cmake_minimum_required(VERSION 4.0)

string(CONCAT usage "usage: cmake -DSOURCE_DIR=<dir> -DHEADER_DIRS=<dir>;... -DOWN_HEADER_DIR=<dir> "
                    "-P check_clang_tidy_config.cmake")
if("${SOURCE_DIR}" STREQUAL "")
    message(FATAL_ERROR "SOURCE_DIR is not set\n${usage}")
endif()
if(NOT IS_DIRECTORY "${SOURCE_DIR}")
    message(FATAL_ERROR "SOURCE_DIR ${SOURCE_DIR} is not a directory\n${usage}")
endif()
# The headers are named relative to it, which takes an absolute path.
cmake_path(ABSOLUTE_PATH SOURCE_DIR NORMALIZE)
string(REGEX REPLACE "(.)/+$" "\\1" SOURCE_DIR "${SOURCE_DIR}")

# A path relative to SOURCE_DIR: names joined by /, none of them . or .., and no / at either end.
set(relative "^[A-Za-z0-9_+-][A-Za-z0-9_.+-]*(/[A-Za-z0-9_+-][A-Za-z0-9_.+-]*)*$")

set(header_dirs "")
set(bad "")
foreach(dir IN LISTS HEADER_DIRS)
    if(dir STREQUAL "")
        continue()
    endif()
    if(NOT dir MATCHES "${relative}")
        string(APPEND bad "\n  '${dir}' is not a path relative to SOURCE_DIR, of names that are not . or ..")
    elseif(NOT IS_DIRECTORY "${SOURCE_DIR}/${dir}")
        string(APPEND bad "\n  '${dir}' is not a directory of ${SOURCE_DIR}")
    else()
        list(APPEND header_dirs "${dir}")
    endif()
endforeach()
if(NOT bad STREQUAL "")
    message(FATAL_ERROR "HEADER_DIRS names what this check cannot read:${bad}\n${usage}")
endif()
if(header_dirs STREQUAL "")
    message(FATAL_ERROR "HEADER_DIRS is not set: it names the directories, relative to SOURCE_DIR, whose headers the filter must "
                        "admit\n${usage}")
endif()
if("${OWN_HEADER_DIR}" STREQUAL "")
    message(FATAL_ERROR "OWN_HEADER_DIR is not set: it is the directory below include/ at which build_tools_add_clang_tidy_tests "
                        "lays the own header's canary, the call's OWN_HEADER_DIR\n${usage}")
endif()
if(NOT OWN_HEADER_DIR MATCHES "${relative}")
    message(FATAL_ERROR "OWN_HEADER_DIR is '${OWN_HEADER_DIR}', not a path below include/ of names that are not . or ..\n${usage}")
endif()

set(missing "")
foreach(name IN ITEMS .clang-tidy .clangd CMakeLists.txt)
    if(NOT EXISTS "${SOURCE_DIR}/${name}" OR IS_DIRECTORY "${SOURCE_DIR}/${name}")
        string(APPEND missing "\n  ${SOURCE_DIR}/${name} does not exist")
    endif()
endforeach()
if(NOT missing STREQUAL "")
    message(FATAL_ERROR "the clang-tidy configuration of ${SOURCE_DIR} cannot be read:${missing}")
endif()
file(READ "${SOURCE_DIR}/.clang-tidy" tidy)
file(READ "${SOURCE_DIR}/.clangd" clangd)
file(READ "${SOURCE_DIR}/CMakeLists.txt" root)
# file(READ) drops the CR of a CRLF. YAML reads a CR alone as a line break, and CMake reads one as a space.
string(REPLACE "\r" "\n" tidy "${tidy}")
string(REPLACE "\r" "\n" clangd "${clangd}")
string(REPLACE "\r" " " root "${root}")

set(failures "")

# key_value(<key> <out>): the value of <key>: '<regex>' in .clang-tidy, on the one line that sets it. <out> is empty and
# <out>_problem says why where no line sets it, or several do, or the value is not in single quotes; <out>_set is whether a line
# sets it. Each hit of the search is the key alone, so that a semicolon or a bracket of a value cannot change the count.
function(key_value key out)
    string(REGEX MATCHALL "\n${key}:" hits "\n${tidy}")
    list(LENGTH hits count)
    set(${out} "" PARENT_SCOPE)
    set(${out}_set FALSE PARENT_SCOPE)
    set(${out}_problem "" PARENT_SCOPE)
    if(count EQUAL 0)
        return()
    endif()
    set(${out}_set TRUE PARENT_SCOPE)
    if(count GREATER 1)
        set(${out}_problem ".clang-tidy sets ${key} on ${count} lines, and clang-tidy reads one of them: set it once" PARENT_SCOPE)
        return()
    endif()
    if(NOT "\n${tidy}" MATCHES "\n${key}:[ \t]*'([^'\n]*)'")
        set(${out}_problem ".clang-tidy has no ${key} of the form '<regex>'" PARENT_SCOPE)
        return()
    endif()
    set(${out} "${CMAKE_MATCH_1}" PARENT_SCOPE)
endfunction()

# ── the filter and the exclusion ─────────────────────────────────────────────
key_value(HeaderFilterRegex filter)
key_value(ExcludeHeaderFilterRegex exclusion)
if(NOT filter_set)
    string(APPEND failures "\n  .clang-tidy has no HeaderFilterRegex of the form '<regex>'")
elseif(NOT filter_problem STREQUAL "")
    string(APPEND failures "\n  ${filter_problem}")
endif()
if(NOT exclusion_set)
    string(APPEND failures "\n  .clang-tidy has no ExcludeHeaderFilterRegex: it must be '/_deps/', which keeps out every fetched "
                           "dependency's header, even one in a directory that the filter admits")
elseif(NOT exclusion_problem STREQUAL "")
    string(APPEND failures "\n  ${exclusion_problem}")
elseif(NOT exclusion STREQUAL "/_deps/")
    string(APPEND failures "\n  .clang-tidy's ExcludeHeaderFilterRegex is '${exclusion}', not '/_deps/', which keeps out every "
                           "fetched dependency's header, the dependency canary's among them")
endif()

# admitted(<path> <out>): "" where the filter matches <path> and the exclusion, where it is read, does not; otherwise what keeps
# <path> out. An empty filter admits nothing, as clang-tidy reads it, where an empty regular expression of CMake's matches anything.
function(admitted path out)
    if("${filter}" STREQUAL "" OR NOT "${path}" MATCHES "${filter}")
        set(${out} "HeaderFilterRegex" PARENT_SCOPE)
    elseif(NOT "${exclusion}" STREQUAL "" AND "${path}" MATCHES "${exclusion}")
        set(${out} "ExcludeHeaderFilterRegex" PARENT_SCOPE)
    else()
        set(${out} "" PARENT_SCOPE)
    endif()
endfunction()

# Every file, and then the names that end in an extension of a header, in its case: a glob of *.hpp ignores case where the file
# system does, so that X.HPP would be a header on a Mac and not on Linux.
set(headers "")
foreach(dir IN LISTS header_dirs)
    file(GLOB_RECURSE found LIST_DIRECTORIES false RELATIVE "${SOURCE_DIR}" "${SOURCE_DIR}/${dir}/*")
    foreach(file IN LISTS found)
        if(file MATCHES "[.](hpp|h|hxx|inl)$")
            list(APPEND headers "${file}")
        endif()
    endforeach()
endforeach()
list(REMOVE_DUPLICATES headers)
list(SORT headers)
list(LENGTH headers count)
string(REPLACE ";" ", " dirs_text "${header_dirs}")
if(count EQUAL 0)
    string(APPEND failures "\n  found no header (.hpp, .h, .hxx or .inl) below HEADER_DIRS (${dirs_text}) in ${SOURCE_DIR}: is "
                           "SOURCE_DIR the checkout, and are these its directories of headers?")
endif()

# The absolute paths that clang-tidy matches, as if the checkout were /checkout and its tree build/tree.
set(checkout "/checkout")
set(own_canary "${checkout}/build/tree/clang_tidy_canary/include/${OWN_HEADER_DIR}/canary_own.hpp")
set(outside_canary "${checkout}/build/tree/clang_tidy_canary/outside/canary_outside.hpp")
if(filter_set AND filter_problem STREQUAL "")
    set(unadmitted "")
    foreach(header IN LISTS headers)
        admitted("${checkout}/${header}" kept_out_by)
        if(NOT kept_out_by STREQUAL "")
            string(APPEND unadmitted "\n    ${header} (${kept_out_by})")
        endif()
    endforeach()
    if(NOT unadmitted STREQUAL "")
        string(APPEND failures "\n  .clang-tidy does not admit these headers, whose findings would be silently left out (HeaderFilterRegex "
                               "is '${filter}'):${unadmitted}")
    endif()
    admitted("${own_canary}" kept_out_by)
    if(NOT kept_out_by STREQUAL "")
        string(APPEND failures "\n  .clang-tidy does not admit the own header's canary at ${own_canary} (${kept_out_by}), so "
                               "clang_tidy_canary_own_header would fail: OWN_HEADER_DIR is ${OWN_HEADER_DIR}, and the filter is "
                               "'${filter}'")
    endif()
    admitted("${outside_canary}" kept_out_by)
    if(kept_out_by STREQUAL "")
        string(APPEND failures "\n  .clang-tidy admits ${outside_canary}, a header of the tree below no directory of the project's: "
                               "a filter that admits it can admit the own header's canary by a part other than OWN_HEADER_DIR's, "
                               "so that canary cannot then fail, and clang_tidy_canary_own_header fails in a tree with the gate on "
                               "(HeaderFilterRegex is '${filter}')")
    endif()
endif()

# ── the checks ───────────────────────────────────────────────────────────────
if(NOT "\n${tidy}" MATCHES "\nChecks:")
    string(APPEND failures "\n  .clang-tidy has no Checks")
endif()
if("\n${tidy}" MATCHES "\n[ \t]*WarningsAsErrors[ \t]*:")
    string(APPEND failures "\n  .clang-tidy has WarningsAsErrors, which clangd would show as an error on every finding: the gate "
                           "passes --warnings-as-errors=* itself")
endif()

# ── the root ─────────────────────────────────────────────────────────────────
# cmake_code(<out> <text>): <text> as its calls can be found in it, with each comment, quoted argument and bracket argument left
# out. A comment leaves a space and an argument leaves "", which take the line breaks inside them with them; a line comment ends
# before its line break, and every line break outside them stays, so that a command that starts its line in <text> starts its line
# in <out>.
function(cmake_code out text)
    set(code "")
    set(rest "${text}")
    while(NOT rest STREQUAL "")
        if(rest MATCHES "^[^#\"[\\\\]+")
            # Text that holds none of the four characters that start something else.
            set(taken "${CMAKE_MATCH_0}")
            string(APPEND code "${taken}")
        elseif(rest MATCHES "^\\\\.")
            # An escaped character, a letter of the argument that holds it.
            set(taken "${CMAKE_MATCH_0}")
            string(APPEND code "${taken}")
        elseif(rest MATCHES "^#\\[(=*)\\[")
            # A bracket comment, to its close or to the end of the text.
            string(LENGTH "${CMAKE_MATCH_0}" open)
            set(close "]${CMAKE_MATCH_1}]")
            string(SUBSTRING "${rest}" ${open} -1 inner)
            string(FIND "${inner}" "${close}" at)
            if(at EQUAL -1)
                set(taken "${rest}")
            else()
                string(LENGTH "${close}" close_length)
                math(EXPR length "${open} + ${at} + ${close_length}")
                string(SUBSTRING "${rest}" 0 ${length} taken)
            endif()
            string(APPEND code " ")
        elseif(rest MATCHES "^#[^\n]*")
            # A line comment, to the end of its line.
            set(taken "${CMAKE_MATCH_0}")
            string(APPEND code " ")
        elseif(rest MATCHES "^\"")
            # A quoted argument, to the " that no \ escapes, or to the end of the text.
            string(LENGTH "${rest}" rest_length)
            set(length 1)
            while(length LESS rest_length)
                string(SUBSTRING "${rest}" ${length} -1 inner)
                string(REGEX MATCH "^[^\\\\\"]*" plain "${inner}")
                string(LENGTH "${plain}" plain_length)
                math(EXPR length "${length} + ${plain_length}")
                if(NOT length LESS rest_length)
                    break()
                endif()
                string(SUBSTRING "${rest}" ${length} 1 next)
                if(next STREQUAL "\"")
                    math(EXPR length "${length} + 1")
                    break()
                endif()
                # A \ and the character that it escapes.
                math(EXPR length "${length} + 2")
            endwhile()
            if(length GREATER rest_length)
                set(length ${rest_length})
            endif()
            string(SUBSTRING "${rest}" 0 ${length} taken)
            string(APPEND code "\"\"")
        else()
            # A [ that opens a bracket argument where an argument starts, after a space, a tab, a line break or a (, and a letter
            # elsewhere; or a \ at the end of the text.
            string(LENGTH "${code}" code_length)
            set(before "\n")
            if(code_length GREATER 0)
                math(EXPR last "${code_length} - 1")
                string(SUBSTRING "${code}" ${last} 1 before)
            endif()
            set(opening "")
            if(before MATCHES "^[ \t\n(]$")
                string(REGEX MATCH "^\\[(=*)\\[" opening "${rest}")
            endif()
            if(NOT opening STREQUAL "")
                string(LENGTH "${opening}" open)
                string(REGEX REPLACE "^\\[(=*)\\[$" "]\\1]" close "${opening}")
                string(SUBSTRING "${rest}" ${open} -1 inner)
                string(FIND "${inner}" "${close}" at)
                if(at EQUAL -1)
                    set(taken "${rest}")
                else()
                    string(LENGTH "${close}" close_length)
                    math(EXPR length "${open} + ${at} + ${close_length}")
                    string(SUBSTRING "${rest}" 0 ${length} taken)
                endif()
                string(APPEND code "\"\"")
            else()
                string(SUBSTRING "${rest}" 0 1 taken)
                string(APPEND code "${taken}")
            endif()
        endif()
        string(LENGTH "${taken}" length)
        string(SUBSTRING "${rest}" ${length} -1 rest)
    endwhile()
    set(${out} "${code}" PARENT_SCOPE)
endfunction()

# last_call(<name> <out>): where the root's last call of <name> ends, counted in characters of its code, or -1 where it calls none.
# The longest text that ends in a call ends at the last one.
function(last_call name out)
    if("\n${root_code}" MATCHES ".*\n[ \t]*${name}[ \t]*\\(")
        string(LENGTH "${CMAKE_MATCH_0}" end)
        set(${out} ${end} PARENT_SCOPE)
    else()
        set(${out} -1 PARENT_SCOPE)
    endif()
endfunction()

cmake_code(root_code "${root}")
string(TOLOWER "${root_code}" root_code)
last_call(build_tools_add_clang_tidy_tests at_call)
last_call(add_subdirectory at_directory)
if(at_call EQUAL -1)
    string(APPEND failures "\n  the root CMakeLists.txt never calls build_tools_add_clang_tidy_tests(), comments and strings aside: "
                           "the gate registers nothing")
elseif(at_call LESS at_directory)
    string(APPEND failures "\n  the root CMakeLists.txt calls build_tools_add_clang_tidy_tests() above its last add_subdirectory(): "
                           "the units of the directories added after it are not registered")
endif()

# ── .clangd ──────────────────────────────────────────────────────────────────
# Its text with the comments left out: a line whose first character other than a space or a tab is #, and a # after a space or a
# tab to the end of its line. A key, in quotes or not, starts its line after any spaces and tabs, or follows a { or a , of a flow
# mapping; its value on the key's line ends at a , or a } of the mapping.
string(REGEX REPLACE "\n[ \t]*#[^\n]*" "\n" clangd_code "\n${clangd}")
string(REGEX REPLACE "[ \t]#[^\n]*" "" clangd_code "${clangd_code}")
string(REPLACE ";" "<semicolon>" clangd_code "${clangd_code}")
string(REPLACE "[" "<lbracket>" clangd_code "${clangd_code}")
string(REPLACE "]" "<rbracket>" clangd_code "${clangd_code}")
set(clangd_key "(\n|[{,])[ \t]*[\"']?")
set(database_key "${clangd_key}CompilationDatabase[\"']?[ \t]*:")
string(REGEX MATCHALL "${database_key}[^\n,}]*" databases "${clangd_code}")
set(not_directories "")
foreach(database IN LISTS databases)
    string(REGEX REPLACE "^${database_key}" "" value "${database}")
    string(STRIP "${value}" value)
    string(REGEX REPLACE "^\"(.*)\"$" "\\1" value "${value}")
    string(REGEX REPLACE "^'(.*)'$" "\\1" value "${value}")
    if(value STREQUAL "" OR value STREQUAL "None" OR value STREQUAL "Ancestors")
        string(APPEND not_directories " '${value}'")
    endif()
endforeach()
if(databases STREQUAL "")
    string(APPEND failures "\n  .clangd names no CompilationDatabase, from which the editor reads how each unit compiles")
elseif(NOT not_directories STREQUAL "")
    string(APPEND failures "\n  .clangd sets CompilationDatabase to${not_directories}, which names no directory on the key's line: "
                           "the editor reads how each unit compiles from the database of the directory that it names, where None "
                           "reads none and Ancestors searches the source's directories for one")
endif()
if(clangd_code MATCHES "${clangd_key}ClangTidy[\"']?[ \t]*:")
    string(APPEND failures "\n  .clangd has a ClangTidy section: .clang-tidy is the one list of checks, which clangd reads too")
endif()

if(NOT failures STREQUAL "")
    message(FATAL_ERROR "the clang-tidy configuration of ${SOURCE_DIR} is wrong:${failures}")
endif()
message(STATUS ".clang-tidy admits all ${count} headers below ${dirs_text} and the own header's canary, and not the canary "
               "outside them, excludes /_deps/, sets Checks and no WarningsAsErrors; the root calls "
               "build_tools_add_clang_tidy_tests after its last add_subdirectory; .clangd names its database, a directory, and "
               "carries no list of checks")
