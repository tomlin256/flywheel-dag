# check_warning_option.cmake — test_warning_option: -Werror is this project's default at the top level, one option relaxes
# it, and neither reaches a dependency nor a project that pulls the engine in.
#
# Run by ctest as
#
#   cmake -DSOURCE_DIR=<source> -DSCRATCH_DIR=<dir> -DGENERATOR=<generator> -DCXX=<compiler> -DCOMPILER_ID=<id>
#         -DSPDLOG_SOURCE_DIR=<dir> -DNLOHMANN_JSON_SOURCE_DIR=<dir> -DGOOGLETEST_SOURCE_DIR=<dir> -P check_warning_option.cmake
#
# test_warning_flags reads the running tree, and a tree keeps the value of an option that it was once given, so nothing
# there notices what the default is. This configures the real top-level project, as check_sanitize_option.cmake does, with
# the running tree's compiler and generator and the dependencies taken from sources already on disk, so it needs no network
# and compiles nothing. It reads the cache and the output of each configure, and build-tools' warning scan reads the
# compile_commands.json of each tree: the copy's cmake/shared/checks/check_warning_flags.cmake, run as a child, as ctest
# runs it, with COMPILER_ID, the CMake id of CXX. The scan takes the flags from the copy's build_tools_get_warning_flags,
# the function that the root calls, and its header has its rules and what it counts as a unit of this project. Every tree is
# made in SCRATCH_DIR/build/<name>, and the names claim no platform, so the build-tree guard does not examine them.
#
# What it holds:
#
#   - no option: the scan passes the tree as this project's with the option at its default: every unit of this project, at
#     least one each under tests/, examples/ and benchmarks/, has -Wall -Wextra -Wpedantic -Werror=deprecated-declarations
#     and -Werror, and nothing that undoes them, and no unit of a dependency has -Wpedantic or -Werror=deprecated-declarations,
#     at least one such unit having been seen; the cache holds the option as ON, and a CMAKE_CXX_FLAGS with no warning flag in
#     it; and the configure does not print the line that a relaxed tree prints. DEFAULT below is the one line here that says
#     what the default is: change the root's default without it, or it without the root's, and this fails.
#   - the option off: the scan passes the tree with the option off, so that no unit of this project has -Werror and the other
#     four flags stay; the cache holds OFF, and the configure prints the line, so that a relaxed tree says so each time it is
#     configured. An option is cached, so a tree that was made when the default was another keeps the old value, and the line
#     is what shows it.
#   - a parent project that pulls the engine in (tests/consumer): with no option its cache has no entry of the option's
#     name, and with the option on its command line it is still the consumer's own build. Either way the scan passes the tree
#     as a parent's: the consumer's own unit, which must be among the units, and every unit of this project have none of the
#     five flags, and no other unit has -Wpedantic or -Werror=deprecated-declarations.
#
# That no workflow names the option is test_workflow_options' (cmake/shared/checks/check_workflow_options.cmake).
#
# SOURCE_DIR is a parameter so that a hand-made change to a scratch copy of the repo, or of its copy of build-tools, is passed
# here, and must fail.

cmake_minimum_required(VERSION 4.0)

foreach(var IN ITEMS SOURCE_DIR SCRATCH_DIR GENERATOR CXX COMPILER_ID SPDLOG_SOURCE_DIR NLOHMANN_JSON_SOURCE_DIR
                     GOOGLETEST_SOURCE_DIR)
    if(NOT ${var})
        message(FATAL_ERROR "usage: cmake -DSOURCE_DIR=<dir> -DSCRATCH_DIR=<dir> -DGENERATOR=<name> -DCXX=<compiler> "
                            "-DCOMPILER_ID=<id> -DSPDLOG_SOURCE_DIR=<dir> -DNLOHMANN_JSON_SOURCE_DIR=<dir> "
                            "-DGOOGLETEST_SOURCE_DIR=<dir> -P check_warning_option.cmake")
    endif()
endforeach()
set(scan "${SOURCE_DIR}/cmake/shared/checks/check_warning_flags.cmake")
if(NOT EXISTS "${scan}")
    message(FATAL_ERROR "${scan} does not exist: SOURCE_DIR holds no copy of build-tools with the warning scan")
endif()

# The default of FLYWHEEL_DAG_WARNINGS_AS_ERRORS in the root CMakeLists.txt.
set(DEFAULT ON)

set(option FLYWHEEL_DAG_WARNINGS_AS_ERRORS)
set(relaxed_line "flywheel-dag: warnings are not errors in this tree")
# The directories whose targets the root gives the flags, each of which configure_root builds.
set(own_directories tests examples benchmarks)
# The parent's own unit: the consumer's source.
set(parent_unit "${SOURCE_DIR}/tests/consumer/main.cpp")

# Fewer units of this project than this and the scan has read nothing worth the name: the tests alone hold more than twice as
# many.
set(min_units 20)
# A parent's tree holds the consumer's own unit and spdlog's: two is one besides the consumer's, so that the scan's rule on
# the other units reads at least one.
set(min_parent_units 2)

file(REMOVE_RECURSE "${SCRATCH_DIR}")
file(MAKE_DIRECTORY "${SCRATCH_DIR}/build")

set(failures "")

# Configure <source> into SCRATCH_DIR/build/<name>. Sets <prefix>_rc, <prefix>_text (the output and the error output, runs of
# whitespace as one space), <prefix>_tree and <prefix>_cache (the tree's CMakeCache.txt, or empty if it wrote none).
function(configure prefix source name)
    set(tree "${SCRATCH_DIR}/build/${name}")
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -G "${GENERATOR}" -S "${source}" -B "${tree}"
            "-DCMAKE_CXX_COMPILER=${CXX}"
            -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
            -DFETCHCONTENT_FULLY_DISCONNECTED=ON
            "-DFETCHCONTENT_SOURCE_DIR_SPDLOG=${SPDLOG_SOURCE_DIR}"
            "-DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON=${NLOHMANN_JSON_SOURCE_DIR}"
            "-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=${GOOGLETEST_SOURCE_DIR}"
            ${ARGN}
        RESULT_VARIABLE rc
        OUTPUT_VARIABLE out
        ERROR_VARIABLE err)
    string(REGEX REPLACE "[ \t\r\n]+" " " text "${out} ${err}")
    set(cache "")
    if(EXISTS "${tree}/CMakeCache.txt")
        file(READ "${tree}/CMakeCache.txt" cache)
    endif()
    set(${prefix}_rc "${rc}" PARENT_SCOPE)
    set(${prefix}_text "${text}" PARENT_SCOPE)
    set(${prefix}_tree "${tree}" PARENT_SCOPE)
    set(${prefix}_cache "${cache}" PARENT_SCOPE)
endfunction()

# The real root, with everything that has a unit switched on.
function(configure_root prefix name)
    configure(${prefix} "${SOURCE_DIR}" "${name}"
        -DFLYWHEEL_DAG_BUILD_TESTS=ON
        -DFLYWHEEL_DAG_BUILD_EXAMPLES=ON
        -DFLYWHEEL_DAG_BUILD_BENCHMARKS=ON
        -DFLYWHEEL_DAG_INSTALL=OFF
        ${ARGN})
    foreach(var IN ITEMS rc text tree cache)
        set(${prefix}_${var} "${${prefix}_${var}}" PARENT_SCOPE)
    endforeach()
endfunction()

function(expect_configures label prefix)
    if(NOT ${prefix}_rc EQUAL 0)
        string(APPEND failures "\n  ${label}: the configure failed (${${prefix}_rc}): ${${prefix}_text}")
    endif()
    set(failures "${failures}" PARENT_SCOPE)
endfunction()

# The configure's output must (or must not) contain a text.
function(expect_output label prefix needle want_present)
    string(FIND "${${prefix}_text}" "${needle}" at)
    if(want_present AND at EQUAL -1)
        string(APPEND failures "\n  ${label}: the configure does not print '${needle}'")
    elseif(NOT want_present AND NOT at EQUAL -1)
        string(APPEND failures "\n  ${label}: the configure prints '${needle}', want it absent")
    endif()
    set(failures "${failures}" PARENT_SCOPE)
endfunction()

# The cache holds the option with a value, as a whole line.
function(expect_option label prefix value)
    string(FIND "\n${${prefix}_cache}" "\n${option}:BOOL=${value}\n" at)
    if(at EQUAL -1)
        string(APPEND failures "\n  ${label}: the cache does not hold ${option}:BOOL=${value}")
    endif()
    set(failures "${failures}" PARENT_SCOPE)
endfunction()

# The cache has no entry of the option's name, whatever its type.
function(expect_no_option label prefix)
    string(FIND "\n${${prefix}_cache}" "\n${option}:" at)
    if(NOT at EQUAL -1)
        string(APPEND failures "\n  ${label}: the cache holds ${option}, which is the top level's alone")
    endif()
    set(failures "${failures}" PARENT_SCOPE)
endfunction()

# The cache's CMAKE_CXX_FLAGS has no warning flag in it: the flags reach the units as compile options of this project's
# directories, never through the cache.
function(expect_flags_not_cached label prefix)
    if(NOT "\n${${prefix}_cache}" MATCHES "\nCMAKE_CXX_FLAGS:[A-Z]+=([^\n]*)\n")
        string(APPEND failures "\n  ${label}: the cache has no CMAKE_CXX_FLAGS")
    elseif(CMAKE_MATCH_1 MATCHES "-W(all|extra|pedantic|error)")
        string(APPEND failures "\n  ${label}: the cache's CMAKE_CXX_FLAGS holds a warning flag: ${CMAKE_MATCH_1}")
    endif()
    set(failures "${failures}" PARENT_SCOPE)
endfunction()

# The scan's verdict on the tree of <prefix>, with the arguments of its mode: a refusal is a failure, with the scan's report. A
# tree whose configure failed is not read, as that is reported already.
function(run_scan label prefix)
    if(NOT ${prefix}_rc EQUAL 0)
        return()
    endif()
    execute_process(
        COMMAND "${CMAKE_COMMAND}" "-DBINARY_DIR=${${prefix}_tree}" "-DSOURCE_DIR=${SOURCE_DIR}" "-DCOMPILER_ID=${COMPILER_ID}"
            ${ARGN} -P "${scan}"
        RESULT_VARIABLE rc
        OUTPUT_VARIABLE out
        ERROR_VARIABLE err)
    if(NOT "${rc}" STREQUAL "0")
        string(APPEND failures "\n  ${label}: the warning scan refused the tree (${rc}):\n${out}${err}")
    endif()
    set(failures "${failures}" PARENT_SCOPE)
endfunction()

# A tree of the root: the scan's first mode, with the option's value as the tree has it. DIRECTORIES is a list, and an item of
# ARGN keeps its ; only escaped.
function(expect_project_units label prefix as_errors)
    string(REPLACE ";" "\\;" directories "${own_directories}")
    run_scan("${label}" ${prefix} "-DWARNINGS_AS_ERRORS=${as_errors}" "-DDIRECTORIES=${directories}" "-DMIN_UNITS=${min_units}")
    set(failures "${failures}" PARENT_SCOPE)
endfunction()

# A parent's tree: the scan's second mode, with the consumer's own unit.
function(expect_parent_units label prefix)
    run_scan("${label}" ${prefix} "-DPARENT_UNIT=${parent_unit}" "-DMIN_UNITS=${min_parent_units}")
    set(failures "${failures}" PARENT_SCOPE)
endfunction()

if(DEFAULT)
    set(other OFF)
else()
    set(other ON)
endif()

# ── no option: the default ───────────────────────────────────────────────────
configure_root(a opt-default)
expect_configures("no option" a)
expect_project_units("no option" a ${DEFAULT})
expect_option("no option" a ${DEFAULT})
expect_flags_not_cached("no option" a)
if(DEFAULT)
    expect_output("no option" a "${relaxed_line}" FALSE)
else()
    expect_output("no option" a "${relaxed_line}" TRUE)
endif()

# ── the other value ──────────────────────────────────────────────────────────
configure_root(b opt-other -D${option}=${other})
expect_configures("${option}=${other}" b)
expect_project_units("${option}=${other}" b ${other})
expect_option("${option}=${other}" b ${other})
expect_flags_not_cached("${option}=${other}" b)
if(other)
    expect_output("${option}=${other}" b "${relaxed_line}" FALSE)
else()
    expect_output("${option}=${other}" b "${relaxed_line}" TRUE)
endif()

# ── a parent project that pulls the engine in ────────────────────────────────
configure(c "${SOURCE_DIR}/tests/consumer" parent -DFLYWHEEL_DAG_SOURCE_DIR=${SOURCE_DIR})
expect_configures("a parent project" c)
expect_no_option("a parent project" c)
expect_parent_units("a parent project" c)
expect_output("a parent project" c "${relaxed_line}" FALSE)

configure(d "${SOURCE_DIR}/tests/consumer" parent-on -DFLYWHEEL_DAG_SOURCE_DIR=${SOURCE_DIR} -D${option}=ON)
expect_configures("a parent project with the option" d)
expect_parent_units("a parent project with the option" d)

if(failures)
    message(FATAL_ERROR "test_warning_option failed:${failures}")
endif()
file(REMOVE_RECURSE "${SCRATCH_DIR}")
message(STATUS "test_warning_option: ok (-Werror is the default and ${option}=${other} is the other way; build-tools' scan "
               "passes each tree: the flags reach every unit of this project and no dependency's, and a parent project keeps "
               "its own flags)")
