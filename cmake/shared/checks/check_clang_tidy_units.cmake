# check_clang_tidy_units.cmake — the units that the clang-tidy gate registered are the units of the tree's compile database, both
# ways.
#
# Run by the gate's clang_tidy_units test, which build_tools_add_clang_tidy_tests registers, as
#
#   cmake -DSOURCE_DIR=<root> -DBUILD_DIR=<tree> "-DREGISTERED=<unit>;..." "-DEXTENSIONS=<extension>;..." ["-DEXCLUDE=<dir>;..."]
#         -P check_clang_tidy_units.cmake
#
# The gate registers a test for each unit among the sources of the targets that exist at its call. clang-tidy takes a unit's flags
# from the tree's compile_commands.json, and analyses a file that the database does not list with flags guessed from its
# neighbours' entries, not the flags of the build. The database lists each source that a target compiles where the target's
# EXPORT_COMPILE_COMMANDS is on and the target is no unity build: CMAKE_EXPORT_COMPILE_COMMANDS sets the property on a target when
# the target is made, so a target made before the variable is set has no entries, and a tree whose every target was made before
# it is given no database; a unity build's entries are the batches that it compiles, in the tree, in place of their sources. A
# gate that checks fewer files than the tree builds passes all the same, so this holds the two to each other. It reads
# BUILD_DIR/compile_commands.json and takes the units among the files of its entries by the gate's own rule,
# _build_tools_clang_tidy_select of modules/build_tools_clang_tidy.cmake in the copy of build-tools that holds this script, with
# SOURCE_DIR as the root, BUILD_DIR as the build tree, EXTENSIONS as the extensions of the units and the directories of EXCLUDE
# left out. Those units and REGISTERED must be the same, each path normalised, so that one with a dot segment or a doubled
# separator is the file that it names, and each difference fails, naming its units:
#
#   - a unit of the database that is not registered: a source of a target made, or given to a target by target_sources, after
#     build_tools_add_clang_tidy_tests in the root CMakeLists.txt, or a source inside a generator expression, which the walk of the
#     targets cannot read, so that a unit that is built is not checked;
#   - a registered unit that the database does not list: a source of a target whose EXPORT_COMPILE_COMMANDS is off, as it is on a
#     target made before CMAKE_EXPORT_COMPILE_COMMANDS is set, a source of a unity build, or a source that no target compiles, as
#     an item of the INTERFACE_SOURCES of a target that no target links is, whose flags clang-tidy would guess;
#   - a registered file that the database lists and that is no unit by the rule: one outside SOURCE_DIR, below BUILD_DIR, a _deps
#     or a directory of EXCLUDE, or one whose extension is not one of EXTENSIONS.
#
# A file in a unit's place by the rule that the tree compiles as C++, and whose extension is not one of EXTENSIONS, fails too, each
# named: one whose entry compiles it so by an explicit language option, whatever the entry's form and the compiler. An entry's words
# are the items of its "arguments", where it has them, as clang-tidy reads an entry, and else its "command", split into words as the
# host's shell splits it; an entry with neither has none. GCC's and Clang's option is the last -x or --language naming c++, as -x
# c++, -xc++, --language=c++ and --language c++ each give it. MSVC's and clang-cl's, each spelt with / or -, is the last of /TP and
# /TC being /TP, or a /Tp that names the entry's own file, joined to it or apart, a relative one read from the entry's "directory";
# a /Tc that names the file, with no /Tp, makes it C. CMake writes -x c++ only where a source's LANGUAGE is set, and /TP or -TP in
# the command of each source that MSVC or clang-cl compiles as C++, so for a file of another extension where its LANGUAGE is CXX.
# The gate takes C++ sources by their extension, so no test checks such a file, and it wants one of EXTENSIONS. The walk of the
# targets stops the configure at such a source where it can read its LANGUAGE, and this check holds the rest: a source of
# Objective-C's extensions, whose LANGUAGE reads CXX where CMake derives it as well as where the project sets it, and a source that
# the walk cannot see.
#
# What it reads must be a database as CMake writes one. Anything else is refused before any unit is compared, naming the database
# and, for an entry, its index, counted from 0: a file that is not there; text that is not JSON, with the parser's reason; a top
# level that is not an array; and, every one in one run, an entry with no "file", one whose "file" is not a string or is empty, and
# one whose "file" is not an absolute path. The rule's own refusals stop it too: a database with no unit, two units whose tests
# would have one name and a unit whose test would be one of the gate's own, each naming the files, and a directory of EXCLUDE that
# is not below SOURCE_DIR.
#
# The gate passes each path absolute and each list whole in one argument: SOURCE_DIR is the project's root and BUILD_DIR its tree;
# REGISTERED holds the units that the gate registered, each once, and may be empty, so that a gate that registered nothing fails
# here, naming every unit; EXTENSIONS holds the extensions of the units, each without its dot, as CMake matches them, with case:
# the tree's CMAKE_CXX_SOURCE_FILE_EXTENSIONS less Objective-C's; EXCLUDE holds the directories that the call leaves out, and is
# given only where it leaves one out. Each of REGISTERED and EXCLUDE splits at every ;, and a path may hold any other character, a
# [ or a ] among them. Refused before the module or the database is read, each named, every one in one run, with the usage: a
# missing SOURCE_DIR, BUILD_DIR or REGISTERED; a missing or empty EXTENSIONS; a SOURCE_DIR or BUILD_DIR that is empty or is not
# an absolute path; an item of REGISTERED that is empty, that is not an absolute path, or that names a file that an item before it
# names, with the index of each, counted from 0; and an empty EXCLUDE. A copy of build-tools that holds this script and no module
# of the gate is refused, naming the module. A pass says how many units it compared. It needs no clang-tidy and no build.
#
# BUILD_DIR is a parameter so that a tree that a test writes, with a defect made by hand, can be read in a project's tree's place
# and must fail here.

cmake_minimum_required(VERSION 4.0)

string(CONCAT usage "usage: cmake -DSOURCE_DIR=<root> -DBUILD_DIR=<tree> \"-DREGISTERED=<unit>;...\" "
                    "\"-DEXTENSIONS=<extension>;...\" [\"-DEXCLUDE=<dir>;...\"] -P check_clang_tidy_units.cmake")

# encode(<out> <text> [ITEMS]) and decode(<out> <text>): the characters that a CMake list gives meaning to, written as words and
# back, so that a path can be an item of a list. CMake reads \; as a ; within an item, and a ; splits a list only where the text
# before it holds as many [ as ]. With ITEMS, each ; is left as it is, so that <text>, a list as the gate writes one, splits at
# every ; into its items, each encoded. Every path in a list here is encoded, and is decoded where a message shows it.
function(encode out text)
    string(REPLACE "\\" "<backslash>" text "${text}")
    string(REPLACE "[" "<lbracket>" text "${text}")
    string(REPLACE "]" "<rbracket>" text "${text}")
    if(NOT "${ARGN}" STREQUAL "ITEMS")
        string(REPLACE ";" "<semicolon>" text "${text}")
    endif()
    set(${out} "${text}" PARENT_SCOPE)
endfunction()
function(decode out text)
    string(REPLACE "<rbracket>" "]" text "${text}")
    string(REPLACE "<lbracket>" "[" text "${text}")
    string(REPLACE "<semicolon>" ";" text "${text}")
    string(REPLACE "<backslash>" "\\" text "${text}")
    set(${out} "${text}" PARENT_SCOPE)
endfunction()

# entry_words(<out> <json> <index>): sets <out> to the words of the compile command of entry <index> of <json>, a compile database,
# each encoded: the items of its "arguments", where that is an array, as clang-tidy reads an entry, each item that is a string a
# word as it is; else its "command", where that is a string, split into words as the host's shell splits it, so that the option
# inside a quoted word, or in a path that CMake quotes, is no option; else none. Before the split each \\, which the shell reads as
# one \ of a word, is written as a word, so that no word ends with a \, which would join it to the next in the list of words, and so
# are each [ and ], which would join the words after it; the split writes each ; of a word as \;.
function(entry_words out json index)
    set(words "")
    string(JSON type ERROR_VARIABLE problem TYPE "${json}" ${index} arguments)
    if(problem STREQUAL "NOTFOUND" AND type STREQUAL "ARRAY")
        string(JSON count LENGTH "${json}" ${index} arguments)
        if(count GREATER 0)
            math(EXPR last "${count} - 1")
            foreach(item RANGE ${last})
                string(JSON type TYPE "${json}" ${index} arguments ${item})
                if(type STREQUAL "STRING")
                    string(JSON word GET "${json}" ${index} arguments ${item})
                    encode(word "${word}")
                    list(APPEND words "${word}")
                endif()
            endforeach()
        endif()
    else()
        string(JSON type ERROR_VARIABLE problem TYPE "${json}" ${index} command)
        if(problem STREQUAL "NOTFOUND" AND type STREQUAL "STRING")
            string(JSON command GET "${json}" ${index} command)
            string(REPLACE "\\\\" "<backslash>" command "${command}")
            string(REPLACE "[" "<lbracket>" command "${command}")
            string(REPLACE "]" "<rbracket>" command "${command}")
            separate_arguments(split NATIVE_COMMAND "${command}")
            foreach(word IN LISTS split)
                encode(word "${word}")
                list(APPEND words "${word}")
            endforeach()
        endif()
    endif()
    set(${out} "${words}" PARENT_SCOPE)
endfunction()

# compiles_as_cxx(<out> <words> <file> <directory>): sets <out> to TRUE where <words>, the words of an entry's compile command,
# compile <file>, the entry's absolute file, as C++ by an explicit language option, and to FALSE where they do not; <words>, <file>
# and <directory>, the entry's "directory", are encoded. GCC's and Clang's option is the last -x or --language, which names the
# language of each file: -x c++, -xc++, --language=c++ and --language c++ name C++. MSVC's and clang-cl's, each spelt with / or -,
# are the last of /TP and /TC, which name C++ and C for each file, and /Tp and /Tc with a file, joined or apart, which name them for
# that file, a relative one read from <directory>, whatever /TP and /TC say: a /Tp that names <file> makes it C++, and a /Tc that
# names it, with no /Tp, makes it C.
function(compiles_as_cxx out words file directory)
    cmake_path(NORMAL_PATH file)
    set(language "")
    set(each "")
    set(named "")
    set(takes "")
    foreach(word IN LISTS words)
        set(kind "")
        if(takes STREQUAL "x")
            set(language "${word}")
        elseif(takes MATCHES "^[pc]$")
            set(kind "${takes}")
            set(path "${word}")
        elseif(word STREQUAL "-x" OR word STREQUAL "--language")
            set(takes "x")
            continue()
        elseif(word MATCHES "^(-x|--language=)(.*)$")
            set(language "${CMAKE_MATCH_2}")
        elseif(word MATCHES "^[-/]T([PC])$")
            set(each "${CMAKE_MATCH_1}")
        elseif(word MATCHES "^[-/]T([pc])$")
            set(takes "${CMAKE_MATCH_1}")
            continue()
        elseif(word MATCHES "^[-/]T([pc])(.+)$")
            set(kind "${CMAKE_MATCH_1}")
            set(path "${CMAKE_MATCH_2}")
        endif()
        set(takes "")
        if(NOT kind STREQUAL "")
            if(NOT IS_ABSOLUTE "${path}" AND NOT "${directory}" STREQUAL "")
                set(path "${directory}/${path}")
            endif()
            cmake_path(NORMAL_PATH path)
            if(path STREQUAL file AND NOT named STREQUAL "p")
                set(named "${kind}")
            endif()
        endif()
    endforeach()
    if(named STREQUAL "p" OR (named STREQUAL "" AND (each STREQUAL "P" OR language STREQUAL "c++")))
        set(${out} TRUE PARENT_SCOPE)
    else()
        set(${out} FALSE PARENT_SCOPE)
    endif()
endfunction()

set(problems "")
foreach(var IN ITEMS SOURCE_DIR BUILD_DIR)
    if("${${var}}" STREQUAL "")
        string(APPEND problems "${var} is not set or is empty\n")
    elseif(NOT IS_ABSOLUTE "${${var}}")
        string(APPEND problems "${var} is '${${var}}', which is not an absolute path, as the gate passes it\n")
    endif()
endforeach()

# Each item of REGISTERED as the file that it names, normalised, so that one with a dot segment or a doubled separator is that
# file, each once, and beside each the index of the item that names it first.
set(registered "")
set(first_items "")
if(NOT DEFINED REGISTERED)
    string(APPEND problems "REGISTERED is not set\n")
else()
    encode(items "${REGISTERED}" ITEMS)
    set(index 0)
    foreach(item IN LISTS items)
        if("${item}" STREQUAL "")
            string(APPEND problems "REGISTERED item ${index} is empty, where the gate passes the absolute path of a unit\n")
        elseif(NOT IS_ABSOLUTE "${item}")
            decode(shown "${item}")
            string(APPEND problems "REGISTERED item ${index}, '${shown}', is not an absolute path, as the gate passes each unit\n")
        else()
            cmake_path(NORMAL_PATH item OUTPUT_VARIABLE unit)
            list(FIND registered "${unit}" at)
            if(at EQUAL -1)
                list(APPEND registered "${unit}")
                list(APPEND first_items ${index})
            else()
                list(GET first_items ${at} first)
                decode(shown "${unit}")
                string(APPEND problems "REGISTERED items ${first} and ${index} both name ${shown}, which the gate registers once\n")
            endif()
        endif()
        math(EXPR index "${index} + 1")
    endforeach()
endif()
if("${EXTENSIONS}" STREQUAL "")
    string(APPEND problems "EXTENSIONS is not set or is empty: name the extensions of the units, as the gate passes them\n")
endif()
if(DEFINED EXCLUDE AND "${EXCLUDE}" STREQUAL "")
    string(APPEND problems "EXCLUDE is empty: name the directories that the gate leaves out, or leave EXCLUDE out\n")
endif()
if(NOT problems STREQUAL "")
    message(FATAL_ERROR "${problems}${usage}")
endif()

# The rule of what a unit is: the module of the copy that holds this script.
cmake_path(SET module NORMALIZE "${CMAKE_CURRENT_LIST_DIR}/../modules/build_tools_clang_tidy.cmake")
if(NOT EXISTS "${module}")
    message(FATAL_ERROR "${module} does not exist: the copy of build-tools that holds this script has no module of the clang-tidy "
                        "gate, whose rule says which files are units. Write the copy with tools/vendor.cmake of build-tools.")
endif()
include("${module}")

# ── the database ─────────────────────────────────────────────────────────────
set(database "${BUILD_DIR}/compile_commands.json")
if(NOT EXISTS "${database}")
    message(FATAL_ERROR "${database} does not exist: the tree was configured without a compile database, which clang-tidy reads. "
                        "Set CMAKE_EXPORT_COMPILE_COMMANDS ON before the first target of the root CMakeLists.txt: the variable "
                        "sets each target's EXPORT_COMPILE_COMMANDS when the target is made, and a tree none of whose targets has "
                        "it on is given no database. Configure with a Makefiles generator or Ninja.")
endif()
file(READ "${database}" json)
string(JSON type ERROR_VARIABLE problem TYPE "${json}")
if(NOT problem STREQUAL "NOTFOUND")
    message(FATAL_ERROR "${database} is not a compile database: ${problem}")
endif()
if(NOT type STREQUAL "ARRAY")
    message(FATAL_ERROR "${database} is not a compile database: its top level is ${type}, and a database is an array of entries")
endif()

# The file of each entry, as the entry gives it, encoded. CMake writes each as an absolute path. And in as_cxx, each file whose
# extension is not one of EXTENSIONS and whose entry compiles it as C++ by an explicit language option.
string(JSON count LENGTH "${json}")
set(files "")
set(as_cxx "")
set(unread "")
if(count GREATER 0)
    math(EXPR last "${count} - 1")
    foreach(i RANGE ${last})
        string(JSON file_type ERROR_VARIABLE problem TYPE "${json}" ${i} file)
        if(NOT problem STREQUAL "NOTFOUND")
            string(APPEND unread "\n  entry ${i} has no file (${problem})")
            continue()
        endif()
        string(JSON file GET "${json}" ${i} file)
        if(NOT file_type STREQUAL "STRING")
            string(APPEND unread "\n  entry ${i} has no file: its \"file\" is ${file_type}, where CMake writes a path")
        elseif("${file}" STREQUAL "")
            string(APPEND unread "\n  entry ${i} has no file: its \"file\" is empty")
        elseif(NOT IS_ABSOLUTE "${file}")
            string(APPEND unread "\n  entry ${i} names '${file}', which is not an absolute path, as CMake writes each file")
        else()
            encode(file "${file}")
            list(APPEND files "${file}")
            _build_tools_clang_tidy_extension(extension "${file}")
            if(NOT extension IN_LIST EXTENSIONS)
                entry_words(words "${json}" ${i})
                string(JSON directory ERROR_VARIABLE directory_problem GET "${json}" ${i} directory)
                if(NOT directory_problem STREQUAL "NOTFOUND")
                    set(directory "")
                endif()
                encode(directory "${directory}")
                compiles_as_cxx(cxx "${words}" "${file}" "${directory}")
                if(cxx)
                    list(APPEND as_cxx "${file}")
                endif()
            endif()
        endif()
    endforeach()
endif()
if(NOT unread STREQUAL "")
    message(FATAL_ERROR "${database} is not a compile database as CMake writes one:${unread}")
endif()

# ── the units ────────────────────────────────────────────────────────────────
# The encoding adds no separator or dot and takes none away, and the names and extensions that the rule looks for hold none of the
# four characters that it writes as words: so the rule places and takes each encoded path as it would the path itself. It is
# not one to one: a path that holds one of the four, a ; say, and a path that holds the text of its word there, <semicolon>, are
# written alike, so two such paths are one file here.
encode(root "${SOURCE_DIR}")
encode(tree "${BUILD_DIR}")
encode(exclude "${EXCLUDE}" ITEMS)
_build_tools_clang_tidy_select(compiled problem "${root}" "${tree}" "${files}" "${exclude}" "${EXTENSIONS}" "")
if(NOT "${problem}" STREQUAL "")
    decode(problem "${problem}")
    message(FATAL_ERROR "the clang-tidy gate cannot list the units of ${database}: ${problem}")
endif()

# The files of as_cxx in a unit's place, by the rule's own test of a place: each once, sorted.
_build_tools_clang_tidy_trimmed(base "${root}")
_build_tools_clang_tidy_trimmed(build_base "${tree}")
_build_tools_clang_tidy_exclude(excluded problem "${root}" "${exclude}")
set(compiled_as_cxx "")
foreach(file IN LISTS as_cxx)
    cmake_path(NORMAL_PATH file)
    _build_tools_clang_tidy_placed(placed "${file}" "${base}" "${build_base}" "${excluded}")
    if(placed AND NOT file IN_LIST compiled_as_cxx)
        list(APPEND compiled_as_cxx "${file}")
    endif()
endforeach()
list(SORT compiled_as_cxx)

# Each file of the database as the file that it names, as the rule reads the units.
set(listed "")
foreach(file IN LISTS files)
    cmake_path(NORMAL_PATH file)
    list(APPEND listed "${file}")
endforeach()

list(SORT registered)
set(unchecked "")
foreach(unit IN LISTS compiled)
    if(NOT unit IN_LIST registered)
        list(APPEND unchecked "${unit}")
    endif()
endforeach()
set(unbuilt "")
set(left_out "")
foreach(unit IN LISTS registered)
    if(unit IN_LIST compiled)
        continue()
    endif()
    if(unit IN_LIST listed)
        list(APPEND left_out "${unit}")
    else()
        list(APPEND unbuilt "${unit}")
    endif()
endforeach()

set(failures "")
if(NOT unchecked STREQUAL "")
    list(JOIN unchecked "\n    " shown)
    decode(shown "${shown}")
    string(APPEND failures "\n  the compile database lists units that were not registered, so they are built and not checked (a "
                           "source of a target made, or given to a target by target_sources, after build_tools_add_clang_tidy_tests "
                           "in the root CMakeLists.txt, or a source inside a generator expression?):\n    ${shown}")
endif()
if(NOT compiled_as_cxx STREQUAL "")
    list(JOIN compiled_as_cxx "\n    " shown)
    decode(shown "${shown}")
    list(JOIN EXTENSIONS ", ." kinds)
    string(APPEND failures "\n  the compile database compiles files as C++ by an explicit language option, as CMake does where a "
                           "source's LANGUAGE is CXX, and their extensions are none of .${kinds}, so no test checks them: the gate "
                           "takes C++ sources by their extension, so each of them wants one of those:\n    ${shown}")
endif()
if(NOT unbuilt STREQUAL "")
    list(JOIN unbuilt "\n    " shown)
    decode(shown "${shown}")
    string(APPEND failures "\n  units were registered that the compile database does not list, so clang-tidy would guess their "
                           "flags (a source of a target whose EXPORT_COMPILE_COMMANDS is off, as it is on a target made before "
                           "CMAKE_EXPORT_COMPILE_COMMANDS is set: set the variable ON before the first target of the root "
                           "CMakeLists.txt; a source of a unity build, whose database lists the batches that it compiles in place "
                           "of their sources: configure the tree with CMAKE_UNITY_BUILD off; or a source that no target "
                           "compiles, as an item of the INTERFACE_SOURCES of a target that no target links is?):\n    ${shown}")
endif()
if(NOT left_out STREQUAL "")
    list(JOIN left_out "\n    " shown)
    decode(shown "${shown}")
    string(APPEND failures "\n  files were registered that the compile database lists and that are no units of the gate: outside "
                           "${SOURCE_DIR}, below ${BUILD_DIR}, a _deps or a directory of EXCLUDE, or with an extension that is not "
                           "one of EXTENSIONS:\n    ${shown}")
endif()
if(NOT failures STREQUAL "")
    message(FATAL_ERROR "the clang-tidy units are not the units of ${database}:${failures}")
endif()
list(LENGTH compiled units)
if(units EQUAL 1)
    message(STATUS "the one unit the gate checks is exactly the one that the tree compiles")
else()
    message(STATUS "the ${units} units the gate checks are exactly the ${units} that the tree compiles")
endif()
