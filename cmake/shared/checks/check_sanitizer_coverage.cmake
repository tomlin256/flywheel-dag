# check_sanitizer_coverage.cmake — every compile unit of a sanitizer tree, and every link line where asked, carries the options of
# the tree's mode, and none switches a sanitizer off.
#
# Run by a project's ctest as
#
#   cmake -DBUILD_DIR=<dir> -DMODE=<asan|tsan> -DMIN_UNITS=<n> [-DMIN_EXECUTABLES=<n>] [-DUNITS_FROM=<dir>;...]
#         -P check_sanitizer_coverage.cmake
#
# A canary shows that the sanitizer is live in the one program that it is, and says nothing of the rest of the tree. A target that
# is made after the project gives its targets the options, a fetched dependency's among them, is built without them, and its tests
# pass, uninstrumented, in a tree named for the sanitizer. For ThreadSanitizer an uninstrumented library in instrumented programs is
# the worst case: the synchronisation in it is invisible, so a clean run proves nothing about it.
#
# MODE is asan or tsan. Its options are what build_tools_get_sanitizer_flags gives it, in modules/build_tools_sanitizers.cmake of
# the copy of build-tools that holds this script, so that one table says what a mode means; a module that gives the mode no compile
# option or no link option is refused, since a tree that carries nothing would pass.
#
# A tree's files name the paths where it was configured, so that a copy of a tree lists the target directories of the tree that it
# was copied from. BUILD_DIR is read only where the tree was configured, the directory that its CMakeCache.txt names in
# CMAKE_CACHEFILE_DIR, the two compared by real path, so that a link in either is no false refusal: a tree configured at another
# path, as in a container, or moved or copied since, is refused with neither side read, and so is one whose CMakeCache.txt is not
# there or names no such directory. It reads two sides of BUILD_DIR, each of which sees what the other cannot:
#
#   - The compile side: compile_commands.json, whose units are those of every target, a static library's and a fetched
#     dependency's included. Each entry must have a "file" and a "command", and the command must carry every compile option of the
#     mode and no argument that starts with -fno-sanitize=, wherever it stands: one after the mode's options switches a sanitizer
#     off while they are still on the command line. Each option must stay in effect, too: GCC and Clang take the last of an option
#     and its negation, so for an option of the mode -fno-<flag> or -fno-<flag>=<value>, an argument -f<flag> or -f<flag>=<anything>
#     after the option's last occurrence undoes it and is refused, as -fsanitize-recover=all after -fno-sanitize-recover=undefined
#     is, and one before it is not. The negations are derived from the mode's options, with no list of them here. An entry with no
#     "file" is named by its index, counted from 0. A link line cannot see a unit: a static library has none, and a program that
#     links one carries the link options whether or not its units were compiled with the compile options.
#   - The link side, read only when MIN_EXECUTABLES is given: the link.txt that the Makefiles generator writes for each target that
#     CMakeFiles/TargetDirectories.txt lists, so that a directory left behind by a target that is gone is not read. A directory
#     that it lists is the tree's own wherever it is, inside BUILD_DIR or not, as a fetched dependency's below a
#     FETCHCONTENT_BASE_DIR outside it, since the tree is where it was configured; one that is not there, as edit_cache's, which
#     CMake lists and does not make, is passed over. Each line of a link.txt is a command of its own, as cmake -E
#     cmake_link_script runs it. A link.txt is a link line, of a program or a shared library, when one of its commands has a -o
#     argument, and each such command must carry every link option of the mode and no -fno-sanitize=, and is named by its line
#     and by its path below BUILD_DIR, or its whole path outside it; its other commands are passed over, and so is a link.txt with
#     none, as a static library's ar and ranlib. The Ninja generator writes no link.txt, so a Ninja tree is read without
#     MIN_EXECUTABLES, on its compile side alone.
#
# A command is split into its arguments as CMake splits one, with separate_arguments(UNIX_COMMAND), which is how cmake -E
# cmake_link_script splits each line of a link.txt too: white space outside quotes, a run of spaces, a tab or a line break,
# separates them, quotes group, and a backslash escapes the next character. An option is one whole argument: -fsanitize=address is
# not -fsanitize=address,undefined, and an option inside a quoted argument, as in -DNOTE="built with -fsanitize=thread", is not that
# option. The text of a command is never searched. A path or an argument may hold any character, as é, [, ] or a \ at its end.
#
# Both sides read files whose layout is CMake's and no contract, so each has a floor, which the project gives and which has no
# default: fewer units than MIN_UNITS, or fewer link lines than MIN_EXECUTABLES, are refused, so that an empty or partial tree, a
# wrong BUILD_DIR or a changed layout fails instead of passing on what it did not read. UNITS_FROM names directories, each an
# absolute path, as the sources of the dependencies that a project fetches: each must exist and hold a unit of the database, so that
# the scan is seen to reach them.
#
# Every problem is reported in one run, each naming its unit, its link.txt or its directory, and then the check fails; a tree that
# is not where it was configured, or whose cache does not say where that was, is refused alone. What it cannot read, a
# CMakeCache.txt that is not there or names no CMAKE_CACHEFILE_DIR, a tree configured at another path, a database that is not
# there or not in CMake's layout, a list of targets that is not there, or fewer units or link lines than a floor, is reported with
# what to do; the advice on giving the options follows only a unit or a link line that lacks them, has -fno-sanitize= or undoes
# one. A pass says how many units and link lines it read, or that it did not read the link side. A parameter that is missing or
# wrong is refused, each one named, with the usage.
#
# BUILD_DIR is a parameter so that a tree that a test writes, with a defect made by hand, can be read in a sanitizer tree's place
# and must fail here.

cmake_minimum_required(VERSION 4.0)

string(CONCAT usage "usage: cmake -DBUILD_DIR=<dir> -DMODE=<asan|tsan> -DMIN_UNITS=<n> [-DMIN_EXECUTABLES=<n>] "
                    "[-DUNITS_FROM=<dir>;...] -P check_sanitizer_coverage.cmake")

# A line of a file or an argument of a command is an item of a CMake list here, so the characters that a list gives meaning to are
# written as text that it does not, and written back in a message: CMake reads \; as a ; within an item, and splits no list inside
# [ ]. A path is held in a variable of its own, never in a list.
function(encode text out)
    string(REPLACE "\\" "<backslash>" text "${text}")
    string(REPLACE ";" "<semicolon>" text "${text}")
    string(REPLACE "[" "<lbracket>" text "${text}")
    string(REPLACE "]" "<rbracket>" text "${text}")
    set(${out} "${text}" PARENT_SCOPE)
endfunction()
function(decode text out)
    string(REPLACE "<rbracket>" "]" text "${text}")
    string(REPLACE "<lbracket>" "[" text "${text}")
    string(REPLACE "<semicolon>" ";" text "${text}")
    string(REPLACE "<backslash>" "\\" text "${text}")
    set(${out} "${text}" PARENT_SCOPE)
endfunction()

# lines(<text> <out>): the lines of <text>, each encoded, as a list, in which a line that is empty is an empty item.
function(lines text out)
    encode("${text}" text)
    string(REPLACE "\n" ";" text "${text}")
    set(${out} "${text}" PARENT_SCOPE)
endfunction()

# ── the parameters ───────────────────────────────────────────────────────────
set(problems "")
if("${BUILD_DIR}" STREQUAL "")
    string(APPEND problems "BUILD_DIR is not set\n")
else()
    get_filename_component(build_dir "${BUILD_DIR}" ABSOLUTE)
    if(NOT IS_DIRECTORY "${build_dir}")
        string(APPEND problems "BUILD_DIR is '${BUILD_DIR}', which is not a directory\n")
    endif()
endif()
if(NOT DEFINED MODE)
    string(APPEND problems "MODE is not set\n")
elseif(NOT "${MODE}" MATCHES "^(asan|tsan)$")
    string(APPEND problems "MODE is '${MODE}', and the mode of a sanitizer tree is asan or tsan\n")
endif()
if(NOT DEFINED MIN_UNITS)
    string(APPEND problems "MIN_UNITS is not set: the fewest compile units that the tree may have, which has no default\n")
elseif(NOT "${MIN_UNITS}" MATCHES "^[1-9][0-9]*$")
    string(APPEND problems "MIN_UNITS is '${MIN_UNITS}', not a count of at least one\n")
endif()
if(DEFINED MIN_EXECUTABLES AND NOT "${MIN_EXECUTABLES}" MATCHES "^[1-9][0-9]*$")
    string(APPEND problems "MIN_EXECUTABLES is '${MIN_EXECUTABLES}', not a count of at least one: give one, or leave it out and "
                           "the link side is not read\n")
endif()
# UNITS_FROM is a list, whose [ and ] are a path's: the k-th directory is from_dir_<k>, of from_count.
set(from_count 0)
if(DEFINED UNITS_FROM)
    if("${UNITS_FROM}" STREQUAL "")
        string(APPEND problems "UNITS_FROM is empty: name a directory, or leave it out\n")
    else()
        string(REPLACE "[" "<lbracket>" entries "${UNITS_FROM}")
        string(REPLACE "]" "<rbracket>" entries "${entries}")
        foreach(entry IN LISTS entries)
            string(REPLACE "<lbracket>" "[" entry "${entry}")
            string(REPLACE "<rbracket>" "]" entry "${entry}")
            if("${entry}" STREQUAL "")
                string(APPEND problems "UNITS_FROM '${UNITS_FROM}' has an empty entry\n")
            elseif(NOT IS_ABSOLUTE "${entry}")
                string(APPEND problems "UNITS_FROM names '${entry}', which is not an absolute path\n")
            else()
                get_filename_component(from_dir_${from_count} "${entry}" ABSOLUTE)
                set(from_units_${from_count} 0)
                math(EXPR from_count "${from_count} + 1")
            endif()
        endforeach()
    endif()
endif()
if(NOT problems STREQUAL "")
    message(FATAL_ERROR "${problems}${usage}")
endif()

# ── the options of the mode ──────────────────────────────────────────────────
cmake_path(SET module NORMALIZE "${CMAKE_CURRENT_LIST_DIR}/../modules/build_tools_sanitizers.cmake")
include("${module}")
build_tools_get_sanitizer_flags(want_compile want_link "${MODE}" OPTION_NAME MODE)
if("${want_compile}" STREQUAL "" OR "${want_link}" STREQUAL "")
    message(FATAL_ERROR "build_tools_get_sanitizer_flags in ${module} gives the mode '${MODE}' no compile option or no link "
                        "option, so a tree would pass that carries nothing: that is not build-tools' module")
endif()

# ── where the tree was configured ────────────────────────────────────────────
# CMakeCache.txt names the directory where CMake configured the tree in CMAKE_CACHEFILE_DIR, which CMake itself checks against the
# directory that it runs in. A tree's files name paths there, so that a tree configured anywhere else is refused here, with neither
# side read: a copy of a tree lists the target directories of the tree that it was copied from, whose link.txt would be read in
# its place. The two directories are compared by real path, so that a link in either is no false refusal.
file(REAL_PATH "${build_dir}" real_build)
set(cache_file "${build_dir}/CMakeCache.txt")
set(unread "")
if(NOT EXISTS "${cache_file}")
    set(unread "${cache_file} does not exist: configure the tree first, or name the right tree in BUILD_DIR")
else()
    file(READ "${cache_file}" cache)
    if(NOT cache MATCHES "(^|\n)CMAKE_CACHEFILE_DIR:INTERNAL=([^\r\n]+)")
        string(CONCAT unread "${cache_file} names no CMAKE_CACHEFILE_DIR, the directory where the tree was configured, which "
                             "CMake writes in every cache: configure the tree again")
    else()
        set(configured "${CMAKE_MATCH_2}")
        set(real_configured "")
        if(IS_DIRECTORY "${configured}")
            file(REAL_PATH "${configured}" real_configured)
        endif()
        if(NOT "${real_configured}" STREQUAL "${real_build}")
            string(CONCAT unread "${build_dir} was configured at ${configured}: the tree was configured at another path, as in a "
                                 "container, or moved or copied since: configure it again where it is, or read it at the path "
                                 "where it was configured")
        endif()
    endif()
endif()
if(NOT unread STREQUAL "")
    message(FATAL_ERROR "sanitizer coverage of ${build_dir}, mode '${MODE}': 1 problem, having read neither side:\n  ${unread}\n")
endif()

# arguments_of(<command> <out>): the arguments of <command> as CMake splits a command line, each encoded. Each ; [ and ] is encoded
# before the split, in which none of them takes part, and each \ after it: a \ in <command> escapes the character after it, and
# one that the split leaves is a character of an argument, which before the ; between two items would escape it.
function(arguments_of command out)
    string(REPLACE ";" "<semicolon>" command "${command}")
    string(REPLACE "[" "<lbracket>" command "${command}")
    string(REPLACE "]" "<rbracket>" command "${command}")
    separate_arguments(arguments UNIX_COMMAND "${command}")
    string(REPLACE "\\" "<backslash>" arguments "${arguments}")
    set(${out} "${arguments}" PARENT_SCOPE)
endfunction()

# shown(<arguments> <out>): <arguments>, a list that arguments_of gave, as text for a report, joined with commas.
function(shown arguments out)
    list(JOIN arguments ", " text)
    decode("${text}" text)
    set(${out} "${text}" PARENT_SCOPE)
endfunction()

# check_arguments(<name> <arguments> <option>...): appends to the caller's problems a line, naming <name>, for the options that
# <arguments>, a list that arguments_of gave, does not hold; one for the arguments in it that start with -fno-sanitize=; and one for
# each option that an argument after it undoes. It sets the caller's uninstrumented to TRUE where it appends a line.
function(check_arguments name arguments)
    set(lacking "")
    foreach(option IN LISTS ARGN)
        if(NOT option IN_LIST arguments)
            list(APPEND lacking "${option}")
        endif()
    endforeach()
    set(off "")
    foreach(argument IN LISTS arguments)
        if(argument MATCHES "^-fno-sanitize=")
            list(APPEND off "${argument}")
        endif()
    endforeach()
    if(NOT lacking STREQUAL "")
        list(JOIN lacking ", " text)
        string(APPEND problems "  ${name}: no ${text}\n")
        set(uninstrumented TRUE PARENT_SCOPE)
    endif()
    if(NOT off STREQUAL "")
        shown("${off}" text)
        string(APPEND problems "  ${name}: has ${text}\n")
        set(uninstrumented TRUE PARENT_SCOPE)
    endif()
    # GCC and Clang take the last of an option and its negation: an option -fno-<flag> or -fno-<flag>=<value> is undone by an
    # argument -f<flag> or -f<flag>=<anything> after its last occurrence, and not by one before it.
    foreach(option IN LISTS ARGN)
        if(NOT option MATCHES "^-fno-([^=]+)")
            continue()
        endif()
        set(flag "-f${CMAKE_MATCH_1}")
        set(seen FALSE)
        set(undoing "")
        foreach(argument IN LISTS arguments)
            string(FIND "${argument}" "${flag}=" at)
            if(argument STREQUAL option)
                set(seen TRUE)
                set(undoing "")
            elseif(seen AND (argument STREQUAL flag OR at EQUAL 0))
                list(APPEND undoing "${argument}")
            endif()
        endforeach()
        if(NOT undoing STREQUAL "")
            shown("${undoing}" text)
            string(APPEND problems "  ${name}: has ${text} after ${option}, undoing it\n")
            set(uninstrumented TRUE PARENT_SCOPE)
        endif()
    endforeach()
    set(problems "${problems}" PARENT_SCOPE)
endfunction()

# ── the compile side ─────────────────────────────────────────────────────────
set(db_file "${build_dir}/compile_commands.json")
set(db_read FALSE)
set(units 0)
set(uninstrumented FALSE)
if(NOT EXISTS "${db_file}")
    string(APPEND problems "  ${db_file} does not exist: configure the tree with CMAKE_EXPORT_COMPILE_COMMANDS=ON first, or name "
                           "the right tree in BUILD_DIR\n")
else()
    file(READ "${db_file}" db)
    string(JSON type ERROR_VARIABLE error TYPE "${db}")
    if(NOT type STREQUAL "ARRAY")
        string(APPEND problems "  ${db_file} is not a JSON array, as a compile database is: configure the tree again, so that "
                               "CMake writes it anew\n")
    else()
        set(db_read TRUE)
        string(JSON units LENGTH "${db}")
    endif()
endif()
if(units GREATER 0)
    # The i-th entry is entry_<i>. string(JSON GET) parses the whole database for each entry that it gives, so that reading every
    # entry with it takes a time that grows with the square of their number. The text inside the array's brackets is split instead
    # where CMake ends one entry and begins the next, "}," at the end of a line and "{" at the start of the next, and each piece is
    # parsed alone. The split is taken only when it gives as many pieces as the array has entries and each parses as an object; any
    # other database is read an entry at a time. A piece that held two entries would parse as the first alone, so a count that
    # matches only because an entry was split in two is caught by the half that does not parse.
    string(STRIP "${db}" text)
    string(LENGTH "${text}" length)
    math(EXPR length "${length} - 2")
    string(SUBSTRING "${text}" 1 ${length} text)
    string(STRIP "${text}" text)
    encode("${text}" text)
    string(REPLACE "},\n{" "};{" pieces "${text}")
    list(LENGTH pieces count)
    set(split FALSE)
    if(count EQUAL units)
        set(split TRUE)
        set(i 0)
        foreach(piece IN LISTS pieces)
            decode("${piece}" entry_${i})
            string(JSON type ERROR_VARIABLE error TYPE "${entry_${i}}")
            if(NOT type STREQUAL "OBJECT")
                set(split FALSE)
                break()
            endif()
            math(EXPR i "${i} + 1")
        endforeach()
    endif()
    math(EXPR last "${units} - 1")
    if(NOT split)
        foreach(i RANGE ${last})
            string(JSON entry_${i} GET "${db}" ${i})
        endforeach()
    endif()
    foreach(i RANGE ${last})
        string(JSON file ERROR_VARIABLE no_file GET "${entry_${i}}" file)
        string(JSON command ERROR_VARIABLE no_command GET "${entry_${i}}" command)
        if(no_file)
            string(APPEND problems "  compile: entry ${i}: no \"file\", which CMake writes for every unit: configure the tree "
                                   "again\n")
            continue()
        endif()
        set(k 0)
        while(k LESS from_count)
            cmake_path(IS_PREFIX from_dir_${k} "${file}" NORMALIZE below)
            if(below)
                math(EXPR from_units_${k} "${from_units_${k}} + 1")
            endif()
            math(EXPR k "${k} + 1")
        endwhile()
        if(no_command)
            string(APPEND problems "  compile: ${file}: no \"command\", which CMake writes for every unit, and this check reads "
                                   "no other form: configure the tree again\n")
            continue()
        endif()
        arguments_of("${command}" arguments)
        check_arguments("compile: ${file}" "${arguments}" ${want_compile})
    endforeach()
endif()
if(db_read AND units LESS MIN_UNITS)
    string(APPEND problems "  scanned only ${units} compile units in ${db_file}, want at least ${MIN_UNITS} (MIN_UNITS): configure "
                           "the whole tree, or name the right tree in BUILD_DIR\n")
endif()
set(k 0)
while(k LESS from_count)
    if(NOT EXISTS "${from_dir_${k}}")
        string(APPEND problems "  UNITS_FROM ${from_dir_${k}}: it does not exist: correct the path, or configure the tree first "
                               "where it fetches the sources there\n")
    elseif(db_read AND from_units_${k} EQUAL 0)
        string(APPEND problems "  UNITS_FROM ${from_dir_${k}}: it holds no unit of ${db_file}: the tree compiles none of its "
                               "sources, or names them by another path\n")
    endif()
    math(EXPR k "${k} + 1")
endwhile()

# ── the link side ────────────────────────────────────────────────────────────
set(link_lines 0)
if(DEFINED MIN_EXECUTABLES)
    set(dirs_file "${build_dir}/CMakeFiles/TargetDirectories.txt")
    if(NOT EXISTS "${dirs_file}")
        string(APPEND problems "  ${dirs_file} does not exist: configure the tree first, or name the right tree in BUILD_DIR\n")
    else()
        # Read whole and split at its line breaks: file(STRINGS) would end a line at a byte that is not ASCII, as in José.
        file(READ "${dirs_file}" listed)
        lines("${listed}" listed)
        # The tree is where it was configured, so a directory that it lists is its own wherever it is, as a fetched dependency's
        # outside BUILD_DIR. CMake lists directories that it does not make, as edit_cache's, so that one that is not there has no
        # link.txt and is passed over. A link.txt is named by its path below BUILD_DIR, by real path, or its whole path outside it.
        foreach(target_line IN LISTS listed)
            if(target_line STREQUAL "")
                continue()
            endif()
            decode("${target_line}" dir)
            if(NOT EXISTS "${dir}/link.txt")
                continue()
            endif()
            file(READ "${dir}/link.txt" script)
            lines("${script}" commands)
            file(REAL_PATH "${dir}" real_dir)
            cmake_path(IS_PREFIX real_build "${real_dir}" NORMALIZE below)
            if(below)
                file(RELATIVE_PATH link_file "${real_build}" "${real_dir}/link.txt")
            else()
                set(link_file "${dir}/link.txt")
            endif()
            set(links FALSE)
            set(number 0)
            foreach(command_line IN LISTS commands)
                math(EXPR number "${number} + 1")
                decode("${command_line}" command)
                arguments_of("${command}" arguments)
                if(NOT "-o" IN_LIST arguments)
                    continue()
                endif()
                set(links TRUE)
                check_arguments("link: ${link_file}:${number}" "${arguments}" ${want_link})
            endforeach()
            if(links)
                math(EXPR link_lines "${link_lines} + 1")
            endif()
        endforeach()
        if(link_lines LESS MIN_EXECUTABLES)
            string(APPEND problems "  scanned only ${link_lines} link lines, in the link.txt of the targets that ${dirs_file} "
                                   "lists, want at least ${MIN_EXECUTABLES} (MIN_EXECUTABLES): configure the whole tree with the "
                                   "Makefiles generator, or name the right tree in BUILD_DIR; a tree of a generator that writes no "
                                   "link.txt, as Ninja, is read without MIN_EXECUTABLES\n")
        endif()
    endif()
endif()

# ── the verdict ──────────────────────────────────────────────────────────────
list(JOIN want_compile " " compile_text)
list(JOIN want_link " " link_text)
if(DEFINED MIN_EXECUTABLES)
    set(sides "${units} compile units and ${link_lines} link lines")
else()
    set(sides "${units} compile units; the link side was not read, for MIN_EXECUTABLES is not given")
endif()
if(NOT problems STREQUAL "")
    string(REGEX MATCHALL "\n" breaks "${problems}")
    list(LENGTH breaks count)
    set(noun problems)
    if(count EQUAL 1)
        set(noun problem)
    endif()
    set(advice "")
    if(uninstrumented)
        string(CONCAT advice "Each unit must carry ${compile_text} and each link line ${link_text}; none may have -fno-sanitize=, "
                             "which switches a sanitizer off, nor an argument after one of the options that undoes it. A project "
                             "gives the options to every target of its tree, the dependencies that it fetches included, with "
                             "build_tools_add_target_options once its last target is made.")
    endif()
    message(FATAL_ERROR "sanitizer coverage of ${build_dir}, mode '${MODE}': ${count} ${noun}, having read ${sides}:\n"
                        "${problems}${advice}")
endif()
set(status "sanitizer coverage of ${build_dir}, mode '${MODE}': ${units} compile units carry ${compile_text}")
if(DEFINED MIN_EXECUTABLES)
    string(APPEND status ", ${link_lines} link lines carry ${link_text},")
endif()
string(APPEND status " and none has -fno-sanitize= or an argument that undoes one of them")
set(k 0)
while(k LESS from_count)
    string(APPEND status "; ${from_units_${k}} of the units are below ${from_dir_${k}}")
    math(EXPR k "${k} + 1")
endwhile()
if(NOT DEFINED MIN_EXECUTABLES)
    string(APPEND status "; the link side was not read, for MIN_EXECUTABLES is not given")
endif()
message(STATUS "${status}")
