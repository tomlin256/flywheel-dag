# check_warning_flags.cmake — the compile units of a project's tree carry its warning flags and no dependency's does, or, in the
# tree of a parent project that takes the project in, neither the parent's own unit nor the project's carries any of them.
#
# Run by a project's ctest over its own tree as
#
#   cmake -DBINARY_DIR=<tree> -DSOURCE_DIR=<checkout> -DCOMPILER_ID=<id> -DWARNINGS_AS_ERRORS=<bool> -DDIRECTORIES=<dir>;...
#         -DMIN_UNITS=<n> -P check_warning_flags.cmake
#
# and over the tree of a parent project that takes it in below the top level as
#
#   cmake -DBINARY_DIR=<tree> -DSOURCE_DIR=<checkout> -DCOMPILER_ID=<id> -DPARENT_UNIT=<file> -DMIN_UNITS=<n>
#         -P check_warning_flags.cmake
#
# PARENT_UNIT, given, makes it the second; WARNINGS_AS_ERRORS and DIRECTORIES are the first's alone, and are refused beside it.
#
# A warning gate that stops applying still passes: a target that is made after the project gives its directories the flags, or in a
# directory that it does not name, builds without them, a dependency's target given them builds with them, and the build says
# nothing of either. The flags are what build_tools_get_warning_flags gives COMPILER_ID, the tree's CMAKE_CXX_COMPILER_ID, in
# modules/build_tools_warnings.cmake of the copy of build-tools that holds this script, so that one table says what they are: with
# WARNINGS_AS_ERRORS, the value of the project's option, as its <as-errors> for a project's tree, and with a true one for a parent's,
# so that the list then holds -Werror. An id that gets no flags is refused, so that a project registers this check only for a
# compiler that gets them, where it holds something.
#
# Whose a unit is. A unit is the project's when its file, by real path, is below SOURCE_DIR, not below BINARY_DIR and not below a
# directory named _deps inside SOURCE_DIR: a tree fetches a dependency into its own _deps, and a tree that takes a dependency's sources
# from another tree finds them in that tree's _deps, below the checkout too. In a project's tree a unit is the project's also when its
# file is below BINARY_DIR and not below a _deps inside it, as are the sources that CMake writes there for the project's targets, a
# precompiled header's, a unity build's or one that the build generates; a dependency's are below the tree's _deps, where FetchContent
# builds one. Any other unit is a dependency's, wherever its file is. A directory is the project's by the first rule alone, so that
# what a build unpacks or installs below the tree, as a package manager does, is not. A file or a directory that is not there, as a
# source that the build has yet to write, is read by the real path of the nearest directory above it that is there.
#
# A project's tree.
#
#   - Each of the project's units carries every flag of the list, and -Werror only where the list has it: a unit with -Werror is
#     refused where WARNINGS_AS_ERRORS is false.
#   - Each of the project's units keeps the flags in effect: it has no -w or --no-warnings, which silence every warning, no
#     --warning-suppression-mappings, which silences those that its file names, and no argument that starts with -Wno- or that sets a
#     warning's level to 0 or none, as -Wformat=0 does, a threshold, -W<name>-than=<n> or -Wstack-usage=<n>, aside, each wherever it
#     stands. GCC gives a more specific option priority over a less specific one whatever their order, as -Wno-unused-parameter over
#     -Wextra, and Clang's groups, as -Wno-everything, undo the flags in ways that no list of exact negations can follow.
#   - No unit of the project takes a directory of the project as a system directory, whose headers' warnings the compiler
#     silences, as a library that marks its include directory SYSTEM for its users does to its own tests: none names one after
#     -isystem, -idirafter, -isystem-after, -cxx-isystem, -c-isystem, -objc-isystem, -objcxx-isystem, -iframework,
#     -iframeworkwithsysroot, -iwithsysroot, -iwithprefix, or Clang's own -internal-isystem and -internal-externc-isystem, joined to
#     the option or as the next argument, and none has --system-header-prefix, in either spelling. The directory of -iwithprefix is
#     the value of the last -iprefix before it followed by its own, as both compilers read it, and its own alone where no -iprefix
#     comes before it, and -iwithprefixbefore, which puts one with the -I directories, takes none; one of -iwithsysroot or
#     -iframeworkwithsysroot that is a full path, and one of any of them that begins with = or $SYSROOT, is read below the sysroot of
#     headers, the last -isysroot or else the last --sysroot, an empty one where there is neither; a relative one is read against the
#     entry's "directory".
#   - Each directory of DIRECTORIES, a path relative to SOURCE_DIR, holds one of the project's units, and there are at least
#     MIN_UNITS of them, so that a wrong SOURCE_DIR, a directory that the tree stops building or a new layout cannot pass by
#     finding none. A unit below BINARY_DIR counts for the directory whose binary directory holds it, as <tree>/tests holds the unity
#     sources of the targets of tests, so that a unity build fits DIRECTORIES.
#   - At least one unit is a dependency's, and none carries -Wpedantic or -Werror=deprecated-declarations: no dependency sets either
#     for itself, so either on one is the project's list reaching it. -Wall, -Wextra and -Werror mark nothing, for a dependency may
#     set them for itself.
#
# A parent's tree. Neither PARENT_UNIT, the full path of a source file of the parent's own, nor a unit of the project carries a flag
# of the list, -Werror included, for a project gives its flags at the top level only, and no other unit carries -Wpedantic or
# -Werror=deprecated-declarations, which mark the list there too: a dependency's own -Wall, -Wextra or -Werror is its own.
# PARENT_UNIT is a unit, compared by real path, so that the tree read is the parent's, and there are at least MIN_UNITS units. A
# unit of the parent's tree below BINARY_DIR is not the project's, by the first rule alone: the tree is the parent's.
#
# The arguments of a unit. A flag is one whole argument of a unit, as the compiler reads them:
#
#   - "command" is split into its arguments as a shell splits a command line, with separate_arguments(UNIX_COMMAND): white space
#     outside quotes, a run of spaces, a tab or a line break, separates them, quotes group, and a backslash escapes the next character.
#     Before it, $$ is read as $: Make and Ninja read a command so, and CMake writes each $ of a command that way.
#   - An argument @<file> is replaced by the arguments of the response file, as GCC and Clang read one: relative to the entry's
#     "directory", split the same way, with its $ as written, and so on in the file, to 8 files deep. CMake writes one for a target's
#     include directories where CMAKE_CXX_USE_RESPONSE_FILE_FOR_INCLUDES is on. One that is not there, or that is nested deeper, is
#     refused, as what the compiler reads in it cannot be read here.
#   - The argument that -Xclang, -Xpreprocessor or -Xarch_<arch> passes on is read in their place, as are the <a> of -Xclang=<a> and
#     each item of -Wp,<a>,<b>: CMake writes -Xclang -include-pch -Xclang <file> for a precompiled header on Clang.
#   - A long spelling that both compilers take for a short one is read as the short one: --warn-<x> and --warn-=<x> as -W<x>,
#     --include-directory-after as -idirafter, --include-prefix as -iprefix, --include-with-prefix and --include-with-prefix-after as
#     -iwithprefix, and --include-with-prefix-before as -iwithprefixbefore, joined by = or followed by the value.
#
# A problem names an argument as the compiler reads it, followed by the text of the command that gives it where that differs.
# -Werror is not -Werror=deprecated-declarations, and a flag inside a quoted argument, as in -DNOTE="built with -Wpedantic", is not
# that flag. The text of a command is never searched. A path or an argument may hold any character, as é, [, ], $ or a \ at its end.
#
# A tree's files name the paths where it was configured, so that a copy of a tree names the units of the tree that it was copied
# from. BINARY_DIR is read only where the tree was configured, the directory that its CMakeCache.txt names in CMAKE_CACHEFILE_DIR,
# the two compared by real path, so that a link in either is no false refusal: a tree configured at another path, as in a container,
# or moved or copied since, is refused unread, and so is one whose CMakeCache.txt is not there or names no such directory. Its
# compile_commands.json must be there, and each entry must have a "file", a full path, as CMake writes every one, and a "command",
# and a "directory", a full path, where a unit names a relative response file or a unit of the project a relative system directory.
# The database is split into its entries where CMake ends one and begins the next, and read an entry at a time where that split
# does not hold.
#
# Every problem is reported in one run, each naming its unit, a unit of the project below SOURCE_DIR by its path below SOURCE_DIR and
# any other by its file, or its entry or its directory, and then the check fails; what it cannot read is reported with what to do,
# and the advice on giving the flags follows only a unit that carries them where it must not, lacks them, undoes them or takes a
# directory of the project as a system one. A parameter that is missing, empty or wrong is refused, each one named, with the usage.
# A pass says what it read.
#
# BINARY_DIR is a parameter so that a tree that a test writes, with a defect made by hand, can be read in a project's tree's place and
# must fail here.

cmake_minimum_required(VERSION 4.0)

string(CONCAT usage "usage: cmake -DBINARY_DIR=<tree> -DSOURCE_DIR=<checkout> -DCOMPILER_ID=<id> -DWARNINGS_AS_ERRORS=<bool> "
                    "-DDIRECTORIES=<dir>;... -DMIN_UNITS=<n> -P check_warning_flags.cmake\n"
                    "   or: cmake -DBINARY_DIR=<tree> -DSOURCE_DIR=<checkout> -DCOMPILER_ID=<id> -DPARENT_UNIT=<file> "
                    "-DMIN_UNITS=<n> -P check_warning_flags.cmake")

# An argument of a command is an item of a CMake list here, so the characters that a list gives meaning to are written as text that
# it does not, and written back where one is shown: CMake reads \; as a ; within an item, and splits no list inside [ ]. An empty
# argument is <empty>, written back as nothing, for list(APPEND) gives an empty list no empty item. A path is held in a variable of
# its own, never in a list.
function(encode text out)
    string(REPLACE "\\" "<backslash>" text "${text}")
    string(REPLACE ";" "<semicolon>" text "${text}")
    string(REPLACE "[" "<lbracket>" text "${text}")
    string(REPLACE "]" "<rbracket>" text "${text}")
    set(${out} "${text}" PARENT_SCOPE)
endfunction()
function(decode text out)
    string(REPLACE "<empty>" "" text "${text}")
    string(REPLACE "<rbracket>" "]" text "${text}")
    string(REPLACE "<lbracket>" "[" text "${text}")
    string(REPLACE "<semicolon>" ";" text "${text}")
    string(REPLACE "<backslash>" "\\" text "${text}")
    set(${out} "${text}" PARENT_SCOPE)
endfunction()

# ── the parameters ───────────────────────────────────────────────────────────
set(parent FALSE)
if(DEFINED PARENT_UNIT)
    set(parent TRUE)
endif()
set(problems "")
if("${BINARY_DIR}" STREQUAL "")
    string(APPEND problems "BINARY_DIR is not set: the tree whose compile_commands.json this check reads\n")
else()
    get_filename_component(binary_dir "${BINARY_DIR}" ABSOLUTE)
    if(NOT IS_DIRECTORY "${binary_dir}")
        string(APPEND problems "BINARY_DIR is '${BINARY_DIR}', which is not a directory\n")
    endif()
endif()
set(source_dir "")
if("${SOURCE_DIR}" STREQUAL "")
    string(APPEND problems "SOURCE_DIR is not set: the project's checkout\n")
else()
    get_filename_component(source_dir "${SOURCE_DIR}" ABSOLUTE)
    if(NOT IS_DIRECTORY "${source_dir}")
        string(APPEND problems "SOURCE_DIR is '${SOURCE_DIR}', which is not a directory\n")
        set(source_dir "")
    endif()
endif()
# The check refuses an empty id itself: the module would refuse it naming its own call, not this parameter.
if("${COMPILER_ID}" STREQUAL "")
    string(APPEND problems "COMPILER_ID is not set: the CMake id of the tree's C++ compiler, its CMAKE_CXX_COMPILER_ID\n")
endif()
if("${MIN_UNITS}" STREQUAL "")
    string(APPEND problems "MIN_UNITS is not set: the fewest units that the scan must read, which has no default\n")
elseif(NOT "${MIN_UNITS}" MATCHES "^[1-9][0-9]*$")
    string(APPEND problems "MIN_UNITS is '${MIN_UNITS}', not a count of at least one\n")
endif()
# The k-th directory of DIRECTORIES is dir_name_<k>, as given, and dir_real_<k>, its real path, of dir_count.
set(dir_count 0)
if(parent)
    if("${PARENT_UNIT}" STREQUAL "")
        string(APPEND problems "PARENT_UNIT is empty: the full path of a source file of the parent's own\n")
    elseif(NOT IS_ABSOLUTE "${PARENT_UNIT}")
        string(APPEND problems "PARENT_UNIT is '${PARENT_UNIT}', which is not a full path\n")
    elseif(NOT EXISTS "${PARENT_UNIT}" OR IS_DIRECTORY "${PARENT_UNIT}")
        string(APPEND problems "PARENT_UNIT is '${PARENT_UNIT}', which is not a file\n")
    endif()
    foreach(name IN ITEMS WARNINGS_AS_ERRORS DIRECTORIES)
        if(DEFINED ${name})
            string(APPEND problems "${name} is given with PARENT_UNIT: it is a parameter of a project's tree, and PARENT_UNIT "
                                   "reads a parent's\n")
        endif()
    endforeach()
else()
    if("${WARNINGS_AS_ERRORS}" STREQUAL "")
        string(APPEND problems "WARNINGS_AS_ERRORS is not set: the value of the project's option that makes every warning an "
                               "error, as the tree has it\n")
    endif()
    if("${DIRECTORIES}" STREQUAL "")
        string(APPEND problems "DIRECTORIES is not set: the directories, relative to SOURCE_DIR, each of which must hold a unit of "
                               "the project\n")
    else()
        # A list whose [ and ] are a path's.
        string(REPLACE "[" "<lbracket>" entries "${DIRECTORIES}")
        string(REPLACE "]" "<rbracket>" entries "${entries}")
        foreach(entry IN LISTS entries)
            string(REPLACE "<lbracket>" "[" entry "${entry}")
            string(REPLACE "<rbracket>" "]" entry "${entry}")
            if("${entry}" STREQUAL "")
                string(APPEND problems "DIRECTORIES '${DIRECTORIES}' has an empty entry\n")
            elseif(IS_ABSOLUTE "${entry}")
                string(APPEND problems "DIRECTORIES names '${entry}', which is not a path relative to SOURCE_DIR\n")
            elseif(NOT source_dir STREQUAL "")
                if(NOT IS_DIRECTORY "${source_dir}/${entry}")
                    string(APPEND problems "DIRECTORIES names '${entry}', which is not a directory of SOURCE_DIR\n")
                else()
                    set(dir_name_${dir_count} "${entry}")
                    file(REAL_PATH "${source_dir}/${entry}" dir_real_${dir_count})
                    set(dir_units_${dir_count} 0)
                    math(EXPR dir_count "${dir_count} + 1")
                endif()
            endif()
        endforeach()
    endif()
endif()
if(NOT problems STREQUAL "")
    message(FATAL_ERROR "${problems}${usage}")
endif()

# ── the flags ────────────────────────────────────────────────────────────────
cmake_path(SET module NORMALIZE "${CMAKE_CURRENT_LIST_DIR}/../modules/build_tools_warnings.cmake")
include("${module}")
if(parent)
    build_tools_get_warning_flags(flags "${COMPILER_ID}" ON)
else()
    build_tools_get_warning_flags(flags "${COMPILER_ID}" "${WARNINGS_AS_ERRORS}")
endif()
if("${flags}" STREQUAL "")
    message(FATAL_ERROR "build_tools_get_warning_flags in ${module} gives the compiler id '${COMPILER_ID}' no flags, so this check "
                        "would hold nothing: register it only for a compiler whose id gets them\n${usage}")
endif()
set(as_errors FALSE)
if("-Werror" IN_LIST flags)
    set(as_errors TRUE)
endif()
# Of the list, the flags that no dependency sets for itself.
set(markers -Wpedantic -Werror=deprecated-declarations)

# ── where the tree was configured ────────────────────────────────────────────
# CMakeCache.txt names the directory where CMake configured the tree in CMAKE_CACHEFILE_DIR, which CMake itself checks against the
# directory that it runs in. The two directories are compared by real path, so that a link in either is no false refusal.
file(REAL_PATH "${binary_dir}" real_binary)
if(parent)
    set(subject "warning flags of ${binary_dir}, a parent's tree")
else()
    set(subject "warning flags of ${binary_dir}")
endif()
set(cache_file "${binary_dir}/CMakeCache.txt")
set(unread "")
if(NOT EXISTS "${cache_file}")
    set(unread "${cache_file} does not exist: configure the tree first, or name the right tree in BINARY_DIR")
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
        if(NOT "${real_configured}" STREQUAL "${real_binary}")
            string(CONCAT unread "${binary_dir} was configured at ${configured}: the tree was configured at another path, as in a "
                                 "container, or moved or copied since: configure it again where it is, or read it at the path "
                                 "where it was configured")
        endif()
    endif()
endif()
if(NOT unread STREQUAL "")
    message(FATAL_ERROR "${subject}: 1 problem, having read no unit:\n  ${unread}\n")
endif()

file(REAL_PATH "${source_dir}" real_source)
if(parent)
    file(REAL_PATH "${PARENT_UNIT}" real_parent_unit)
endif()
# The binary directory of the k-th directory of DIRECTORIES, where CMake builds the targets of its CMakeLists.txt.
set(k 0)
while(k LESS dir_count)
    cmake_path(SET dir_binary_${k} NORMALIZE "${real_binary}/${dir_name_${k}}")
    math(EXPR k "${k} + 1")
endwhile()

# arguments_of(<text> <out>): the arguments of <text> as a shell splits a command line, each encoded, and an empty one, as "" gives,
# held as <empty>, so that it keeps its place after an option that takes it as its value. Each ; [ and ] is encoded before the
# split, in which none of them takes part, and each \ after it: a \ in <text> escapes the character after it, and one that the split
# leaves is a character of an argument, which before the ; between two items would escape it.
function(arguments_of text out)
    string(REPLACE ";" "<semicolon>" text "${text}")
    string(REPLACE "[" "<lbracket>" text "${text}")
    string(REPLACE "]" "<rbracket>" text "${text}")
    separate_arguments(arguments UNIX_COMMAND "${text}")
    string(REPLACE "\\" "<backslash>" arguments "${arguments}")
    set(held "")
    foreach(argument IN LISTS arguments)
        if(argument STREQUAL "")
            set(argument "<empty>")
        endif()
        list(APPEND held "${argument}")
    endforeach()
    set(${out} "${held}" PARENT_SCOPE)
endfunction()

# read_command(<command> <directory> <arguments> <origins> <unread>): sets <arguments> to the arguments of <command>, a unit's
# "command", as the compiler reads them, as the header says, each encoded; <origins> to the text of the command that gives each, an
# argument of it or two, encoded; and <unread> to a line for each response file that cannot be read, or to nothing. <directory> is
# the entry's "directory", against which a relative response file is read.
function(read_command command directory out_arguments out_origins out_unread)
    string(REPLACE "$$" "$" command "${command}")
    arguments_of("${command}" arguments)
    set(origins "${arguments}")
    set(unread "")
    set(depth 0)
    set(expanded TRUE)
    while(expanded)
        set(expanded FALSE)
        set(next "")
        set(next_origins "")
        foreach(argument origin IN ZIP_LISTS arguments origins)
            if(NOT argument MATCHES "^@(.+)$")
                list(APPEND next "${argument}")
                list(APPEND next_origins "${origin}")
                continue()
            endif()
            decode("${CMAKE_MATCH_1}" file)
            decode("${origin}" shown)
            if(NOT IS_ABSOLUTE "${file}")
                if(NOT IS_ABSOLUTE "${directory}")
                    string(APPEND unread "has ${shown}, a response file named by a relative path, and its entry has no "
                                         "\"directory\" that is a full path, as CMake writes for every unit, to read it against: "
                                         "configure the tree again\n")
                    continue()
                endif()
                set(file "${directory}/${file}")
            endif()
            if(NOT EXISTS "${file}" OR IS_DIRECTORY "${file}")
                string(APPEND unread "has ${shown}, whose response file ${file} is not there to read, so that what the compiler "
                                     "reads in it cannot be seen: configure the tree again, or give its arguments in the command\n")
            elseif(depth EQUAL 8)
                string(APPEND unread "has ${shown}, whose response files nest more than 8 deep, which this check does not read: "
                                     "give the arguments in fewer files\n")
            else()
                file(READ "${file}" text)
                arguments_of("${text}" inner)
                foreach(item IN LISTS inner)
                    list(APPEND next "${item}")
                    list(APPEND next_origins "${origin}")
                endforeach()
                set(expanded TRUE)
            endif()
        endforeach()
        set(arguments "${next}")
        set(origins "${next_origins}")
        math(EXPR depth "${depth} + 1")
    endwhile()

    # What the driver passes on, and the long spellings.
    set(read "")
    set(read_origins "")
    set(passing "")
    foreach(argument origin IN ZIP_LISTS arguments origins)
        if(NOT passing STREQUAL "")
            if(NOT passing STREQUAL origin)
                set(origin "${passing} ${origin}")
            endif()
            set(passing "")
        elseif(argument MATCHES "^(-Xclang|-Xpreprocessor|-Xarch_.+)$")
            set(passing "${origin}")
            continue()
        elseif(argument MATCHES "^-Xclang=(.*)$")
            set(argument "${CMAKE_MATCH_1}")
        elseif(argument MATCHES "^-Wp,(.*)$")
            string(REPLACE "," ";" parts "${CMAKE_MATCH_1}")
            foreach(part IN LISTS parts)
                if(NOT part STREQUAL "")
                    list(APPEND read "${part}")
                    list(APPEND read_origins "${origin}")
                endif()
            endforeach()
            continue()
        endif()
        if(argument MATCHES "^--warn-=?(.*)$")
            set(argument "-W${CMAKE_MATCH_1}")
        elseif(argument MATCHES "^--include-directory-after=?(.*)$")
            set(argument "-idirafter${CMAKE_MATCH_1}")
        elseif(argument MATCHES "^--include-with-prefix-before=?(.*)$")
            set(argument "-iwithprefixbefore${CMAKE_MATCH_1}")
        elseif(argument MATCHES "^--include-with-prefix(-after)?=?(.*)$")
            set(argument "-iwithprefix${CMAKE_MATCH_2}")
        elseif(argument MATCHES "^--include-prefix=?(.*)$")
            set(argument "-iprefix${CMAKE_MATCH_1}")
        endif()
        if(NOT argument STREQUAL "")
            list(APPEND read "${argument}")
            list(APPEND read_origins "${origin}")
        endif()
    endforeach()
    set(${out_arguments} "${read}" PARENT_SCOPE)
    set(${out_origins} "${read_origins}" PARENT_SCOPE)
    set(${out_unread} "${unread}" PARENT_SCOPE)
endfunction()

# shown(<out> <read> <origin>): <read>, an argument as the compiler reads it or two, decoded, with an empty one shown as "", followed
# by the text of the command that gives it, <origin>, where that differs.
function(shown out read origin)
    string(REPLACE "<empty>" "\"\"" read "${read}")
    string(REPLACE "<empty>" "\"\"" origin "${origin}")
    decode("${read}" text)
    if(NOT origin STREQUAL read)
        decode("${origin}" origin)
        string(APPEND text " (written ${origin})")
    endif()
    set(${out} "${text}" PARENT_SCOPE)
endfunction()

# held(<out> <arguments> <origins> <flag>...): the flags that <arguments> and <origins>, which read_command gave, hold, each a whole
# argument, as shown() shows them, a text joined by ", ".
function(held out arguments origins)
    set(found "")
    foreach(argument origin IN ZIP_LISTS arguments origins)
        if(argument IN_LIST ARGN)
            shown(text "${argument}" "${origin}")
            encode("${text}" text)
            list(APPEND found "${text}")
        endif()
    endforeach()
    list(JOIN found ", " found)
    decode("${found}" found)
    set(${out} "${found}" PARENT_SCOPE)
endfunction()

# real(<path> <out>): <path>, a full path, by its real path, and, where it is not there, by the real path of the nearest directory
# above it that is there, followed by the rest of <path>, normalized.
function(real path out)
    cmake_path(SET path NORMALIZE "${path}")
    set(rest "")
    while(NOT EXISTS "${path}")
        cmake_path(GET path PARENT_PATH above)
        if(above STREQUAL path)
            break()
        endif()
        cmake_path(GET path FILENAME name)
        string(PREPEND rest "/${name}")
        set(path "${above}")
    endwhile()
    if(EXISTS "${path}")
        file(REAL_PATH "${path}" path)
    endif()
    cmake_path(SET path NORMALIZE "${path}${rest}")
    set(${out} "${path}" PARENT_SCOPE)
endfunction()

# ours(<path> <out> <relative> <tree>): sets <out> to TRUE where <path>, a real path that real() gave, is the project's, and to FALSE
# where it is not: below SOURCE_DIR, not below BINARY_DIR and not below a directory named _deps inside SOURCE_DIR, and, where <tree> is
# true, below BINARY_DIR and not below a _deps inside it. It sets <relative> to the path below SOURCE_DIR of one that is the project's
# by the first rule, and to nothing otherwise.
function(ours path out relative tree)
    set(mine FALSE)
    set(below "")
    cmake_path(IS_PREFIX real_source "${path}" NORMALIZE in_source)
    cmake_path(IS_PREFIX real_binary "${path}" NORMALIZE in_binary)
    if(in_binary)
        file(RELATIVE_PATH inside "${real_binary}" "${path}")
        if(tree AND NOT inside MATCHES "(^|/)_deps(/|$)")
            set(mine TRUE)
        endif()
    elseif(in_source)
        file(RELATIVE_PATH inside "${real_source}" "${path}")
        if(NOT inside MATCHES "(^|/)_deps(/|$)")
            set(mine TRUE)
            set(below "${inside}")
        endif()
    endif()
    set(${out} ${mine} PARENT_SCOPE)
    set(${relative} "${below}" PARENT_SCOPE)
endfunction()

# check_undoing(<name> <arguments> <origins>): appends to the caller's problems a line, naming <name>, where <arguments> and
# <origins>, which read_command gave of a unit of the project, hold -w or --no-warnings, one where they hold
# --warning-suppression-mappings, and one where they hold arguments that start with -Wno- or set a warning's level to 0 or none. It
# sets the caller's misflagged to TRUE where it appends a line.
function(check_undoing name arguments origins)
    set(silencing "")
    set(mappings "")
    set(negations "")
    foreach(argument origin IN ZIP_LISTS arguments origins)
        shown(text "${argument}" "${origin}")
        encode("${text}" text)
        if(argument STREQUAL "-w" OR argument STREQUAL "--no-warnings")
            list(APPEND silencing "${text}")
        elseif(argument MATCHES "^--warning-suppression-mappings")
            list(APPEND mappings "${text}")
        elseif(argument MATCHES "^-Wno-" OR (argument MATCHES "^-W[^=,]+=(0|none)$"
                                              AND NOT argument MATCHES "^-W([^=]+-than|stack-usage)="))
            list(APPEND negations "${text}")
        endif()
    endforeach()
    foreach(kind IN ITEMS silencing mappings negations)
        if(NOT ${kind} STREQUAL "")
            list(JOIN ${kind} ", " text)
            decode("${text}" text)
            if(kind STREQUAL "silencing")
                string(APPEND problems "  ${name}: the project's unit has ${text}, which silences every warning wherever it stands, "
                                       "those that -Werror makes errors too\n")
            elseif(kind STREQUAL "mappings")
                string(APPEND problems "  ${name}: the project's unit has ${text}, which silences the warnings that its file names "
                                       "wherever it stands\n")
            else()
                string(APPEND problems "  ${name}: the project's unit has ${text}, and a -Wno- option, or a warning's level set to 0 "
                                       "or none, can undo the flags wherever it stands\n")
            endif()
            set(misflagged TRUE PARENT_SCOPE)
        endif()
    endforeach()
    set(problems "${problems}" PARENT_SCOPE)
endfunction()

# check_system(<name> <arguments> <origins> <directory>): appends to the caller's problems a line, naming <name> and the argument, for
# each argument of <arguments> and <origins>, which read_command gave of a unit of the project, that takes a directory of the project
# as a system directory, as the header says, a relative one read against <directory>, the entry's "directory", and for each
# --system-header-prefix. An option is followed by its value, joined to it or as the next argument; a longer option comes before a
# shorter one that begins it, so that -isystem-after is not -isystem joined to "-after". It sets the caller's misflagged to TRUE
# where it appends a line.
function(check_system name arguments origins directory)
    # The sysroot of headers: the last -isysroot, or else the last --sysroot.
    set(isysroot "")
    set(sysroot "")
    set(take "")
    foreach(argument IN LISTS arguments)
        if(NOT take STREQUAL "")
            set(${take} "${argument}")
            set(take "")
        elseif(argument STREQUAL "-isysroot")
            set(take isysroot)
        elseif(argument STREQUAL "--sysroot")
            set(take sysroot)
        elseif(argument MATCHES "^-isysroot(.+)$")
            set(isysroot "${CMAKE_MATCH_1}")
        elseif(argument MATCHES "^--sysroot=(.*)$")
            set(sysroot "${CMAKE_MATCH_1}")
        endif()
    endforeach()
    if(NOT isysroot STREQUAL "")
        set(sysroot "${isysroot}")
    endif()
    decode("${sysroot}" sysroot)

    set(options "-isystem-after|-cxx-isystem|-c-isystem|-objcxx-isystem|-objc-isystem|-internal-externc-isystem|-internal-isystem")
    string(APPEND options "|-iframeworkwithsysroot|-iframework|-iwithsysroot|-iwithprefixbefore|-iwithprefix|-iprefix|-idirafter")
    string(APPEND options "|-isystem")
    set(prefix "")
    set(pending "")
    foreach(argument origin IN ZIP_LISTS arguments origins)
        if(NOT pending STREQUAL "")
            set(option "${pending}")
            set(value "${argument}")
            set(written "${pending_origin}")
            if(NOT pending_origin STREQUAL origin)
                string(APPEND written " ${origin}")
            endif()
            shown(shown "${pending} ${argument}" "${written}")
            set(pending "")
        elseif(argument MATCHES "^(${options}|--system-header-prefix)$")
            set(pending "${argument}")
            set(pending_origin "${origin}")
            continue()
        elseif(argument MATCHES "^--system-header-prefix=")
            set(option "--system-header-prefix")
            shown(shown "${argument}" "${origin}")
        elseif(argument MATCHES "^(${options})(.+)$")
            set(option "${CMAKE_MATCH_1}")
            set(value "${CMAKE_MATCH_2}")
            shown(shown "${argument}" "${origin}")
        else()
            continue()
        endif()
        if(option STREQUAL "--system-header-prefix")
            string(APPEND problems "  ${name}: the project's unit has ${shown}, which makes a header that an include names by the "
                                   "prefix a system header, whose warnings the compiler silences\n")
            set(misflagged TRUE PARENT_SCOPE)
            continue()
        endif()
        decode("${value}" value)
        if(option STREQUAL "-iprefix")
            set(prefix "${value}")
            continue()
        elseif(option STREQUAL "-iwithprefixbefore")
            continue()
        elseif(option STREQUAL "-iwithprefix")
            set(value "${prefix}${value}")
        elseif(option MATCHES "withsysroot$" AND IS_ABSOLUTE "${value}")
            set(value "${sysroot}${value}")
        elseif(value MATCHES "^(=|\\$SYSROOT)(.*)$")
            set(value "${sysroot}${CMAKE_MATCH_2}")
        endif()
        if(NOT IS_ABSOLUTE "${value}")
            if(NOT IS_ABSOLUTE "${directory}")
                string(APPEND problems "  ${name}: the project's unit has ${shown}, a relative directory, and its entry has no "
                                       "\"directory\" that is a full path, as CMake writes for every unit, to read it against: "
                                       "configure the tree again\n")
                continue()
            endif()
            cmake_path(ABSOLUTE_PATH value BASE_DIRECTORY "${directory}" NORMALIZE)
        endif()
        real("${value}" value)
        ours("${value}" mine relative FALSE)
        if(mine)
            string(APPEND problems "  ${name}: the project's unit has ${shown}, which takes ${value}, a directory of the project, as "
                                   "a system one, whose headers' warnings the compiler silences\n")
            set(misflagged TRUE PARENT_SCOPE)
        endif()
    endforeach()
    set(problems "${problems}" PARENT_SCOPE)
endfunction()

# ── the units ────────────────────────────────────────────────────────────────
set(db_file "${binary_dir}/compile_commands.json")
set(db_read FALSE)
set(units 0)
set(own 0)
set(theirs 0)
set(parent_found FALSE)
set(misflagged FALSE)
set(tree_misflagged FALSE)
if(NOT EXISTS "${db_file}")
    string(APPEND problems "  ${db_file} does not exist: configure the tree with CMAKE_EXPORT_COMPILE_COMMANDS=ON first, or name "
                           "the right tree in BINARY_DIR\n")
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
        if(no_file)
            string(APPEND problems "  entry ${i}: no \"file\", which CMake writes for every unit: configure the tree again\n")
            continue()
        endif()
        if(NOT IS_ABSOLUTE "${file}")
            string(APPEND problems "  entry ${i}: its \"file\", '${file}', is not a full path, as CMake writes every one: configure "
                                   "the tree again\n")
            continue()
        endif()
        # kind is parent for PARENT_UNIT, own for a unit of the project, and other for any other.
        real("${file}" real_file)
        set(kind other)
        set(name "${file}")
        if(parent AND real_file STREQUAL real_parent_unit)
            set(kind parent)
            set(parent_found TRUE)
        else()
            if(parent)
                ours("${real_file}" mine relative FALSE)
            else()
                ours("${real_file}" mine relative TRUE)
            endif()
            if(mine)
                set(kind own)
                if(NOT relative STREQUAL "")
                    set(name "${relative}")
                endif()
                math(EXPR own "${own} + 1")
            else()
                math(EXPR theirs "${theirs} + 1")
            endif()
        endif()
        if(kind STREQUAL "own" AND NOT parent)
            # A unit below SOURCE_DIR counts for the directory that holds it, and one below BINARY_DIR for the directory whose
            # binary directory holds it.
            set(base dir_binary)
            if(NOT relative STREQUAL "")
                set(base dir_real)
            endif()
            set(k 0)
            while(k LESS dir_count)
                cmake_path(IS_PREFIX ${base}_${k} "${real_file}" NORMALIZE below)
                if(below)
                    math(EXPR dir_units_${k} "${dir_units_${k}} + 1")
                endif()
                math(EXPR k "${k} + 1")
            endwhile()
        endif()

        string(JSON command ERROR_VARIABLE no_command GET "${entry_${i}}" command)
        if(no_command)
            string(APPEND problems "  ${name}: no \"command\", which CMake writes for every unit, and this check reads no other "
                                   "form: configure the tree again\n")
            continue()
        endif()
        string(JSON directory ERROR_VARIABLE no_directory GET "${entry_${i}}" directory)
        if(no_directory)
            set(directory "")
        endif()
        read_command("${command}" "${directory}" arguments origins cannot)
        if(NOT cannot STREQUAL "")
            string(REGEX REPLACE "\n$" "" cannot "${cannot}")
            string(REPLACE "\n" "\n  ${name}: " cannot "${cannot}")
            string(APPEND problems "  ${name}: ${cannot}\n")
        endif()
        if(parent AND NOT kind STREQUAL "other")
            held(found "${arguments}" "${origins}" ${flags})
            if(NOT found STREQUAL "")
                if(kind STREQUAL "parent")
                    string(APPEND problems "  ${name}: the parent's own unit has ${found}, of the project's flags\n")
                else()
                    string(APPEND problems "  ${name}: the project's unit has ${found}, of its flags, below the top level\n")
                endif()
                set(misflagged TRUE)
            endif()
        elseif(kind STREQUAL "other")
            held(found "${arguments}" "${origins}" ${markers})
            if(NOT found STREQUAL "")
                if(parent)
                    string(APPEND problems "  ${name}: a unit of neither the parent nor the project has ${found}, which the "
                                           "project's flags give\n")
                else()
                    string(APPEND problems "  ${name}: a dependency's unit has ${found}, which the project's flags give\n")
                endif()
                set(misflagged TRUE)
            endif()
        else()
            set(was "${misflagged}")
            set(misflagged FALSE)
            set(lacking "")
            foreach(flag IN LISTS flags)
                if(NOT flag IN_LIST arguments)
                    list(APPEND lacking "${flag}")
                endif()
            endforeach()
            if(NOT lacking STREQUAL "")
                list(JOIN lacking ", " text)
                string(APPEND problems "  ${name}: the project's unit has no ${text}\n")
                set(misflagged TRUE)
            endif()
            if(NOT as_errors)
                held(found "${arguments}" "${origins}" -Werror)
                if(NOT found STREQUAL "")
                    string(APPEND problems "  ${name}: the project's unit has ${found}, which the list has not, for "
                                           "WARNINGS_AS_ERRORS is '${WARNINGS_AS_ERRORS}'\n")
                    set(misflagged TRUE)
                endif()
            endif()
            check_undoing("${name}" "${arguments}" "${origins}")
            check_system("${name}" "${arguments}" "${origins}" "${directory}")
            if(misflagged AND relative STREQUAL "")
                set(tree_misflagged TRUE)
            endif()
            if(was)
                set(misflagged TRUE)
            endif()
        endif()
    endforeach()
endif()

if(db_read)
    if(parent)
        if(NOT parent_found)
            string(APPEND problems "  PARENT_UNIT ${PARENT_UNIT}: no unit of ${db_file} is that file: the tree is not the parent's, "
                                   "or does not compile it\n")
        endif()
        if(units LESS MIN_UNITS)
            string(APPEND problems "  read only ${units} units in ${db_file}, want at least ${MIN_UNITS} (MIN_UNITS): configure the "
                                   "whole tree, or name the right tree in BINARY_DIR\n")
        endif()
    else()
        set(k 0)
        while(k LESS dir_count)
            if(dir_units_${k} EQUAL 0)
                string(APPEND problems "  DIRECTORIES ${dir_name_${k}}: no unit of the project below ${dir_real_${k}} or below "
                                       "${dir_binary_${k}}: the tree builds none of its sources, or names them by another path\n")
            endif()
            math(EXPR k "${k} + 1")
        endwhile()
        if(own LESS MIN_UNITS)
            string(APPEND problems "  read only ${own} units of the project in ${db_file}, want at least ${MIN_UNITS} (MIN_UNITS): "
                                   "configure the whole tree, or name the right tree in BINARY_DIR and the right checkout in "
                                   "SOURCE_DIR\n")
        endif()
        if(theirs EQUAL 0)
            string(APPEND problems "  no unit of a dependency among the ${units} units of ${db_file}, so that flags that reach one "
                                   "could not be seen: configure the tree with the dependencies that the project fetches\n")
        endif()
    endif()
endif()

# ── the verdict ──────────────────────────────────────────────────────────────
list(JOIN flags " " flags_text)
list(JOIN markers " or " markers_text)
if(parent)
    set(read "${units} units, ${own} of the project's")
else()
    set(read "${units} units, ${own} of the project's and ${theirs} of the dependencies'")
endif()
if(NOT problems STREQUAL "")
    string(REGEX MATCHALL "\n" breaks "${problems}")
    list(LENGTH breaks count)
    set(noun problems)
    if(count EQUAL 1)
        set(noun problem)
    endif()
    set(advice "")
    if(misflagged AND parent)
        string(CONCAT advice "Neither the parent's own unit nor a unit of the project may carry ${flags_text} in a parent's tree, "
                             "and no other unit ${markers_text}. A project gives its flags at the top level only, where "
                             "PROJECT_IS_TOP_LEVEL is true, so that a parent that takes it in builds with its own: not through the "
                             "cache, nor through a target's INTERFACE_COMPILE_OPTIONS.")
    elseif(misflagged)
        set(no_werror "")
        if(NOT as_errors)
            set(no_werror " and not -Werror")
        endif()
        string(CONCAT advice "Each unit of the project must carry ${flags_text}${no_werror}, with nothing that undoes them and no "
                             "directory of the project taken as a system one, in its command or in a response file that it names, "
                             "and no unit of a dependency may carry ${markers_text}. A project gives the list to the targets of "
                             "its own directories, and to no dependency's, with build_tools_add_target_options(IN <directory>... "
                             "COMPILE <flag>...) at the top level once its last target is made: a target made after the call, or "
                             "in a directory that the call does not name, has none of the flags. An option that silences or "
                             "undoes a warning takes effect wherever it stands, as from CXXFLAGS in the environment, which CMake "
                             "puts in CMAKE_CXX_FLAGS; a target takes a directory as a system one where it, or a library that it "
                             "links, marks the directory SYSTEM.")
        if(tree_misflagged)
            string(APPEND advice " A unit below the tree and outside its _deps, as a precompiled header's, a unity build's or a "
                                 "generated source's, is read as a unit of a target of the project, which gets the flags of the "
                                 "target's directory: build a dependency below the tree's _deps, as FetchContent does, for its "
                                 "units to be read as a dependency's.")
        endif()
    endif()
    message(FATAL_ERROR "${subject}: ${count} ${noun}, having read ${read}:\n${problems}${advice}")
endif()
if(parent)
    message(STATUS "${subject}: neither ${PARENT_UNIT}, one of its ${units} units, nor the ${own} units of the project carries "
                   "${flags_text}, and none of the ${theirs} others carries ${markers_text}")
else()
    set(held_text "")
    set(k 0)
    while(k LESS dir_count)
        if(NOT held_text STREQUAL "")
            string(APPEND held_text ", ")
        endif()
        string(APPEND held_text "${dir_units_${k}} below ${dir_name_${k}}")
        math(EXPR k "${k} + 1")
    endwhile()
    set(no_werror "")
    if(NOT as_errors)
        set(no_werror " and not -Werror")
    endif()
    message(STATUS "${subject}: the ${own} units of the project carry ${flags_text}${no_werror} (${held_text}), with nothing that "
                   "undoes them and no directory of the project taken as a system one, and none of the ${theirs} units of the "
                   "dependencies carries ${markers_text}")
endif()
