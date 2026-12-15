# build_tools_clang_tidy.cmake — the clang-tidy gate: a test that runs clang-tidy on each of a project's units, and the tests that
# show that the gate bites.
#
# A project offers the gate as one option whose value is a clang-tidy, empty by default. With a tool, its ctest runs the tool on each
# C++ source of its own, a test for each, beside six tests of the gate itself; empty, the gate registers nothing. Nothing is built for
# it: clang-tidy takes each unit's flags from the tree's compile database, compile_commands.json, so a project that turns the gate on
# sets CMAKE_EXPORT_COMPILE_COMMANDS and enables testing, and its tree's generator is one that writes the entries of one
# configuration, a Makefiles generator or Ninja. Xcode and Visual Studio write no database, and Ninja Multi-Config writes the entries
# of each configuration.
#
# A unit is a source that a target of the tree compiles, a source of an executable or of a static, shared, module or object library,
# or an item of the INTERFACE_SOURCES of such a target or of an interface library, which the targets that link it compile, whose
# extension is one of the tree's CMAKE_CXX_SOURCE_FILE_EXTENSIONS less Objective-C's m, mm and M, matched with case as CMake matches
# it, and whose HEADER_FILE_ONLY is not set: below the project's root and outside the build tree, outside every directory called
# _deps on the way from the root, which is where a dependency's sources sit wherever its build tree is, and outside each directory
# that the call leaves out. A source named relative is the file in its target's source directory where that path is GENERATED or
# exists, else the one in its binary directory; but one in a unit's place in the source directory gives way to the binary
# directory's where that path is GENERATED. So a source generated into the tree is no unit, and one that a custom command generates
# into the source directory is. In a unit's place, that is the file that CMake compiles, but where a custom command of another
# directory generates a file into the binary directory beside one of its name in the source directory: CMake compiles the source
# directory's, and clang_tidy_units names it. A header is no unit: clang-tidy reaches it through the units that include it, and the
# header filter of .clang-tidy says which headers are the project's. The gate takes C++ sources by their extension, so a source in
# a unit's place that CMake compiles as C++ by its LANGUAGE, and whose extension is not a unit's, is refused, naming the file. The
# configure stops at one where the walk of the targets reads that LANGUAGE; a source of Objective-C's extensions, whose LANGUAGE
# reads CXX too where CMake derives it, and a source that the walk cannot read, fail clang_tidy_units, where the compile database's
# entry compiles them as C++ by an explicit language option: the -x c++ that CMake writes for GCC and Clang only where a source's
# LANGUAGE is set, or the /TP or -TP that it writes for MSVC and clang-cl in the command of each source that it compiles as C++. A
# unit's test is clang_tidy_<path>, the unit's path below the root without its last extension and with / as _: src/net/auth.cpp is
# clang_tidy_src_net_auth, so that two directories may hold files of one name. Two units of one name, and a unit named as one of the
# six tests below, as any name that begins with clang_tidy_canary_, or with clang_tidy_gate_, which the gate keeps for the fixed
# tests that its later releases add, or as a test that the call reserves for the project's own, stop the configure and name the
# files, where CMake would stop at the second test of a name and name no file.
#
# Each unit's test runs
#
#   <tool> -p <tree> --quiet --config-file=<root>/.clang-tidy --warnings-as-errors=* --extra-arg=-Wno-error=deprecated-declarations
#          [--extra-arg-before=-isysroot --extra-arg-before=<sdk>] [<arg>...] <unit>
#
# The arguments after --quiet are a unit's arguments. Every run that reads a source names the root's .clang-tidy, so that a .clang-tidy
# below the root cannot change a unit's checks, and the file whose checks clang_tidy_checks lists is the one that the units and the
# canaries read. --warnings-as-errors makes each finding an error, so that a unit is red or green; .clang-tidy leaves it out, since an
# editor that reads the file would show each hint as an error. A project that compiles with -Werror=deprecated-declarations would meet
# that error inside a header of the system or of a dependency, where a clang-tidy newer than the system's standard library reads a
# deprecation that the build's compiler does not report: -Wno-error=deprecated-declarations makes it a warning, which
# --warnings-as-errors makes an error again in the project's own files, and which the header filter drops in everyone else's. On an
# Apple target whose CMAKE_OSX_SYSROOT is empty, the compiler finds the SDK itself, so the compile commands carry no -isysroot of
# CMake's, and a clang-tidy that is not Apple's takes an SDK of its own, or none: the run is given the SDK that xcrun --show-sdk-path
# names, and a host where it names none stops the configure. clang-tidy puts each --extra-arg-before before the compile command's own
# arguments and each --extra-arg after them, and of two -isysroot the last wins: so an -isysroot that the command carries, from
# CMAKE_CXX_FLAGS say, wins over the SDK, and the caller's arguments, which come last, win over both.
#
# The six tests of the gate:
#
#   clang_tidy_units     cmake -P <copy>/checks/check_clang_tidy_units.cmake with -DSOURCE_DIR=<root>, -DBUILD_DIR=<tree>,
#                        -DREGISTERED=<unit>;..., -DEXTENSIONS=<extension>;..., the extensions of the units, and, where the call
#                        leaves directories out, -DEXCLUDE=<dir>;..., each path absolute: the registered units are the units of the
#                        tree's compile database, both ways. A target made after the call, and a source inside a generator
#                        expression, which the walk of the targets cannot read, are built and not checked, and this test names them,
#                        as it names a file in a unit's place that the database compiles as C++ by an explicit language option and
#                        whose extension is no unit's.
#   clang_tidy_version   <tool> --version prints LLVM version <MAJOR>., so that the hosts that run the gate cannot drift apart unseen.
#   clang_tidy_checks    <tool> --config-file=<root>/.clang-tidy --list-checks lists bugprone-use-after-move,
#                        cppcoreguidelines-pro-type-member-init and performance-unnecessary-value-param, which it prints in that
#                        order, and none of bugprone-easily-swappable-parameters, bugprone-narrowing-conversions, readability-* and
#                        modernize-*. The first and the last that it must list are the canaries' defects.
#   clang_tidy_canary_source, clang_tidy_canary_own_header and clang_tidy_canary_dependency_header
#                        one command, <tool> <a unit's arguments> <canary>/canary.cpp -- -std=c++23 [-isysroot <sysroot>] -I<own>
#                        -I<outside> -I<dependency>, where <canary> is <tree>/clang_tidy_canary, and <sysroot> is the
#                        CMAKE_OSX_SYSROOT of an Apple target that sets one, since the canaries read no compile database. Each
#                        configure copies the copy's checks/clang_tidy_canary/ there, each file where it differs, and leaves no
#                        other file there: canary.cpp to <canary>/, canary_own.hpp to <own>, <canary>/include/<OWN_HEADER_DIR>/,
#                        canary_outside.hpp to <outside>, <canary>/outside/, and canary_dep.hpp to <dependency>,
#                        <canary>/_deps/canary-src/tests/; the unit includes each header by its name alone. The unit's
#                        bugprone-use-after-move must be reported, and so must its own header's performance-unnecessary-value-param,
#                        at the path of the project's own headers. The same defect must not be reported in the outside header,
#                        whose directory no filter of a project's own names: a filter that admits it admits the tree through a
#                        directory above it, so a tree below a directory that the filter names fails clang_tidy_canary_own_header.
#                        Nor in the dependency's header: its path is inside a /tests/ directory, which a filter that admits a
#                        project's tests admits, so only the exclusion of /_deps/ keeps it out. Each finding must be an error, which
#                        is --warnings-as-errors biting, and an error that is no finding, [clang-diagnostic-error], fails each
#                        canary. The canaries are in no target and no compile database, so no unit's test meets them.
#
# <copy> is the copy of build-tools that the configure included first, the directory that build_tools_copy.cmake records in
# BUILD_TOOLS_COPY_DIR, and not the directory of this file: a second copy whose module is this one byte for byte defines its functions
# again, and from then on their own directory would be the second copy's, whose checks and canaries the guard never compared. So this
# file reads CMAKE_CURRENT_LIST_DIR in its first command only, and test_one_copy holds every module to that.
#
# A path may hold a [ or a ], which CMake's lists cannot hold as they are: each list of paths here holds them encoded, as the words of
# build-tools' other checks, and each path is decoded where a command, a message or the disk reads it. A root with a ;, and a
# directory of EXCLUDE with one, are refused, since clang_tidy_units is given each list whole and splits it at every ;.
#
# Including this file runs build_tools_copy.cmake, which stops the configure where this copy of build-tools has no VERSION, or where
# another copy was included first and its build_tools_clang_tidy.cmake is not, byte for byte, this one; then it defines the functions
# below and does nothing else. build-tools' test_clang_tidy_module (its tests/check_clang_tidy_module.cmake) holds the functions that
# read no target, and the refusals that a script or a stub project with no compiler reaches; test_clang_tidy_wiring (its
# tests/check_clang_tidy_wiring.cmake) holds the walk of the targets, what a configure with a tool registers, and the canaries.
#
# build_tools_get_clang_tidy(<out> REQUESTED <value> GENERATOR <name> OPTION_NAME <name>)
#
#   Sets <out>, in the caller's scope, to the tool that the gate runs, for <value>, the value of the project's option, and the tree's
#   generator: an empty <value> gives an empty <out>, whatever the generator, and any other gives the absolute path of the program that
#   find_program finds for it, a command on PATH or a path. Only the empty value is off, since a gate that was asked for is never
#   silently absent: each other value that if() reads as false, OFF, NO, FALSE and the -NOTFOUND of a failed find_program among them,
#   stops the configure with a FATAL_ERROR, whatever a filesystem that ignores case finds for it. So does each value that if() reads
#   as true, ON, YES, TRUE, Y and a number that is not 0 among them, since the option names a clang-tidy and is no switch, and true
#   and yes are programs of every host; so does a value that names no program this host can run, and a tool asked for under a
#   generator whose name neither ends in Makefiles nor is Ninja. Each of those refusals names <name>=<value> and the ways out. A
#   project calls it at the top level, before the first dependency that it fetches, so that a refusal needs no network. Pass <value>
#   and the generator quoted, so that an empty one is still a value; a call without one of the three keywords and its value, or with
#   an argument that it does not know, is refused.
#
# build_tools_add_clang_tidy_tests(TOOL <path> MAJOR <n> OWN_HEADER_DIR <dir> [ARGS <arg>...] [EXCLUDE <dir>...]
#                                  [RESERVE <name>...] [ARGS_OUT <var>])
#
#   Registers each unit's test and the six above, for the tool that build_tools_get_clang_tidy gave, and copies the canaries below the
#   tree. An empty TOOL, quoted, registers and copies nothing. The units are the sources of the targets that exist when it is called,
#   so a project calls it in its top-level CMakeLists.txt after its last add_subdirectory; a call in any other directory is refused,
#   whatever the tool, and so is one in the top-level file of a project that a parent adds, which guards its call with
#   if(PROJECT_IS_TOP_LEVEL). With a tool, the call needs testing enabled before it at the top level, by enable_testing() or by
#   include(CTest) with BUILD_TESTING on, since ctest sees no test of a directory whose testing is off, and CXX enabled.
#
#     MAJOR           the LLVM major of the tool, a whole number, which clang_tidy_version holds the tool to.
#     OWN_HEADER_DIR  the directory below include/ that holds the project's headers, as a relative path without \ or ;, which would
#                     split the own header's regular expression: the own header's canary goes there.
#     ARGS            the caller's arguments of every run that reads a source, after the gate's: the project's list of extra
#                     arguments, unquoted, so that an empty list is no argument.
#     EXCLUDE         directories whose units are left out, such as fixtures whose defects are deliberate: each relative to the
#                     root, or absolute, and each a directory below the root that exists.
#     RESERVE         the names of the clang_tidy_ tests that the project registers itself, such as one that runs the tool with
#                     ARGS_OUT, each beginning with clang_tidy_ and none of them the gate's, one of the six tests above or a name
#                     that begins with clang_tidy_canary_ or clang_tidy_gate_: no unit's test may take one of them.
#     ARGS_OUT        a variable that gets a unit's arguments, as a list, for a test of the project's own that runs the tool as a
#                     unit's test does; it gets an empty list where TOOL is empty. An argument that a list cannot hold, one whose [
#                     and ] are not as many or that ends with \, as --config-file=<root>/.clang-tidy is in a root with a [ and no ],
#                     is refused, naming it.
#
#   Each refusal names the call's form. MAJOR, OWN_HEADER_DIR, EXCLUDE and RESERVE are checked whatever the tool, so that a call that
#   cannot work stops the configure that has the gate off. In a project's root CMakeLists.txt, after its project(), with its copy of
#   build-tools in cmake/shared:
#
#     set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
#     enable_testing()
#     set(MY_CLANG_TIDY "" CACHE STRING "clang-tidy for the clang_tidy_ tests; empty leaves them out")
#     set(MY_CLANG_TIDY_ARGS "" CACHE STRING "Extra arguments for every clang-tidy run, a list")
#     set(my_clang_tidy "")
#     if(PROJECT_IS_TOP_LEVEL)
#         include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/shared/modules/build_tools_clang_tidy.cmake)
#         build_tools_get_clang_tidy(my_clang_tidy REQUESTED "${MY_CLANG_TIDY}" GENERATOR "${CMAKE_GENERATOR}"
#                                    OPTION_NAME MY_CLANG_TIDY)
#     endif()
#     set(MY_LLVM_MAJOR 23)
#     add_subdirectory(src)
#     add_subdirectory(tests)
#     if(PROJECT_IS_TOP_LEVEL)
#         build_tools_add_clang_tidy_tests(TOOL "${my_clang_tidy}" MAJOR ${MY_LLVM_MAJOR} OWN_HEADER_DIR my
#                                          ARGS ${MY_CLANG_TIDY_ARGS} EXCLUDE tests/canaries)
#     endif()

include("${CMAKE_CURRENT_LIST_DIR}/build_tools_copy.cmake")

# _build_tools_clang_tidy_fixed_tests(<out>)
#
# Sets <out> to the names of the six tests that the gate registers beside the units' own, which no unit's test may take.
function(_build_tools_clang_tidy_fixed_tests out)
    set(${out} clang_tidy_units clang_tidy_version clang_tidy_checks clang_tidy_canary_source clang_tidy_canary_own_header
               clang_tidy_canary_dependency_header PARENT_SCOPE)
endfunction()

# _build_tools_clang_tidy_owned(<out> <name>)
#
# Sets <out> to why the test name <name> is the gate's, or to empty where it is not: one of the six tests that the gate registers,
# or a name that begins with clang_tidy_canary_, which the gate keeps for its canaries, or with clang_tidy_gate_, which it keeps for
# the fixed tests that its later releases add. No unit's test and no name of RESERVE may be the gate's.
function(_build_tools_clang_tidy_owned out name)
    _build_tools_clang_tidy_fixed_tests(fixed)
    set(why "")
    if(name IN_LIST fixed)
        set(why "which the gate registers for itself")
    elseif(name MATCHES "^clang_tidy_canary_")
        set(why "and the gate keeps the names that begin with clang_tidy_canary_ for its canaries")
    elseif(name MATCHES "^clang_tidy_gate_")
        set(why "and the gate keeps the names that begin with clang_tidy_gate_ for the fixed tests that its later releases add")
    endif()
    set(${out} "${why}" PARENT_SCOPE)
endfunction()

# _build_tools_clang_tidy_encode(<out> <text> [ITEMS]) and _build_tools_clang_tidy_decode(<out> <text>)
#
# Encode sets <out> to <text> with each character that a CMake list gives a meaning to written as a word, as build-tools' other
# checks write it: \ as <backslash>, [ as <lbracket>, ] as <rbracket> and ; as <semicolon>. CMake reads \; as a ; within an item, and
# splits a list at a ; only where the text before it holds as many [ as ], so a path with a [ or a ] is an item of a list only
# encoded. <text> is one value; with ITEMS it is a list as a property holds one, its items joined by ;, and each ; is left as it is,
# so that the result splits at every ; into its items, each encoded. Decode writes the words back, and is applied to an item, or to a
# message, never to a list that is to be split.
function(_build_tools_clang_tidy_encode out text)
    string(REPLACE "\\" "<backslash>" text "${text}")
    string(REPLACE "[" "<lbracket>" text "${text}")
    string(REPLACE "]" "<rbracket>" text "${text}")
    if("${ARGN}" STREQUAL "")
        string(REPLACE ";" "<semicolon>" text "${text}")
    endif()
    set(${out} "${text}" PARENT_SCOPE)
endfunction()
function(_build_tools_clang_tidy_decode out text)
    string(REPLACE "<rbracket>" "]" text "${text}")
    string(REPLACE "<lbracket>" "[" text "${text}")
    string(REPLACE "<semicolon>" ";" text "${text}")
    string(REPLACE "<backslash>" "\\" text "${text}")
    set(${out} "${text}" PARENT_SCOPE)
endfunction()

# _build_tools_clang_tidy_bracket(<out> <text>)
#
# Sets <out> to a bracket argument that holds <text>, decoded, as it is: with as many = as keep the bracket's end out of the text, at
# its end too.
function(_build_tools_clang_tidy_bracket out text)
    _build_tools_clang_tidy_decode(text "${text}")
    set(equals "=")
    string(LENGTH "${text}" length)
    while(TRUE)
        string(FIND "${text}]${equals}]" "]${equals}]" at)
        if(at EQUAL length)
            break()
        endif()
        string(APPEND equals "=")
    endwhile()
    set(${out} "[${equals}[${text}]${equals}]" PARENT_SCOPE)
endfunction()

# _build_tools_clang_tidy_add_test(<name> <command>)
#
# Registers the test <name>, with the command whose arguments are the items of <command>; the name and each item are encoded. Each is
# decoded and passed in a bracket argument of its own, so that an argument that holds a [, a ] or a ; is one argument of the test, as
# it is.
function(_build_tools_clang_tidy_add_test name command)
    _build_tools_clang_tidy_bracket(name "${name}")
    set(code "add_test(NAME ${name} COMMAND")
    foreach(argument IN LISTS command)
        _build_tools_clang_tidy_bracket(argument "${argument}")
        string(APPEND code " ${argument}")
    endforeach()
    cmake_language(EVAL CODE "${code})")
endfunction()

# _build_tools_clang_tidy_trimmed(<out> <path>)
#
# Sets <out> to <path> normalised, without a separator at its end unless it is the root of the filesystem.
function(_build_tools_clang_tidy_trimmed out path)
    cmake_path(SET trimmed NORMALIZE "${path}")
    if(trimmed MATCHES "^(.*[^/])/+$")
        set(trimmed "${CMAKE_MATCH_1}")
    endif()
    set(${out} "${trimmed}" PARENT_SCOPE)
endfunction()

# _build_tools_clang_tidy_extension(<out> <path>)
#
# Sets <out> to the last extension of the file name of <path>, without its dot, as CMake reads a source's language from it, or to
# empty where the name holds no dot.
function(_build_tools_clang_tidy_extension out path)
    cmake_path(GET path FILENAME name)
    string(FIND "${name}" "." dot REVERSE)
    set(extension "")
    if(NOT dot EQUAL -1)
        math(EXPR start "${dot} + 1")
        string(SUBSTRING "${name}" ${start} -1 extension)
    endif()
    set(${out} "${extension}" PARENT_SCOPE)
endfunction()

# _build_tools_clang_tidy_sdk(<out> <problem-out> <apple> <sysroot>)
#
# Sets <out> to the SDK that a run is given, or to empty, and <problem-out> to empty. Only an Apple target whose sysroot is empty gets
# one: <apple> is the target's APPLE and <sysroot> its CMAKE_OSX_SYSROOT. Its SDK is what xcrun --show-sdk-path prints, less the line
# break; where xcrun is not there, fails or prints nothing, <out> is empty and <problem-out> says how to name an SDK instead.
function(_build_tools_clang_tidy_sdk out problem_out apple sysroot)
    set(sdk "")
    set(problem "")
    if(apple AND "${sysroot}" STREQUAL "")
        execute_process(COMMAND xcrun --show-sdk-path
                        OUTPUT_VARIABLE sdk OUTPUT_STRIP_TRAILING_WHITESPACE
                        RESULT_VARIABLE status ERROR_QUIET)
        if(NOT "${status}" STREQUAL "0" OR "${sdk}" STREQUAL "")
            set(sdk "")
            string(CONCAT problem "xcrun --show-sdk-path names no SDK, and a clang-tidy that is not Apple's needs one on this host to "
                                  "find the headers of the system. Install the Command Line Tools, or set CMAKE_OSX_SYSROOT to an "
                                  "SDK, which the compile commands then name")
        endif()
    endif()
    set(${out} "${sdk}" PARENT_SCOPE)
    set(${problem_out} "${problem}" PARENT_SCOPE)
endfunction()

# _build_tools_clang_tidy_args(<out> <root> <sdk> <extra>)
#
# Sets <out> to a unit's arguments, in their order: the gate's own, --config-file=<root>/.clang-tidy, --warnings-as-errors=* and
# --extra-arg=-Wno-error=deprecated-declarations; then the SDK, as --extra-arg-before=-isysroot and --extra-arg-before=<sdk>, where
# <sdk> is not empty, so that the compile command's own -isysroot wins over it; then the items of <extra>, the caller's list, less its
# empty items. <root>, <sdk>, each item of <extra> and each item of <out> are encoded.
function(_build_tools_clang_tidy_args out root sdk extra)
    cmake_path(SET config NORMALIZE "${root}/.clang-tidy")
    set(args "--config-file=${config}" "--warnings-as-errors=*" --extra-arg=-Wno-error=deprecated-declarations)
    if(NOT "${sdk}" STREQUAL "")
        list(APPEND args --extra-arg-before=-isysroot "--extra-arg-before=${sdk}")
    endif()
    foreach(item IN LISTS extra)
        if(NOT "${item}" STREQUAL "")
            list(APPEND args "${item}")
        endif()
    endforeach()
    set(${out} "${args}" PARENT_SCOPE)
endfunction()

# _build_tools_clang_tidy_test_name(<out> <root> <unit>)
#
# Sets <out> to the name of the test of <unit>, an absolute path: clang_tidy_ and the unit's path below <root>, both normalised,
# without its last extension and with / as _. <root>, <unit> and <out> are encoded alike. A unit that is not below <root> stops with a
# FATAL_ERROR: the selection gives none.
function(_build_tools_clang_tidy_test_name out root unit)
    _build_tools_clang_tidy_trimmed(base "${root}")
    cmake_path(SET path NORMALIZE "${unit}")
    cmake_path(IS_PREFIX base "${path}" under)
    if(NOT under OR path STREQUAL base)
        _build_tools_clang_tidy_decode(shown "the clang-tidy unit ${unit} is not below the root ${root}, so it has no test name")
        message(FATAL_ERROR "${shown}")
    endif()
    cmake_path(RELATIVE_PATH path BASE_DIRECTORY "${base}")
    cmake_path(REMOVE_EXTENSION path LAST_ONLY)
    string(REPLACE "/" "_" name "${path}")
    set(${out} "clang_tidy_${name}" PARENT_SCOPE)
endfunction()

# _build_tools_clang_tidy_exclude(<dirs-out> <problem-out> <root> <exclude>)
#
# Sets <dirs-out> to each directory of <exclude>, a list whose items are each relative to <root> or absolute, as an absolute path,
# normalised and without a separator at its end, and <problem-out> to empty. Where an item is not strictly below <root>, the root
# itself and an empty item among them, <dirs-out> is empty and <problem-out> says which. <root>, each item of <exclude> and of
# <dirs-out>, and the paths of <problem-out> are encoded. It reads no disk.
function(_build_tools_clang_tidy_exclude dirs_out problem_out root exclude)
    set(${dirs_out} "" PARENT_SCOPE)
    set(${problem_out} "" PARENT_SCOPE)
    _build_tools_clang_tidy_trimmed(base "${root}")
    set(dirs "")
    foreach(item IN LISTS exclude)
        set(dir "${item}")
        cmake_path(ABSOLUTE_PATH dir BASE_DIRECTORY "${base}")
        _build_tools_clang_tidy_trimmed(dir "${dir}")
        cmake_path(IS_PREFIX base "${dir}" below)
        if(NOT below OR dir STREQUAL base)
            set(${problem_out} "EXCLUDE '${item}' is not a directory below the root ${root}" PARENT_SCOPE)
            return()
        endif()
        list(APPEND dirs "${dir}")
    endforeach()
    set(${dirs_out} "${dirs}" PARENT_SCOPE)
endfunction()

# _build_tools_clang_tidy_placed(<out> <path> <base> <build> <excluded>)
#
# Sets <out> to whether <path>, absolute and normalised, is in a unit's place: below <base>, the root, and not below <build>, the
# build tree, which holds generated sources and the dependencies fetched into it, nor below a directory called _deps on the way from
# <base>, a dependency's in this tree or another, nor below a directory of <excluded>. <base> and <build> are normalised and have no
# separator at their end, and <excluded> holds absolute directories as _build_tools_clang_tidy_exclude gives them; each path is
# encoded. The test for _deps is for a name and not a substring, and is measured from <base>, so a checkout that is itself below a
# _deps is not held against its own sources.
function(_build_tools_clang_tidy_placed out path base build excluded)
    set(${out} FALSE PARENT_SCOPE)
    cmake_path(IS_PREFIX base "${path}" under_root)
    if(NOT under_root)
        return()
    endif()
    cmake_path(IS_PREFIX build "${path}" under_build)
    if(under_build)
        return()
    endif()
    set(relative "${path}")
    cmake_path(RELATIVE_PATH relative BASE_DIRECTORY "${base}")
    if("/${relative}/" MATCHES "/_deps/")
        return()
    endif()
    foreach(dir IN LISTS excluded)
        cmake_path(IS_PREFIX dir "${path}" below)
        if(below)
            return()
        endif()
    endforeach()
    set(${out} TRUE PARENT_SCOPE)
endfunction()

# _build_tools_clang_tidy_select(<units-out> <problem-out> <root> <build> <candidates> <exclude> <extensions> <reserved>)
#
# The one rule for what a unit is. Sets <units-out> to the units among <candidates>, a list of absolute paths: the files whose last
# extension is an item of <extensions>, compared with case, that are in a unit's place as _build_tools_clang_tidy_placed says, for
# <root>, <build>, the build tree, and the directories of <exclude>, as _build_tools_clang_tidy_exclude reads it. A path is
# normalised first, so a path with a dot segment is the file it names, and the units are sorted, each once. <root>, <build>, each
# item of <candidates>, <exclude> and <units-out>, and the paths of <problem-out>, are encoded; <reserved> is a list of test names,
# encoded alike. It reads no disk, so that a cmake -P script runs it as a configure does: the call over the sources of the targets,
# and the units check over the tree's compile database.
#
# Sets <problem-out> to empty, or to why the gate cannot use the answer, and then <units-out> is empty: a root, a build tree or a list
# of extensions that is empty, since a missing value is never guessed; an item of <exclude> that is not below <root>; no unit at all,
# since a gate over no file passes on nothing; a unit whose test would be one of the six of the gate, would begin with
# clang_tidy_canary_ or clang_tidy_gate_, or would be one of <reserved>; and two units whose tests would have one name, as a_b/c.cpp
# and a/b_c.cpp would, or a.cpp and a.cc. The last three name the files, and the way out: a unit at the root itself is moved or
# renamed, since EXCLUDE cannot leave out the root.
function(_build_tools_clang_tidy_select units_out problem_out root build candidates exclude extensions reserved)
    set(${units_out} "" PARENT_SCOPE)
    set(${problem_out} "" PARENT_SCOPE)
    if("${root}" STREQUAL "" OR "${build}" STREQUAL "")
        set(${problem_out}
            "the unit filter needs a root and a build tree, and was given root '${root}' and build tree '${build}'" PARENT_SCOPE)
        return()
    endif()
    if("${extensions}" STREQUAL "")
        set(${problem_out} "the unit filter needs the extensions of the units, and was given none" PARENT_SCOPE)
        return()
    endif()
    _build_tools_clang_tidy_trimmed(base "${root}")
    _build_tools_clang_tidy_trimmed(build_base "${build}")
    _build_tools_clang_tidy_exclude(excluded problem "${root}" "${exclude}")
    if(NOT "${problem}" STREQUAL "")
        set(${problem_out} "${problem}" PARENT_SCOPE)
        return()
    endif()

    set(selected "")
    foreach(candidate IN LISTS candidates)
        cmake_path(SET path NORMALIZE "${candidate}")
        _build_tools_clang_tidy_extension(extension "${path}")
        if(NOT extension IN_LIST extensions)
            continue()
        endif()
        _build_tools_clang_tidy_placed(placed "${path}" "${base}" "${build_base}" "${excluded}")
        if(placed)
            list(APPEND selected "${path}")
        endif()
    endforeach()
    list(REMOVE_DUPLICATES selected)
    list(SORT selected)

    list(LENGTH selected found)
    if(found EQUAL 0)
        list(LENGTH candidates given)
        list(JOIN extensions ", ." shown)
        string(CONCAT problem "found no C++ source under ${root} among ${given} candidate(s), a file with an extension of .${shown} "
                              "outside the build tree, every _deps and each directory of EXCLUDE: a gate over no file passes on "
                              "nothing. Where the candidates are a compile database's, a unity build gives the batches that it "
                              "compiles in place of their sources (configure with CMAKE_UNITY_BUILD off), and a target made before "
                              "CMAKE_EXPORT_COMPILE_COMMANDS is set gives none (set it ON before the first target of the root "
                              "CMakeLists.txt)")
        set(${problem_out} "${problem}" PARENT_SCOPE)
        return()
    endif()

    set(names "")
    set(owners "")
    foreach(unit IN LISTS selected)
        _build_tools_clang_tidy_test_name(name "${base}" "${unit}")
        cmake_path(GET unit PARENT_PATH parent)
        _build_tools_clang_tidy_owned(taken "${name}")
        if(taken STREQUAL "" AND name IN_LIST reserved)
            set(taken "which the project registers for itself, as RESERVE says")
        endif()
        if(NOT taken STREQUAL "")
            set(remedy "rename the file, or leave its directory out with EXCLUDE")
            if(parent STREQUAL base)
                set(remedy "move or rename the file, since EXCLUDE cannot leave out the root")
            endif()
            set(${problem_out} "${unit} would be the test ${name}, ${taken}: ${remedy}" PARENT_SCOPE)
            return()
        endif()
        list(FIND names "${name}" at)
        if(NOT at EQUAL -1)
            list(GET owners ${at} owner)
            cmake_path(GET owner PARENT_PATH owner_parent)
            # Of two units of one name, one at the root and one below it, the one below sorts first: where their paths first
            # differ, its / is the other's _.
            if(parent STREQUAL base AND owner_parent STREQUAL base)
                set(remedy "move or rename one of the files, since EXCLUDE cannot leave out the root")
            elseif(parent STREQUAL base)
                set(remedy "move or rename one of the files, or leave the directory of ${owner} out with EXCLUDE")
            else()
                set(remedy "rename one of the files, or leave its directory out with EXCLUDE")
            endif()
            set(${problem_out} "${owner} and ${unit} would both be the test ${name}: ${remedy}" PARENT_SCOPE)
            return()
        endif()
        list(APPEND names "${name}")
        list(APPEND owners "${unit}")
    endforeach()
    set(${units_out} "${selected}" PARENT_SCOPE)
endfunction()

# _build_tools_clang_tidy_walk(<out> <problem-out> <root> <build> <excluded> <extensions>)
#
# Sets <out> to the sources that the targets made in <root>, the top level, and in every directory below it, the dependencies' among
# them, compile, each as an absolute, normalised path, as often as the targets list it; which of them are units is the selection's
# to say. Those are the sources of each executable and static, shared, module and object library, and the items of the
# INTERFACE_SOURCES of each of those and of each interface library, which the targets that link it compile: CMake refuses a relative
# one there, so a relative one is skipped. A custom target's sources and an interface library's own are skipped, since nothing
# compiles them, and so is a source that holds a generator expression, which has no value before generation: it is in the compile
# database and not here, and clang_tidy_units names it. A source named relative is the file in its target's source directory where
# that path is GENERATED, the output of a custom command of another directory say, or exists, else the one in its binary directory,
# a source made into the tree by configure_file say; but one in a unit's place in the source directory gives way to the binary
# directory's where that path is GENERATED, the output of a custom command of the target's directory say. In a unit's place, that
# is the file that CMake compiles, but where a custom command of another directory generates the binary directory's file: GENERATED
# is read for a path, and CMake takes the binary directory's file before the source directory's only where the source itself is
# GENERATED, so it compiles the source directory's file, which clang_tidy_units then names.
#
# A source in a unit's place, as _build_tools_clang_tidy_placed says for <root>, <build> and <excluded>, is read further, by its
# properties in its target's directory: one whose HEADER_FILE_ONLY is set is skipped, since nothing compiles it; and one whose
# extension is not an item of <extensions>, nor one of Objective-C's m, mm and M, and whose LANGUAGE is CXX, sets <problem-out>,
# naming it and the way out, and then <out> is empty: the gate takes C++ sources by their extension, and EXCLUDE cannot leave out a
# source at the root itself. A source of Objective-C's extensions is not refused here, since its LANGUAGE reads CXX where CMake
# derives it, in a project that enables CXX and no Objective-C, as it does where the project sets it, and only the compile database
# tells the two apart: clang_tidy_units holds it, by the -x c++ that CMake writes in its entry where its LANGUAGE is set, as it
# holds a source compiled as C++ that this walk cannot see. An item of INTERFACE_SOURCES is read in the directory of the target that
# lists it, and CMake compiles it with the properties of the directory of each target that links it: where the two directories set
# them apart, this walk can skip a file that is compiled, or keep one that is not, which clang_tidy_units names, or refuse a file by
# a LANGUAGE that the targets that compile it do not give it. A read of a source's property, but of GENERATED, fixes a relative
# source that CMake has not yet placed to the directory of the path where it is read, so each is made at the path that CMake takes.
# <root>, <build>, each item of <excluded> and <out>, and the paths of <problem-out> are encoded. It reads the properties of
# directories, targets and sources, so it needs a configure.
function(_build_tools_clang_tidy_walk out problem_out root build excluded extensions)
    set(${out} "" PARENT_SCOPE)
    set(${problem_out} "" PARENT_SCOPE)
    _build_tools_clang_tidy_trimmed(base "${root}")
    _build_tools_clang_tidy_trimmed(build_base "${build}")
    set(pending "${root}")
    set(sources "")
    while(NOT "${pending}" STREQUAL "")
        list(POP_FRONT pending current)
        _build_tools_clang_tidy_decode(current "${current}")
        get_property(targets DIRECTORY "${current}" PROPERTY BUILDSYSTEM_TARGETS)
        foreach(target IN LISTS targets)
            get_target_property(type ${target} TYPE)
            set(items "")
            if(type MATCHES "^(EXECUTABLE|STATIC_LIBRARY|SHARED_LIBRARY|MODULE_LIBRARY|OBJECT_LIBRARY)$")
                get_property(listed TARGET ${target} PROPERTY SOURCES)
                _build_tools_clang_tidy_encode(items "${listed}" ITEMS)
            elseif(NOT type STREQUAL "INTERFACE_LIBRARY")
                continue()
            endif()
            get_property(listed TARGET ${target} PROPERTY INTERFACE_SOURCES)
            _build_tools_clang_tidy_encode(listed "${listed}" ITEMS)
            foreach(item IN LISTS listed)
                _build_tools_clang_tidy_decode(source "${item}")
                if(IS_ABSOLUTE "${source}")
                    list(APPEND items "${item}")
                endif()
            endforeach()
            get_target_property(source_directory ${target} SOURCE_DIR)
            get_target_property(binary_directory ${target} BINARY_DIR)
            foreach(item IN LISTS items)
                _build_tools_clang_tidy_decode(source "${item}")
                if(source MATCHES "\\$<")
                    continue()
                endif()
                set(in_source "")
                set(in_binary "")
                if(IS_ABSOLUTE "${source}")
                    cmake_path(SET path NORMALIZE "${source}")
                else()
                    # A read of GENERATED places no source in a directory.
                    cmake_path(SET in_source NORMALIZE "${source_directory}/${source}")
                    cmake_path(SET in_binary NORMALIZE "${binary_directory}/${source}")
                    get_source_file_property(generated "${in_source}" TARGET_DIRECTORY ${target} GENERATED)
                    set(path "${in_binary}")
                    if(generated OR EXISTS "${in_source}")
                        set(path "${in_source}")
                    endif()
                endif()
                _build_tools_clang_tidy_encode(encoded "${path}")
                _build_tools_clang_tidy_placed(placed "${encoded}" "${base}" "${build_base}" "${excluded}")
                if(placed)
                    # The read at the path comes first: where that is in the source directory, it places there a relative source
                    # that CMake has not yet placed, as CMake would, and it does not meet a source that CMake placed in the binary
                    # directory, GENERATED there, which the read of GENERATED there then finds.
                    get_source_file_property(header_only "${path}" TARGET_DIRECTORY ${target} HEADER_FILE_ONLY)
                    if(path STREQUAL in_source AND NOT in_source STREQUAL in_binary)
                        get_source_file_property(generated "${in_binary}" TARGET_DIRECTORY ${target} GENERATED)
                        if(generated)
                            _build_tools_clang_tidy_encode(encoded "${in_binary}")
                            list(APPEND sources "${encoded}")
                            continue()
                        endif()
                    endif()
                    if(header_only)
                        continue()
                    endif()
                    _build_tools_clang_tidy_extension(extension "${encoded}")
                    if(NOT extension IN_LIST extensions AND NOT extension MATCHES "^(m|mm|M)$")
                        get_source_file_property(language "${path}" TARGET_DIRECTORY ${target} LANGUAGE)
                        if("${language}" STREQUAL "CXX")
                            list(JOIN extensions ", ." shown)
                            set(remedy "leave its directory out with EXCLUDE")
                            cmake_path(GET encoded PARENT_PATH parent)
                            if(parent STREQUAL base)
                                string(CONCAT remedy "move it into a directory below the root that EXCLUDE leaves out, since "
                                                     "EXCLUDE cannot leave out the root")
                            endif()
                            string(CONCAT problem "${encoded}, a source of the target ${target}, is compiled as C++, since its "
                                                  "LANGUAGE is CXX, and its extension is none of .${shown}, so the compile "
                                                  "database names no unit for it and no test would check it: give it one of those "
                                                  "extensions, or ${remedy}")
                            set(${problem_out} "${problem}" PARENT_SCOPE)
                            return()
                        endif()
                    endif()
                endif()
                list(APPEND sources "${encoded}")
            endforeach()
        endforeach()
        get_property(subdirectories DIRECTORY "${current}" PROPERTY SUBDIRECTORIES)
        _build_tools_clang_tidy_encode(subdirectories "${subdirectories}" ITEMS)
        list(APPEND pending ${subdirectories})
    endwhile()
    set(${out} "${sources}" PARENT_SCOPE)
endfunction()

# _build_tools_clang_tidy_lay_canaries(<canaries> <canary> <own>)
#
# Copies the canaries of <canaries>, the copy's checks/clang_tidy_canary, below <canary>: canary.cpp to <canary>/, canary_own.hpp to
# <canary>/include/<own>/, canary_outside.hpp to <canary>/outside/ and canary_dep.hpp to <canary>/_deps/canary-src/tests/.
# configure_file writes each file where it differs, and has the build run CMake again where a canary of the copy changes. Where
# <canary> holds anything else, the header of an earlier OWN_HEADER_DIR say, it is removed first, so that only the canaries are there.
function(_build_tools_clang_tidy_lay_canaries canaries canary own)
    _build_tools_clang_tidy_encode(own "${own}")
    set(names canary.cpp canary_own.hpp canary_outside.hpp canary_dep.hpp)
    set(places canary.cpp "include/${own}/canary_own.hpp" outside/canary_outside.hpp _deps/canary-src/tests/canary_dep.hpp)
    # What <canary> may hold, each place and each directory on the way to it, relative to <canary>, sorted.
    set(expected "")
    foreach(place IN LISTS places)
        set(entry "${place}")
        while(NOT "${entry}" STREQUAL "")
            list(APPEND expected "${entry}")
            cmake_path(GET entry PARENT_PATH entry)
        endwhile()
    endforeach()
    list(REMOVE_DUPLICATES expected)
    list(SORT expected)
    # What it holds: a glob reads [, ], * and ? as patterns, so each is written as a class that holds it alone.
    string(REGEX REPLACE "([][*?])" "[\\1]" pattern "${canary}")
    file(GLOB_RECURSE present LIST_DIRECTORIES true RELATIVE "${canary}" "${pattern}/*")
    _build_tools_clang_tidy_encode(present "${present}" ITEMS)
    list(SORT present)
    if(NOT "${present}" STREQUAL "${expected}")
        file(REMOVE_RECURSE "${canary}")
    endif()
    foreach(name place IN ZIP_LISTS names places)
        _build_tools_clang_tidy_decode(place "${place}")
        configure_file("${canaries}/${name}" "${canary}/${place}" COPYONLY)
    endforeach()
endfunction()

# The function names no parameter, so that a call without <out> meets the refusal below, which names the call's form, and not CMake's
# own, which names only the function.
function(build_tools_get_clang_tidy)
    set(call "build_tools_get_clang_tidy(<out> REQUESTED <value> GENERATOR <name> OPTION_NAME <name>)")
    set(quoted "with the value and the generator quoted, so that an empty one is a value")
    set(out "${ARGV0}")
    if(ARGC EQUAL 0 OR "${out}" STREQUAL "" OR out MATCHES "^(REQUESTED|GENERATOR|OPTION_NAME)$")
        message(FATAL_ERROR "build_tools_get_clang_tidy: needs <out> first, the name of the variable that gets the tool: ${call}")
    endif()
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "REQUESTED;GENERATOR;OPTION_NAME" "")
    # An empty argument that is no keyword's value is unparsed too: the variable is then defined, and empty.
    if(DEFINED arg_UNPARSED_ARGUMENTS)
        string(REPLACE ";" "' '" words "${arg_UNPARSED_ARGUMENTS}")
        message(FATAL_ERROR "build_tools_get_clang_tidy: unknown argument '${words}'; the call is ${call}, ${quoted}")
    endif()
    if(DEFINED arg_KEYWORDS_MISSING_VALUES)
        list(GET arg_KEYWORDS_MISSING_VALUES 0 keyword)
        message(FATAL_ERROR "build_tools_get_clang_tidy: ${keyword} has no value; the call is ${call}, ${quoted}")
    endif()
    if("${arg_OPTION_NAME}" STREQUAL "")
        message(FATAL_ERROR "build_tools_get_clang_tidy: needs OPTION_NAME <name>, the name of the project's option that holds the "
                            "tool, so that a refusal can name it: ${call}")
    endif()
    foreach(keyword IN ITEMS REQUESTED GENERATOR)
        if(NOT DEFINED arg_${keyword})
            message(FATAL_ERROR "build_tools_get_clang_tidy: needs ${keyword}; the call is ${call}, ${quoted}")
        endif()
    endforeach()

    set(option "${arg_OPTION_NAME}")
    set(requested "${arg_REQUESTED}")
    set(generator "${arg_GENERATOR}")
    set(tool "")
    if(NOT "${requested}" STREQUAL "")
        # The variable, not its value, is the condition, so that if() reads the value as a project's own if(<option>) does. On a
        # filesystem that ignores case, FALSE names a program.
        if(NOT requested)
            message(FATAL_ERROR "${option}=${requested} is a false value of CMake, and only an empty ${option} turns the gate off. "
                                "Leave ${option} empty for no clang_tidy_ tests, or give a clang-tidy on PATH or the path of one.")
        endif()
        # The value, quoted, is the condition, so that if() reads it as true where it is a true constant or a number that is not
        # 0, and never reads it as the name of a variable. true and yes are programs of every host, and TRUE and YES of a
        # filesystem that ignores case.
        if("${requested}")
            message(FATAL_ERROR "${option}=${requested} is a true value of CMake, and ${option} names a clang-tidy, not a switch. "
                                "Give a clang-tidy on PATH or the path of one, or leave ${option} empty for no clang_tidy_ tests.")
        endif()
        if(NOT generator MATCHES "Makefiles$|^Ninja$")
            message(FATAL_ERROR "${option}=${requested} needs a generator that writes the entries of one configuration in "
                                "compile_commands.json, which clang-tidy reads: a Makefiles generator or Ninja, and this tree's "
                                "is '${generator}'. Configure a tree with one of them, as -G Ninja, or leave ${option} empty for no "
                                "clang_tidy_ tests.")
        endif()
        # find_program does not search when its variable is set already, in this scope or an outer one, so it is unset first. The
        # value is one name, quoted, so that a list is a name that no program has, and not a list of names to try.
        unset(_build_tools_clang_tidy_found)
        find_program(_build_tools_clang_tidy_found NAMES "${requested}" NO_CACHE)
        if(NOT _build_tools_clang_tidy_found)
            message(FATAL_ERROR "${option}=${requested} is not a command or a path that this host can run. Give a clang-tidy on PATH "
                                "or the path of one, or leave ${option} empty, the one value that registers no clang_tidy_ tests.")
        endif()
        set(tool "${_build_tools_clang_tidy_found}")
    endif()
    set(${out} "${tool}" PARENT_SCOPE)
endfunction()

function(build_tools_add_clang_tidy_tests)
    string(CONCAT call "build_tools_add_clang_tidy_tests(TOOL <path> MAJOR <n> OWN_HEADER_DIR <dir> [ARGS <arg>...] "
                       "[EXCLUDE <dir>...] [RESERVE <name>...] [ARGS_OUT <var>])")
    set(prefix "build_tools_add_clang_tidy_tests:")
    cmake_parse_arguments(PARSE_ARGV 0 arg "" "TOOL;MAJOR;OWN_HEADER_DIR;ARGS_OUT" "ARGS;EXCLUDE;RESERVE")
    if(DEFINED arg_UNPARSED_ARGUMENTS)
        string(REPLACE ";" "' '" words "${arg_UNPARSED_ARGUMENTS}")
        message(FATAL_ERROR "${prefix} unknown argument '${words}'; the call is ${call}")
    endif()
    # ARGS with nothing after it is an empty list, as the project's list of extra arguments gives by default.
    foreach(keyword IN LISTS arg_KEYWORDS_MISSING_VALUES)
        if(keyword STREQUAL "ARGS")
            continue()
        endif()
        set(hint "")
        if(keyword STREQUAL "TOOL")
            set(hint ", with the tool quoted, so that an empty one, which registers nothing, is a value")
        endif()
        message(FATAL_ERROR "${prefix} ${keyword} has no value; the call is ${call}${hint}")
    endforeach()
    if(NOT DEFINED arg_TOOL)
        message(FATAL_ERROR "${prefix} needs TOOL <path>, what build_tools_get_clang_tidy gave, quoted, so that an empty one, "
                            "which registers nothing, is a value: ${call}")
    endif()
    if(DEFINED arg_ARGS_OUT AND "${arg_ARGS_OUT}" STREQUAL "")
        message(FATAL_ERROR "${prefix} ARGS_OUT is empty; it names the variable that gets a unit's arguments: ${call}")
    endif()
    # The values of ARGS, EXCLUDE and RESERVE, each encoded as it was passed: cmake_parse_arguments writes a ; within a value as \;,
    # and a value that ends with \ before the next one makes the same \;. Each list is joined by hand, since list(APPEND) drops an
    # empty first item, and starts unset, since a function sees its caller's variables.
    unset(values_ARGS)
    unset(values_EXCLUDE)
    unset(values_RESERVE)
    set(keyword "")
    math(EXPR last "${ARGC} - 1")
    foreach(i RANGE ${last})
        set(value "${ARGV${i}}")
        if(value MATCHES "^(TOOL|MAJOR|OWN_HEADER_DIR|ARGS_OUT|ARGS|EXCLUDE|RESERVE)$")
            set(keyword "${value}")
        elseif(keyword MATCHES "^(ARGS|EXCLUDE|RESERVE)$")
            _build_tools_clang_tidy_encode(value "${value}")
            if(DEFINED values_${keyword})
                string(APPEND values_${keyword} ";${value}")
            else()
                set(values_${keyword} "${value}")
            endif()
        endif()
    endforeach()
    if("${arg_MAJOR}" STREQUAL "")
        message(FATAL_ERROR "${prefix} needs MAJOR <n>, the LLVM major that clang_tidy_version holds the tool to: ${call}")
    endif()
    if(NOT arg_MAJOR MATCHES "^[1-9][0-9]*$")
        message(FATAL_ERROR "${prefix} MAJOR is '${arg_MAJOR}', and it is an LLVM major, a whole number such as 23: ${call}")
    endif()
    if("${arg_OWN_HEADER_DIR}" STREQUAL "")
        message(FATAL_ERROR "${prefix} needs OWN_HEADER_DIR <dir>, the directory below include/ that holds the project's headers, "
                            "where the own header's canary goes: ${call}")
    endif()
    set(own "${arg_OWN_HEADER_DIR}")
    if(IS_ABSOLUTE "${own}" OR NOT own MATCHES "^[^/\\\\;]+(/[^/\\\\;]+)*$" OR own MATCHES "(^|/)\\.\\.?(/|$)")
        message(FATAL_ERROR "${prefix} OWN_HEADER_DIR is '${own}', which is no directory below include/ that the canaries can name: "
                            "give its path below include/, as my or my/sub, without . or .., without \\ or ;, and with no "
                            "separator at either end: ${call}")
    endif()
    set(reserved "")
    if(DEFINED arg_RESERVE)
        set(names "${values_RESERVE}")
        if("${names}" STREQUAL "" OR "" IN_LIST names)
            message(FATAL_ERROR "${prefix} RESERVE holds an empty name, which no test has: ${call}")
        endif()
        foreach(name IN LISTS names)
            _build_tools_clang_tidy_decode(shown "${name}")
            if(NOT name MATCHES "^clang_tidy_.")
                message(FATAL_ERROR "${prefix} RESERVE ${shown} does not begin with clang_tidy_, as a unit's test does, so no unit "
                                    "could take it: RESERVE names the clang_tidy_ tests that the project registers itself: ${call}")
            endif()
            _build_tools_clang_tidy_owned(taken "${name}")
            if(NOT taken STREQUAL "")
                message(FATAL_ERROR "${prefix} RESERVE ${shown} is the gate's, ${taken}: RESERVE names the clang_tidy_ tests that "
                                    "the project registers itself, under names that are not the gate's: ${call}")
            endif()
            list(APPEND reserved "${name}")
        endforeach()
    endif()

    if(NOT CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
        if(CMAKE_CURRENT_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR AND NOT PROJECT_IS_TOP_LEVEL)
            message(FATAL_ERROR "${prefix} called in ${CMAKE_CURRENT_SOURCE_DIR}, the top level of the project ${PROJECT_NAME}, "
                                "which ${CMAKE_SOURCE_DIR} adds below its own top level. The gate is the top level's, whose "
                                "targets it reads, so guard the call with if(PROJECT_IS_TOP_LEVEL), as the module's example does, "
                                "with the include of the module and the call of build_tools_get_clang_tidy: ${call}")
        endif()
        message(FATAL_ERROR "${prefix} called in ${CMAKE_CURRENT_SOURCE_DIR}, below the top level of ${CMAKE_SOURCE_DIR}. The "
                            "units are the sources of the targets that exist at the call, so it is made in the top-level "
                            "CMakeLists.txt after its last add_subdirectory, whatever the tool: ${call}")
    endif()
    set(root "${CMAKE_SOURCE_DIR}")
    set(tree "${CMAKE_BINARY_DIR}")
    _build_tools_clang_tidy_encode(root_encoded "${root}")
    _build_tools_clang_tidy_encode(tree_encoded "${tree}")

    set(excluded "")
    if(DEFINED arg_EXCLUDE)
        set(items "${values_EXCLUDE}")
        if("${items}" STREQUAL "" OR "" IN_LIST items)
            message(FATAL_ERROR "${prefix} EXCLUDE holds an empty directory, which would be the root: ${call}")
        endif()
        foreach(item IN LISTS items)
            if(item MATCHES "<semicolon>")
                _build_tools_clang_tidy_decode(shown "${item}")
                message(FATAL_ERROR "${prefix} EXCLUDE ${shown} holds a ;, and clang_tidy_units is given the directories of EXCLUDE "
                                    "as one list, which splits at every ;: ${call}")
            endif()
        endforeach()
        _build_tools_clang_tidy_exclude(excluded problem "${root_encoded}" "${items}")
        if(NOT "${problem}" STREQUAL "")
            _build_tools_clang_tidy_decode(problem "${problem}")
            message(FATAL_ERROR "${prefix} ${problem}: EXCLUDE names directories below it whose units are left out: ${call}")
        endif()
        foreach(item dir IN ZIP_LISTS items excluded)
            _build_tools_clang_tidy_decode(item "${item}")
            _build_tools_clang_tidy_decode(dir "${dir}")
            if(NOT IS_DIRECTORY "${dir}")
                message(FATAL_ERROR "${prefix} EXCLUDE ${item}: ${dir} is not a directory. EXCLUDE names directories below the "
                                    "root whose units are left out, and each must exist: ${call}")
            endif()
        endforeach()
    endif()

    set(tool "${arg_TOOL}")
    if("${tool}" STREQUAL "")
        if(DEFINED arg_ARGS_OUT)
            set(${arg_ARGS_OUT} "" PARENT_SCOPE)
        endif()
        return()
    endif()
    if(NOT IS_ABSOLUTE "${tool}" OR IS_DIRECTORY "${tool}" OR NOT IS_EXECUTABLE "${tool}")
        message(FATAL_ERROR "${prefix} TOOL is '${tool}', which is not the absolute path of a program: pass what "
                            "build_tools_get_clang_tidy gave, quoted: ${call}")
    endif()
    if(NOT CMAKE_TESTING_ENABLED)
        message(FATAL_ERROR "${prefix} testing is not enabled at the top level of ${root}, so ctest would see none of the gate's "
                            "tests: call enable_testing(), or include(CTest) with BUILD_TESTING on, in ${root}/CMakeLists.txt "
                            "before this call: ${call}")
    endif()
    if(root MATCHES ";")
        message(FATAL_ERROR "${prefix} the root ${root} holds a ;, and clang_tidy_units is given the units as one list, which "
                            "splits at every ;: configure the project from a directory whose path holds none: ${call}")
    endif()
    set(extensions "${CMAKE_CXX_SOURCE_FILE_EXTENSIONS}")
    list(REMOVE_ITEM extensions m mm M)
    if("${extensions}" STREQUAL "")
        message(FATAL_ERROR "${prefix} CMAKE_CXX_SOURCE_FILE_EXTENSIONS names no extension of C++ but Objective-C's, so no source "
                            "can be a unit: enable CXX in the project() of ${root} before this call: ${call}")
    endif()

    # The check and the canaries of the copy that the configure included first.
    get_property(copy GLOBAL PROPERTY BUILD_TOOLS_COPY_DIR)
    set(check "${copy}/checks/check_clang_tidy_units.cmake")
    set(canaries "${copy}/checks/clang_tidy_canary")
    foreach(file IN ITEMS "${check}" "${canaries}/canary.cpp" "${canaries}/canary_own.hpp" "${canaries}/canary_outside.hpp"
                          "${canaries}/canary_dep.hpp")
        if(NOT EXISTS "${file}")
            message(FATAL_ERROR "${prefix} the copy of build-tools in ${copy}, which this configure included first, has no "
                                "${file}: write the copy with tools/vendor.cmake of build-tools: ${call}")
        endif()
    endforeach()

    _build_tools_clang_tidy_sdk(sdk problem "${APPLE}" "${CMAKE_OSX_SYSROOT}")
    if(NOT "${problem}" STREQUAL "")
        message(FATAL_ERROR "${prefix} ${problem}: ${call}")
    endif()
    _build_tools_clang_tidy_encode(sdk "${sdk}")
    _build_tools_clang_tidy_args(args "${root_encoded}" "${sdk}" "${values_ARGS}")
    if(DEFINED arg_ARGS_OUT)
        # A caller reads the list unquoted, which splits it at each ; that is not \; and that as many [ as ] come before.
        set(listed "")
        set(separator "")
        foreach(argument IN LISTS args)
            _build_tools_clang_tidy_decode(argument "${argument}")
            string(REGEX REPLACE "[^[]" "" opening "${argument}")
            string(REGEX REPLACE "[^]]" "" closing "${argument}")
            string(LENGTH "${opening}" opened)
            string(LENGTH "${closing}" closed)
            if(NOT opened EQUAL closed OR argument MATCHES "\\\\$")
                message(FATAL_ERROR "${prefix} ARGS_OUT cannot hold the argument '${argument}' as an item of a list: it holds "
                                    "${opened} [ and ${closed} ], or ends with \\, and a list splits at a ; only where as many [ "
                                    "as ] come before it, and reads \\; as a ;. Leave ARGS_OUT out, or give the root and ARGS "
                                    "paths whose [ and ] are as many: ${call}")
            endif()
            string(REPLACE ";" "\\;" argument "${argument}")
            string(APPEND listed "${separator}${argument}")
            set(separator ";")
        endforeach()
        set(${arg_ARGS_OUT} "${listed}" PARENT_SCOPE)
    endif()

    _build_tools_clang_tidy_walk(candidates problem "${root_encoded}" "${tree_encoded}" "${excluded}" "${extensions}")
    if(NOT "${problem}" STREQUAL "")
        _build_tools_clang_tidy_decode(problem "${problem}")
        message(FATAL_ERROR "${prefix} ${problem}: ${call}")
    endif()
    _build_tools_clang_tidy_select(units problem "${root_encoded}" "${tree_encoded}" "${candidates}" "${excluded}"
                                   "${extensions}" "${reserved}")
    if(NOT "${problem}" STREQUAL "")
        _build_tools_clang_tidy_decode(problem "${problem}")
        message(FATAL_ERROR "${prefix} the clang-tidy gate cannot list its units: ${problem}: ${call}")
    endif()

    _build_tools_clang_tidy_encode(tool "${tool}")
    foreach(unit IN LISTS units)
        _build_tools_clang_tidy_test_name(name "${root_encoded}" "${unit}")
        _build_tools_clang_tidy_add_test("${name}" "${tool};-p;${tree_encoded};--quiet;${args};${unit}")
    endforeach()

    # Each list is one argument of the command, with every ; of its own, so that the check gets it whole.
    string(REPLACE ";" "<semicolon>" registered "${units}")
    string(REPLACE ";" "<semicolon>" kinds "${extensions}")
    _build_tools_clang_tidy_encode(cmake "${CMAKE_COMMAND}")
    _build_tools_clang_tidy_encode(check "${check}")
    set(command "${cmake}" "-DSOURCE_DIR=${root_encoded}" "-DBUILD_DIR=${tree_encoded}" "-DREGISTERED=${registered}"
                "-DEXTENSIONS=${kinds}")
    if(NOT "${excluded}" STREQUAL "")
        string(REPLACE ";" "<semicolon>" left_out "${excluded}")
        list(APPEND command "-DEXCLUDE=${left_out}")
    endif()
    list(APPEND command -P "${check}")
    _build_tools_clang_tidy_add_test(clang_tidy_units "${command}")

    _build_tools_clang_tidy_add_test(clang_tidy_version "${tool};--version")
    set_tests_properties(clang_tidy_version PROPERTIES PASS_REGULAR_EXPRESSION "LLVM version ${arg_MAJOR}\\.")

    # The list prints sorted, so one expression asks for a check of each family, in order.
    cmake_path(SET config NORMALIZE "${root_encoded}/.clang-tidy")
    _build_tools_clang_tidy_add_test(clang_tidy_checks "${tool};--config-file=${config};--list-checks")
    set_tests_properties(clang_tidy_checks PROPERTIES
        PASS_REGULAR_EXPRESSION
            "bugprone-use-after-move.*cppcoreguidelines-pro-type-member-init.*performance-unnecessary-value-param"
        FAIL_REGULAR_EXPRESSION "bugprone-easily-swappable-parameters|bugprone-narrowing-conversions|readability-|modernize-")

    # The three canaries run one command. A check's name is followed by a comma or the bracket, because --warnings-as-errors adds
    # ",-warnings-as-errors" to it, and the word is "error:", not "warning:". Each failing expression is one, with |, since a [ in
    # an item of a list would join it to the next.
    set(canary "${tree}/clang_tidy_canary")
    _build_tools_clang_tidy_lay_canaries("${canaries}" "${canary}" "${own}")
    _build_tools_clang_tidy_encode(canary "${canary}")
    _build_tools_clang_tidy_encode(own_encoded "${own}")
    set(command "${tool}" ${args} "${canary}/canary.cpp" -- -std=c++23)
    if(APPLE AND NOT "${CMAKE_OSX_SYSROOT}" STREQUAL "")
        _build_tools_clang_tidy_encode(sysroot "${CMAKE_OSX_SYSROOT}")
        list(APPEND command -isysroot "${sysroot}")
    endif()
    list(APPEND command "-I${canary}/include/${own_encoded}" "-I${canary}/outside" "-I${canary}/_deps/canary-src/tests")
    foreach(name IN ITEMS clang_tidy_canary_source clang_tidy_canary_own_header clang_tidy_canary_dependency_header)
        _build_tools_clang_tidy_add_test(${name} "${command}")
    endforeach()
    string(REGEX REPLACE "([][.*+?^$()|])" "\\\\\\1" own_pattern "${own}")
    set(no_finding "\\[clang-diagnostic-error")
    set(source_error "canary\\.cpp:[0-9]+:[0-9]+: error: [^\n]*\\[bugprone-use-after-move[],]")
    set_tests_properties(clang_tidy_canary_source PROPERTIES
        PASS_REGULAR_EXPRESSION "${source_error}"
        FAIL_REGULAR_EXPRESSION "${no_finding}")
    set_tests_properties(clang_tidy_canary_own_header PROPERTIES
        PASS_REGULAR_EXPRESSION
            "include/${own_pattern}/canary_own\\.hpp:[0-9]+:[0-9]+: error: [^\n]*\\[performance-unnecessary-value-param[],]"
        FAIL_REGULAR_EXPRESSION "canary_outside\\.hpp|${no_finding}")
    set_tests_properties(clang_tidy_canary_dependency_header PROPERTIES
        PASS_REGULAR_EXPRESSION "${source_error}"
        FAIL_REGULAR_EXPRESSION "canary_dep\\.hpp|${no_finding}")
endfunction()
