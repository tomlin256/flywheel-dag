# check_clang_tidy_wiring.cmake — test_clang_tidy_wiring: the root registers the clang-tidy gate for the units that its targets
# compile and for no other file, refuses a tool that it cannot run and a tool with the tests off, and leaves the gate to the top
# level.
#
# Run by ctest as
#
#   cmake -DSOURCE_DIR=<source> -DSCRATCH_DIR=<dir> -DGENERATOR=<generator> -DMAJOR=<n> -DSPDLOG_SOURCE_DIR=<dir>
#         -DNLOHMANN_JSON_SOURCE_DIR=<dir> -DGOOGLETEST_SOURCE_DIR=<dir> -P check_clang_tidy_wiring.cmake
#
# SOURCE_DIR is the checkout whose root is under test: a hand-made change to a copy of it is passed here, and must fail the case that
# names it. MAJOR is the LLVM major that the root registers the gate with. SCRATCH_DIR holds the trees and is emptied first. The gate
# is build_tools_add_clang_tidy_tests, of the copy of build-tools in cmake/shared/, whose walk of the targets, units check and
# canaries build-tools tests over stub projects; this holds the root's use of it. The tool is sh, which a test lists and nothing
# runs, so no clang-tidy is needed; nothing is compiled; the dependencies come from sources already on disk, so no network is needed.
# There are three kinds of case:
#
#   - The real root, in the four combinations of the examples and the benchmarks, each tree asked for its tests with
#     `ctest --show-only=json-v1`. The expected units come from the checkout and not from the copy: every .cpp directly in tests/,
#     and in examples/ and benchmarks/ when their option is on, each a test named by its path below the root. A .cpp there that no
#     target compiles is expected and not registered, so it fails here, naming the file. The checks are the names of the gate's
#     tests (the units, the copy's six and clang_tidy_headers_alone), the command of each unit's test, the command and the
#     properties of the others, the canaries laid out under the tree, and that clang_tidy_units passes.
#   - The real root with a tool that is not there, and with a tool and the tests off. Each is refused, naming the options, before
#     anything is fetched: the configure is offline and given no dependency's sources, so a root that went on to fetch would fail
#     there, with another message.
#   - The real root as a parent's subproject, with a tool that is not there: it configures, and registers no clang_tidy_ test.

cmake_minimum_required(VERSION 4.0)

foreach(var IN ITEMS SOURCE_DIR SCRATCH_DIR GENERATOR MAJOR SPDLOG_SOURCE_DIR NLOHMANN_JSON_SOURCE_DIR GOOGLETEST_SOURCE_DIR)
    if(NOT ${var})
        message(FATAL_ERROR "usage: cmake -DSOURCE_DIR=<dir> -DSCRATCH_DIR=<dir> -DGENERATOR=<name> -DMAJOR=<n> "
                            "-DSPDLOG_SOURCE_DIR=<dir> -DNLOHMANN_JSON_SOURCE_DIR=<dir> -DGOOGLETEST_SOURCE_DIR=<dir> "
                            "-P check_clang_tidy_wiring.cmake")
    endif()
endforeach()
if(NOT MAJOR MATCHES "^[1-9][0-9]*$")
    message(FATAL_ERROR "MAJOR is '${MAJOR}', and it is an LLVM major, a whole number such as 23")
endif()

# The copy that the root includes first, as its one-copy guard records it, and so the copy whose units check the gate runs.
file(REAL_PATH "${SOURCE_DIR}/cmake/shared" copy)
set(units_check "${copy}/checks/check_clang_tidy_units.cmake")
if(NOT EXISTS "${units_check}")
    message(FATAL_ERROR "${units_check} does not exist")
endif()

# The tool is a command that is never run.
find_program(tool NAMES sh NO_CACHE)
if(NOT tool)
    message(FATAL_ERROR "no sh on this host: the cases need a command that a test names and nothing runs")
endif()

# The SDK that the gate hands clang-tidy on macOS, where the tree's CMAKE_OSX_SYSROOT is empty, from the same question to the same
# tool, and the major of the libc++ that the headers-alone script must meet there.
set(sysroot "")
set(library "")
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
    execute_process(COMMAND xcrun --show-sdk-path OUTPUT_VARIABLE sdk OUTPUT_STRIP_TRAILING_WHITESPACE RESULT_VARIABLE status)
    if(NOT status EQUAL 0 OR "${sdk}" STREQUAL "")
        message(FATAL_ERROR "xcrun --show-sdk-path names no SDK on this host")
    endif()
    set(sysroot --extra-arg-before=-isysroot "--extra-arg-before=${sdk}")
    set(library "-DLIBCXX_MAJOR=${MAJOR}")
endif()

# The tests that every tree with the gate on has, whatever its units: the copy's six and the root's own.
set(fixed_names clang_tidy_units clang_tidy_version clang_tidy_checks clang_tidy_canary_source clang_tidy_canary_own_header
                clang_tidy_canary_dependency_header clang_tidy_headers_alone)

# The cases are counted and the failures kept in global properties, so that the functions below record them without macros.
set_property(GLOBAL PROPERTY CASES 0)
set_property(GLOBAL PROPERTY FAILED 0)
set_property(GLOBAL PROPERTY FAILURES "")

function(count_case)
    get_property(n GLOBAL PROPERTY CASES)
    math(EXPR n "${n} + 1")
    set_property(GLOBAL PROPERTY CASES ${n})
endfunction()

function(record_failure label detail)
    get_property(n GLOBAL PROPERTY FAILED)
    math(EXPR n "${n} + 1")
    set_property(GLOBAL PROPERTY FAILED ${n})
    set_property(GLOBAL APPEND_STRING PROPERTY FAILURES "  ${label}: ${detail}\n")
endfunction()

# The items of <a> that are not in <b>.
function(difference a b out)
    set(result "")
    foreach(item IN LISTS a)
        if(NOT item IN_LIST b)
            list(APPEND result "${item}")
        endif()
    endforeach()
    set(${out} "${result}" PARENT_SCOPE)
endfunction()

# ── trees ────────────────────────────────────────────────────────────────────
# Configures <source> into <tree>. <text> gets the output and the error output together, runs of whitespace as one space, because
# CMake wraps an error at about 80 columns.
function(configure rc_var text_var source tree)
    execute_process(COMMAND ${CMAKE_COMMAND} -G "${GENERATOR}" -S "${source}" -B "${tree}" ${ARGN}
                    RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
    string(REGEX REPLACE "[ \t\r\n]+" " " flat "${out} ${err}")
    set(${rc_var} "${rc}" PARENT_SCOPE)
    set(${text_var} "${flat}" PARENT_SCOPE)
endfunction()

# The tests array of the JSON that ctest prints for the gate's tests of <tree>. <problem> says why <out> is empty.
function(gate_tests out problem_out tree)
    set(${out} "" PARENT_SCOPE)
    set(${problem_out} "" PARENT_SCOPE)
    execute_process(COMMAND ${CMAKE_CTEST_COMMAND} --show-only=json-v1 -R "^clang_tidy_"
                    WORKING_DIRECTORY "${tree}" RESULT_VARIABLE rc OUTPUT_VARIABLE json ERROR_VARIABLE err)
    if(NOT rc EQUAL 0)
        set(${problem_out} "ctest in ${tree} exited ${rc}: ${err}" PARENT_SCOPE)
        return()
    endif()
    string(JSON tests ERROR_VARIABLE problem GET "${json}" tests)
    if(problem)
        set(${problem_out} "ctest in ${tree} printed no list of tests: ${problem}" PARENT_SCOPE)
        return()
    endif()
    set(${out} "${tests}" PARENT_SCOPE)
endfunction()

# Runs the gate's clang_tidy_units test in <tree>. <rc> gets the exit status and <text> the output.
function(run_units_test rc_var text_var tree)
    execute_process(COMMAND ${CMAKE_CTEST_COMMAND} -R "^clang_tidy_units$" --no-tests=error --output-on-failure
                    WORKING_DIRECTORY "${tree}" RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
    string(REGEX REPLACE "[ \t\r\n]+" " " flat "${out} ${err}")
    set(${rc_var} "${rc}" PARENT_SCOPE)
    set(${text_var} "${flat}" PARENT_SCOPE)
endfunction()

# ── what ctest says about a test ─────────────────────────────────────────────
# The names of the tests in the array, sorted.
function(listed_names out tests)
    string(JSON count LENGTH "${tests}")
    set(names "")
    if(count GREATER 0)
        math(EXPR last "${count} - 1")
        foreach(i RANGE ${last})
            string(JSON name GET "${tests}" ${i} name)
            list(APPEND names "${name}")
        endforeach()
    endif()
    list(SORT names)
    set(${out} "${names}" PARENT_SCOPE)
endfunction()

# The index of the test called <name> in the array, or -1.
function(test_index out tests name)
    set(${out} -1 PARENT_SCOPE)
    string(JSON count LENGTH "${tests}")
    if(count GREATER 0)
        math(EXPR last "${count} - 1")
        foreach(i RANGE ${last})
            string(JSON candidate GET "${tests}" ${i} name)
            if(candidate STREQUAL name)
                set(${out} ${i} PARENT_SCOPE)
                return()
            endif()
        endforeach()
    endif()
endfunction()

# The command of the test called <name> as a list, one item to an argument, a ; within an argument written as <semicolon>; empty
# when there is no such test.
function(test_command out tests name)
    set(${out} "" PARENT_SCOPE)
    test_index(at "${tests}" "${name}")
    if(at EQUAL -1)
        return()
    endif()
    string(JSON count LENGTH "${tests}" ${at} command)
    math(EXPR last "${count} - 1")
    set(command "")
    foreach(j RANGE ${last})
        string(JSON item GET "${tests}" ${at} command ${j})
        string(REPLACE ";" "<semicolon>" item "${item}")
        list(APPEND command "${item}")
    endforeach()
    set(${out} "${command}" PARENT_SCOPE)
endfunction()

# The value of a property of the test called <name>: for a property that holds a list, its first item. Empty when the test has no
# such property.
function(test_property out tests name property)
    set(${out} "" PARENT_SCOPE)
    test_index(at "${tests}" "${name}")
    if(at EQUAL -1)
        return()
    endif()
    string(JSON count ERROR_VARIABLE problem LENGTH "${tests}" ${at} properties)
    if(problem OR count EQUAL 0)
        return()
    endif()
    math(EXPR last "${count} - 1")
    foreach(j RANGE ${last})
        string(JSON candidate GET "${tests}" ${at} properties ${j} name)
        if(candidate STREQUAL property)
            string(JSON type TYPE "${tests}" ${at} properties ${j} value)
            if(type STREQUAL "ARRAY")
                string(JSON value GET "${tests}" ${at} properties ${j} value 0)
            else()
                string(JSON value GET "${tests}" ${at} properties ${j} value)
            endif()
            set(${out} "${value}" PARENT_SCOPE)
            return()
        endif()
    endforeach()
endfunction()

# ── checks on one tree ───────────────────────────────────────────────────────
# The name of the test of each unit in ARGN, absolute paths below SOURCE_DIR: clang_tidy_ and the unit's path below the root,
# without its extension and with / as _.
function(unit_names out)
    set(names "")
    foreach(unit IN LISTS ARGN)
        file(RELATIVE_PATH path "${SOURCE_DIR}" "${unit}")
        cmake_path(REMOVE_EXTENSION path LAST_ONLY)
        string(REPLACE "/" "_" name "${path}")
        list(APPEND names "clang_tidy_${name}")
    endforeach()
    set(${out} "${names}" PARENT_SCOPE)
endfunction()

# The tree's gate has the tests of the units in ARGN and of the fixed names, and no other.
function(expect_listing label tests)
    count_case()
    unit_names(unit_tests ${ARGN})
    set(expected ${unit_tests} ${fixed_names})
    list(SORT expected)
    listed_names(actual "${tests}")
    difference("${expected}" "${actual}" lacking)
    difference("${actual}" "${expected}" surplus)
    if(NOT "${lacking}" STREQUAL "")
        # A unit's path says more than its test's name: a missing one is a source that no target compiles, or a target the walk missed.
        set(shown "")
        foreach(name IN LISTS lacking)
            list(FIND unit_tests "${name}" at)
            if(at EQUAL -1)
                list(APPEND shown "${name}")
            else()
                list(GET ARGN ${at} path)
                list(APPEND shown "${name} (${path})")
            endif()
        endforeach()
        string(REPLACE ";" ", " shown "${shown}")
        record_failure("${label}" "the gate lacks tests that it should have: ${shown}")
    endif()
    if(NOT "${surplus}" STREQUAL "")
        string(REPLACE ";" ", " shown "${surplus}")
        record_failure("${label}" "the gate has tests that it should not have: ${shown}")
    endif()
endfunction()

# What is wrong with the command of the test called <name>, when it is not the list <expected>. <out> is empty when the command is right,
# and when the tree lacks the test, which is for the listing to report.
function(command_problem out tests name expected)
    set(${out} "" PARENT_SCOPE)
    test_index(at "${tests}" "${name}")
    if(at EQUAL -1)
        return()
    endif()
    test_command(actual "${tests}" "${name}")
    if("${actual}" STREQUAL "${expected}")
        return()
    endif()
    list(LENGTH actual have)
    list(LENGTH expected want)
    set(detail "it has ${have} arguments and should have ${want}")
    set(i 0)
    while(i LESS have AND i LESS want)
        list(GET actual ${i} got)
        list(GET expected ${i} wanted)
        if(NOT got STREQUAL wanted)
            set(detail "argument ${i} is '${got}' and should be '${wanted}'")
            break()
        endif()
        math(EXPR i "${i} + 1")
    endwhile()
    set(${out} "the command of ${name} is wrong: ${detail}" PARENT_SCOPE)
endfunction()

function(expect_command label tests name expected)
    command_problem(problem "${tests}" "${name}" "${expected}")
    if(NOT "${problem}" STREQUAL "")
        record_failure("${label}" "${problem}")
    endif()
endfunction()

# The test called <name> has the property <property> with a value, and when <value> is given, that value exactly.
function(expect_property label tests name property)
    test_index(at "${tests}" "${name}")
    if(at EQUAL -1)
        return()
    endif()
    test_property(value "${tests}" "${name}" ${property})
    if("${value}" STREQUAL "")
        record_failure("${label}" "${name} has no ${property}")
    elseif(NOT "${ARGN}" STREQUAL "" AND NOT "${value}" STREQUAL "${ARGN}")
        record_failure("${label}" "the ${property} of ${name} is '${value}', and should be '${ARGN}'")
    endif()
endfunction()

# A unit's arguments, as the gate gives them: its own, the SDK, and the root's extra arguments, <extra>.
function(unit_arguments out root extra)
    set(${out} "--config-file=${root}/.clang-tidy" "--warnings-as-errors=*" "--extra-arg=-Wno-error=deprecated-declarations"
               ${sysroot} ${extra} PARENT_SCOPE)
endfunction()

# The command of each unit's test is the tool on the unit, with a unit's arguments. One failure for the tree, naming the first wrong
# command, because one slip in the registration gets every unit wrong.
function(expect_unit_commands label tests root tree extra)    # ARGN: the units
    count_case()
    unit_arguments(arguments "${root}" "${extra}")
    unit_names(names ${ARGN})
    set(wrong 0)
    set(first "")
    foreach(unit name IN ZIP_LISTS ARGN names)
        set(expected "${tool}" -p "${tree}" --quiet ${arguments} "${unit}")
        command_problem(problem "${tests}" "${name}" "${expected}")
        if(NOT "${problem}" STREQUAL "")
            math(EXPR wrong "${wrong} + 1")
            if("${first}" STREQUAL "")
                set(first "${problem}")
            endif()
        endif()
    endforeach()
    if(wrong GREATER 0)
        list(LENGTH ARGN total)
        record_failure("${label}" "${wrong} of ${total} unit commands are wrong; the first: ${first}")
    endif()
endfunction()

# The tests that every tree has: the version, the checks, the three canaries, the units test and the headers-alone test.
# <includes> is the list of include directories of the libraries that the engine's headers include.
function(expect_fixed_tests label tests root tree extra includes)    # ARGN: the units
    count_case()
    unit_arguments(arguments "${root}" "${extra}")

    expect_command("${label}" "${tests}" clang_tidy_version "${tool};--version")
    expect_property("${label}" "${tests}" clang_tidy_version PASS_REGULAR_EXPRESSION "LLVM version ${MAJOR}\\.")

    expect_command("${label}" "${tests}" clang_tidy_checks "${tool};--config-file=${root}/.clang-tidy;--list-checks")
    expect_property("${label}" "${tests}" clang_tidy_checks PASS_REGULAR_EXPRESSION)
    expect_property("${label}" "${tests}" clang_tidy_checks FAIL_REGULAR_EXPRESSION)

    # The canaries run one command, over the copy's canaries laid out under the tree, the own header below include/flywheel.
    set(canary "${tree}/clang_tidy_canary")
    set(expected "${tool}" ${arguments} "${canary}/canary.cpp" -- -std=c++23 "-I${canary}/include/flywheel"
                 "-I${canary}/outside" "-I${canary}/_deps/canary-src/tests")
    foreach(name IN ITEMS clang_tidy_canary_source clang_tidy_canary_own_header clang_tidy_canary_dependency_header)
        expect_command("${label}" "${tests}" ${name} "${expected}")
        expect_property("${label}" "${tests}" ${name} PASS_REGULAR_EXPRESSION)
        expect_property("${label}" "${tests}" ${name} FAIL_REGULAR_EXPRESSION)
    endforeach()
    foreach(path IN ITEMS canary.cpp include/flywheel/canary_own.hpp outside/canary_outside.hpp
                          _deps/canary-src/tests/canary_dep.hpp)
        if(NOT EXISTS "${canary}/${path}")
            record_failure("${label}" "the canary ${canary}/${path} was not laid out under the tree")
        endif()
    endforeach()

    # The units test is the copy's units check, on the root, the tree, the units in order, each list one argument, and the sanitizer
    # canaries' directory, which the root leaves out. The extensions of the units are the tree's, which build-tools holds: here they
    # are an argument that names cpp and no extension of Objective-C.
    set(registered ${ARGN})
    list(SORT registered)
    string(REPLACE ";" "<semicolon>" registered "${registered}")
    test_command(actual "${tests}" clang_tidy_units)
    set(extensions "")
    foreach(item IN LISTS actual)
        if(item MATCHES "^-DEXTENSIONS=(.*)$")
            set(extensions "${item}")
            string(REPLACE "<semicolon>" ";" kinds "${CMAKE_MATCH_1}")
            if(NOT "cpp" IN_LIST kinds OR "m" IN_LIST kinds OR "mm" IN_LIST kinds OR "M" IN_LIST kinds)
                record_failure("${label}" "clang_tidy_units is given the extensions '${kinds}', which should name cpp and no m, mm or M")
            endif()
        endif()
    endforeach()
    if("${extensions}" STREQUAL "" AND NOT "${actual}" STREQUAL "")
        record_failure("${label}" "clang_tidy_units is given no -DEXTENSIONS=")
    endif()
    expect_command("${label}" "${tests}" clang_tidy_units
                   "${CMAKE_COMMAND};-DSOURCE_DIR=${root};-DBUILD_DIR=${tree};-DREGISTERED=${registered};${extensions};-DEXCLUDE=${root}/tests/sanitizer_canary;-P;${units_check}")

    # The headers-alone test is its script, on the tool, with a unit's arguments and the include directories, each list
    # bar-separated, and on an Apple host the major of the libc++ that the units must meet.
    string(REPLACE ";" "|" alone_args "${arguments}")
    string(REPLACE ";" "|" alone_includes "${includes}")
    set(expected "${CMAKE_COMMAND}" "-DCLANG_TIDY=${tool}" "-DCLANG_TIDY_ARGS=${alone_args}" "-DINCLUDE_DIR=${root}/include"
                 "-DDEPENDENCY_INCLUDE_DIRS=${alone_includes}" "-DWORK_DIR=${tree}/clang_tidy_headers_alone" ${library}
                 -P "${root}/tests/check_headers_alone.cmake")
    expect_command("${label}" "${tests}" clang_tidy_headers_alone "${expected}")
endfunction()

# The tree's clang_tidy_units test passes.
function(expect_units_pass label tree)
    count_case()
    run_units_test(rc text "${tree}")
    if(NOT rc EQUAL 0)
        record_failure("${label}" "clang_tidy_units failed (${rc}): ${text}")
    endif()
endfunction()

file(REMOVE_RECURSE "${SCRATCH_DIR}")

# ── the real root with the gate on ───────────────────────────────────────────
# The units of the checkout that the options leave on: every .cpp directly in the directories.
function(real_units out examples benchmarks)
    file(GLOB sources "${SOURCE_DIR}/tests/*.cpp")
    if(examples)
        file(GLOB more "${SOURCE_DIR}/examples/*.cpp")
        list(APPEND sources ${more})
    endif()
    if(benchmarks)
        file(GLOB more "${SOURCE_DIR}/benchmarks/*.cpp")
        list(APPEND sources ${more})
    endif()
    list(SORT sources)
    set(${out} "${sources}" PARENT_SCOPE)
endfunction()

set(real_extra "--extra-arg=-DWIRING_PROBE")
function(check_real_root name examples benchmarks)
    set(tree "${SCRATCH_DIR}/${name}/build")
    count_case()
    configure(rc text "${SOURCE_DIR}" "${tree}"
              -DFETCHCONTENT_FULLY_DISCONNECTED=ON
              -DFETCHCONTENT_SOURCE_DIR_SPDLOG=${SPDLOG_SOURCE_DIR}
              -DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON=${NLOHMANN_JSON_SOURCE_DIR}
              -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=${GOOGLETEST_SOURCE_DIR}
              -DFLYWHEEL_DAG_BUILD_TESTS=ON
              -DFLYWHEEL_DAG_BUILD_EXAMPLES=${examples}
              -DFLYWHEEL_DAG_BUILD_BENCHMARKS=${benchmarks}
              -DFLYWHEEL_DAG_INSTALL=OFF
              -DFLYWHEEL_DAG_CLANG_TIDY=sh
              "-DFLYWHEEL_DAG_CLANG_TIDY_ARGS=${real_extra}")
    if(NOT rc EQUAL 0)
        record_failure("real root ${name}: configure" "the configure failed (${rc}): ${text}")
        return()
    endif()
    gate_tests(tests problem "${tree}")
    if(NOT "${problem}" STREQUAL "")
        record_failure("real root ${name}: configure" "${problem}")
        return()
    endif()
    real_units(units ${examples} ${benchmarks})
    expect_listing("real root ${name}: the gate is registered for the files of the options that are on" "${tests}" ${units})
    expect_unit_commands("real root ${name}: the command of a unit" "${tests}" "${SOURCE_DIR}" "${tree}" "${real_extra}" ${units})
    expect_fixed_tests("real root ${name}: the fixed tests" "${tests}" "${SOURCE_DIR}" "${tree}" "${real_extra}"
                       "${SPDLOG_SOURCE_DIR}/include;${NLOHMANN_JSON_SOURCE_DIR}/include" ${units})
    expect_units_pass("real root ${name}: clang_tidy_units passes" "${tree}")
endfunction()

check_real_root(defaults ON ON)
check_real_root(examples_off OFF ON)
check_real_root(benchmarks_off ON OFF)
check_real_root(both_off OFF OFF)

# The optional cleaner registers both its scan and its canary, even without
# clang-tidy. Its command and dependency paths must reach the scan.
set(tree "${SCRATCH_DIR}/cleaner/build")
count_case()
configure(rc text "${SOURCE_DIR}" "${tree}"
          -DFETCHCONTENT_FULLY_DISCONNECTED=ON
          -DFETCHCONTENT_SOURCE_DIR_SPDLOG=${SPDLOG_SOURCE_DIR}
          -DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON=${NLOHMANN_JSON_SOURCE_DIR}
          -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=${GOOGLETEST_SOURCE_DIR}
          -DFLYWHEEL_DAG_INCLUDE_CLEANER=sh)
if(NOT rc EQUAL 0)
    record_failure("cleaner configure" "${text}")
else()
    gate_tests(tests problem "${tree}")
    if(NOT "${problem}" STREQUAL "")
        record_failure("cleaner listing" "${problem}")
    else()
        listed_names(names "${tests}")
        list(SORT names)
        if(NOT "${names}" STREQUAL "clang_tidy_include_cleaner;clang_tidy_include_cleaner_canary")
            record_failure("cleaner listing" "unexpected tests: ${names}")
        endif()
        expect_command("cleaner scan" "${tests}" clang_tidy_include_cleaner
            "${CMAKE_COMMAND};-DTOOL=sh;-DMAJOR=${MAJOR};-DINCLUDE_DIR=${SOURCE_DIR}/include;-DDEPENDENCY_INCLUDE_DIRS=${SPDLOG_SOURCE_DIR}/include|${NLOHMANN_JSON_SOURCE_DIR}/include;-DWORK_DIR=${tree}/include_cleaner;-P;${SOURCE_DIR}/tests/check_include_cleaner.cmake")
        expect_command("cleaner canary" "${tests}" clang_tidy_include_cleaner_canary
            "${CMAKE_COMMAND};-DTOOL=sh;-DMAJOR=${MAJOR};-DSCRIPT=${SOURCE_DIR}/tests/check_include_cleaner.cmake;-DWORK_DIR=${tree}/include_cleaner_canary;-P;${SOURCE_DIR}/tests/check_include_cleaner_canary.cmake")
    endif()
endif()

# ── the root's refusals ──────────────────────────────────────────────────────
# Configures the real root into <SCRATCH_DIR>/<name>/build offline, with no dependency's sources, and expects it to stop, saying each
# of WORDS.
function(expect_refused name)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "" "ARGS;WORDS")
    count_case()
    configure(rc text "${SOURCE_DIR}" "${SCRATCH_DIR}/${name}/build" -DFETCHCONTENT_FULLY_DISCONNECTED=ON ${arg_ARGS})
    if(rc EQUAL 0)
        record_failure("real root ${name}" "the root configured, and should refuse")
        return()
    endif()
    foreach(word IN LISTS arg_WORDS)
        string(FIND "${text}" "${word}" at)
        if(at EQUAL -1)
            record_failure("real root ${name}" "the root stopped without saying '${word}': ${text}")
        endif()
    endforeach()
endfunction()

expect_refused(missing_tool ARGS -DFLYWHEEL_DAG_CLANG_TIDY=no-such-clang-tidy-for-flywheel-dag
               WORDS "FLYWHEEL_DAG_CLANG_TIDY=no-such-clang-tidy-for-flywheel-dag is not a command or a path")
expect_refused(tests_off ARGS -DFLYWHEEL_DAG_CLANG_TIDY=sh -DFLYWHEEL_DAG_BUILD_TESTS=OFF
               WORDS "FLYWHEEL_DAG_CLANG_TIDY is set" "turn FLYWHEEL_DAG_BUILD_TESTS on")
expect_refused(cleaner_tests_off ARGS -DFLYWHEEL_DAG_INCLUDE_CLEANER=sh -DFLYWHEEL_DAG_BUILD_TESTS=OFF
               WORDS "FLYWHEEL_DAG_INCLUDE_CLEANER is set" "turn FLYWHEEL_DAG_BUILD_TESTS on")

# ── the root as a subproject ─────────────────────────────────────────────────
# A parent that adds the root, with a tool that no host has: the root never reads the option there, so it configures and registers
# no clang_tidy_ test. The two dependencies that it fetches come from the sources on disk.
set(parent "${SCRATCH_DIR}/parent")
file(WRITE "${parent}/CMakeLists.txt"
     "cmake_minimum_required(VERSION 4.0)\n"
     "project(parent LANGUAGES NONE)\n"
     "add_subdirectory(\"${SOURCE_DIR}\" flywheel_dag)\n")
count_case()
configure(rc text "${parent}" "${parent}/build"
          -DFETCHCONTENT_FULLY_DISCONNECTED=ON
          -DFETCHCONTENT_SOURCE_DIR_SPDLOG=${SPDLOG_SOURCE_DIR}
          -DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON=${NLOHMANN_JSON_SOURCE_DIR}
          -DFLYWHEEL_DAG_CLANG_TIDY=no-such-clang-tidy-for-flywheel-dag)
if(NOT rc EQUAL 0)
    record_failure("the root as a subproject" "the parent's configure failed (${rc}), and the root should ignore the option: ${text}")
else()
    gate_tests(tests problem "${parent}/build")
    if(NOT "${problem}" STREQUAL "")
        record_failure("the root as a subproject" "${problem}")
    else()
        listed_names(names "${tests}")
        if(NOT "${names}" STREQUAL "")
            string(REPLACE ";" ", " names "${names}")
            record_failure("the root as a subproject" "the parent's tree has clang_tidy_ tests, and should have none: ${names}")
        endif()
    endif()
endif()

get_property(cases GLOBAL PROPERTY CASES)
get_property(failed GLOBAL PROPERTY FAILED)
get_property(failures GLOBAL PROPERTY FAILURES)
if(failed GREATER 0)
    message(FATAL_ERROR "test_clang_tidy_wiring: ${failed} failure(s) over ${cases} cases:\n${failures}")
endif()
message(STATUS "test_clang_tidy_wiring: all ${cases} cases hold")
