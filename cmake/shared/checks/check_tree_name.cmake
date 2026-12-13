# check_tree_name.cmake — a project's root CMakeLists.txt guards its build trees: before project(), and at the top level only, it
# refuses a tree whose name claims another platform, one named for a sanitizer that it is not configured for, and one that recorded
# another platform, and it records the platform of a tree that it accepts.
#
# Run by a project's ctest as
#
#   cmake -DSOURCE_DIR=<dir> -DSCRATCH_DIR=<dir> -DGENERATOR=<name> -DRECORD=<cache-entry> -DKIND=<kind>
#         [-DSANITIZE_OPTION=<name>] [-DCONFIGURE_ARGS=<arg>;...] -P check_tree_name.cmake
#
# The guard is build_tools_guard_tree, of modules/build_tools_platform.cmake, whose rules build-tools' own tests hold over a table.
# This holds a root to its wiring, by configuring it. The root of SOURCE_DIR, the project's own, is configured into trees with names
# of their own below SCRATCH_DIR, each with the generator GENERATOR, then the arguments CONFIGURE_ARGS, and then the case's own
# arguments, which win where both set one entry, as a case's sanitizer mode does. CONFIGURE_ARGS are what the root needs to
# configure offline: its options, and its FETCHCONTENT_SOURCE_DIR_<NAME> entries. RECORD is the cache entry in which the root
# records the platform of a tree. KIND is the project's own kind of tree, as debug, and names the trees <KIND>-<os>-<arch>: a
# lower-case letter, then letters and digits, as the guard reads a kind, and no sanitizer's. SANITIZE_OPTION is the name of the
# project's option that holds its sanitizer mode; a project with no sanitizer mode leaves it out, and its guard then refuses a tree
# whose name claims this host's platform with a sanitizer's kind, as asan-<host>. RECORD and SANITIZE_OPTION are names: letters,
# digits and underscores. A parameter that is missing, empty or not of its form, and a SOURCE_DIR with no CMakeLists.txt, are
# refused, each named, with the usage, before any configure.
#
# The host's platform, <os>-<arch>, is read here, from CMAKE_HOST_SYSTEM_NAME and cmake_host_system_information(QUERY OS_PLATFORM),
# and not by the module that the root calls; the same OS on the other architecture is the lie. What it holds, each case in a tree
# of its own but where it configures a tree a second time:
#
#   - accepted: <KIND>-<host>, and the same tree configured again; build, which claims no platform; <host>, with no kind;
#     asanx-<host>, whose kind only starts like a sanitizer's; and with SANITIZE_OPTION, asan-<host>-gcc13 and <KIND>-<host>, each
#     configured with the option asan. Each configures, its cache names the project in CMAKE_PROJECT_NAME, and RECORD holds the
#     host's platform, INTERNAL;
#   - refused: scratch, whose CMakeCache.txt holds the lie in RECORD, INTERNAL, as a tree first configured on the other architecture
#     does, configured twice; <KIND>-<lie>; the lie, with no kind; <KIND>-<os>, with no architecture; and with SANITIZE_OPTION,
#     asan-<host> with no mode and with the option tsan, or without it, asan-<host>-gcc13, asan-<host> and tsan-<host>. Each
#     configure fails in its configure step, which CMake then ends with "Configuring incomplete, errors occurred!": one that fails
#     only at its generate step, as a root that returns before project() does with Ninja, is no refusal. Its output says the
#     guard's text of its problem; its cache names no project, for project() writes CMAKE_PROJECT_NAME there, with no language as
#     with one, so that the refusal is seen to come before project(), which leaves a refused tree with no compiler detected; and its
#     record is what it held before, none in a new tree. CMake saves the cache of a failed configure, so a root whose guard writes
#     or removes the record before its check refuses scratch once and accepts it the next time, and one that writes it there only
#     where the tree holds none leaves a record in a new tree that it refuses;
#   - a subproject: a parent with no language, which this writes, adds the root in a tree named <KIND>-<lie>, and configures, since
#     the guard runs at the top level only: a consumer's tree is the consumer's.
#
# A refusal's text is read with each run of white space as one space, since CMake wraps a long message. Every case runs, and each
# one that does not hold is named, with why, in one report. A run works in a new directory below SCRATCH_DIR, run-<random>, which
# goes when every case holds and stays, for a look at its trees, when one does not; each run first removes the run-* that earlier
# runs left there, and nothing else of SCRATCH_DIR. SCRATCH_DIR is a path, not a pattern: a [, ], * or ? in it stands for itself.
#
# SOURCE_DIR is a parameter so that a hand-made change can be made to a scratch copy of a project and must fail here.

cmake_minimum_required(VERSION 4.0)

string(CONCAT usage "usage: cmake -DSOURCE_DIR=<dir> -DSCRATCH_DIR=<dir> -DGENERATOR=<name> -DRECORD=<cache-entry> -DKIND=<kind> "
                    "[-DSANITIZE_OPTION=<name>] [-DCONFIGURE_ARGS=<arg>;...] -P check_tree_name.cmake")

# ── the parameters ───────────────────────────────────────────────────────────
set(problems "")
foreach(var IN ITEMS SOURCE_DIR SCRATCH_DIR GENERATOR RECORD KIND)
    if("${${var}}" STREQUAL "")
        string(APPEND problems "${var} is not set\n")
    endif()
endforeach()
if(NOT "${SOURCE_DIR}" STREQUAL "")
    get_filename_component(source "${SOURCE_DIR}" ABSOLUTE)
    if(NOT EXISTS "${source}/CMakeLists.txt")
        string(APPEND problems "SOURCE_DIR is '${SOURCE_DIR}', which holds no CMakeLists.txt: name the project's root\n")
    endif()
endif()
# RECORD is read from a cache by a regular expression, so a name is letters, digits and underscores, which need no escape.
set(name_regex "^[A-Za-z_][A-Za-z0-9_]*$")
if(NOT "${RECORD}" STREQUAL "" AND NOT "${RECORD}" MATCHES "${name_regex}")
    string(APPEND problems "RECORD is '${RECORD}', not the name of a cache entry: letters, digits and underscores\n")
endif()
if(DEFINED SANITIZE_OPTION)
    if("${SANITIZE_OPTION}" STREQUAL "")
        string(APPEND problems "SANITIZE_OPTION is empty: name the project's option that holds the sanitizer mode, or leave it "
                               "out where the project has none\n")
    elseif(NOT "${SANITIZE_OPTION}" MATCHES "${name_regex}")
        string(APPEND problems "SANITIZE_OPTION is '${SANITIZE_OPTION}', not the name of an option: letters, digits and "
                               "underscores\n")
    endif()
endif()
if(NOT "${KIND}" STREQUAL "")
    if(NOT "${KIND}" MATCHES "^[a-z][a-z0-9]*$")
        string(APPEND problems "KIND is '${KIND}', not a kind: a lower-case letter, then letters and digits, as debug\n")
    elseif("${KIND}" MATCHES "^(asan|tsan)$")
        string(APPEND problems "KIND is '${KIND}', a sanitizer's, whose tree the guard refuses without the mode: name the "
                               "project's own kind of tree, as debug\n")
    endif()
endif()
if(DEFINED CONFIGURE_ARGS AND "${CONFIGURE_ARGS}" STREQUAL "")
    string(APPEND problems "CONFIGURE_ARGS is empty: give the arguments that the root needs to configure offline, or leave it "
                           "out\n")
endif()
if(NOT problems STREQUAL "")
    message(FATAL_ERROR "${problems}${usage}")
endif()
get_filename_component(scratch_dir "${SCRATCH_DIR}" ABSOLUTE)

# ── the host, read here ──────────────────────────────────────────────────────
cmake_host_system_information(RESULT machine QUERY OS_PLATFORM)
string(TOLOWER "${machine}" arch)
if(arch STREQUAL "aarch64")
    set(arch arm64)
elseif(arch STREQUAL "amd64")
    set(arch x86_64)
endif()
if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
    set(os macos)
elseif(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
    set(os linux)
else()
    message(FATAL_ERROR "this host's system, ${CMAKE_HOST_SYSTEM_NAME}, is not one that build trees are named for (macos or "
                        "linux)")
endif()
if(arch STREQUAL "x86_64")
    set(other_arch arm64)
else()
    set(other_arch x86_64)
endif()
set(host "${os}-${arch}")
set(other "${os}-${other_arch}")

# ── the run ──────────────────────────────────────────────────────────────────
# A new name each run: on a container's bind mount of a host's files, a process that enters a directory removed and made again under
# the same name can fail to read its working directory. The earlier runs are found by a pattern, in which each [, ], * and ? of
# SCRATCH_DIR is put in brackets, where file(GLOB) matches it as itself.
string(REGEX REPLACE "([][*?])" "[\\1]" scratch_pattern "${scratch_dir}")
file(GLOB earlier LIST_DIRECTORIES true "${scratch_pattern}/run-*")
foreach(dir IN LISTS earlier)
    file(REMOVE_RECURSE "${dir}")
endforeach()
string(RANDOM LENGTH 8 ALPHABET abcdefghijklmnopqrstuvwxyz0123456789 suffix)
set(run "${scratch_dir}/run-${suffix}")
file(MAKE_DIRECTORY "${run}")

set(cases 0)
set(failed 0)
set(failures "")

# cache_lines(<out> <tree> <regex>): the lines of <tree>'s CMakeCache.txt that match <regex>, or empty where it has none.
function(cache_lines out tree regex)
    set(found "")
    if(EXISTS "${tree}/CMakeCache.txt")
        file(STRINGS "${tree}/CMakeCache.txt" found REGEX "${regex}")
    endif()
    set(${out} "${found}" PARENT_SCOPE)
endfunction()

# configure(<tree> <source> [<argument>...]): configures <source> into <tree> with GENERATOR, CONFIGURE_ARGS and then the arguments,
# each passed as one. Sets r_rc, the exit status; r_text, the output and the error output with each run of white space as one space;
# r_before and r_record, the cache's lines for RECORD before the configure and after it; and r_project, TRUE where the cache names a
# project in CMAKE_PROJECT_NAME.
function(configure tree source)
    cache_lines(before "${tree}" "^${RECORD}:")
    execute_process(COMMAND "${CMAKE_COMMAND}" -G "${GENERATOR}" -S "${source}" -B "${tree}" ${CONFIGURE_ARGS} ${ARGN}
        RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
    string(REGEX REPLACE "[ \t\r\n]+" " " text "${out} ${err}")
    cache_lines(record "${tree}" "^${RECORD}:")
    cache_lines(names "${tree}" "^CMAKE_PROJECT_NAME:")
    set(project FALSE)
    if(NOT "${names}" STREQUAL "")
        set(project TRUE)
    endif()
    set(r_rc "${rc}" PARENT_SCOPE)
    set(r_text "${text}" PARENT_SCOPE)
    set(r_before "${before}" PARENT_SCOPE)
    set(r_record "${record}" PARENT_SCOPE)
    set(r_project ${project} PARENT_SCOPE)
endfunction()

# close_case(): ends a case of the function that calls it, whose reasons, lines that each name the case and say why it does not
# hold, are in reasons: counts the case, and a failed one, and adds the reasons to the report, in the scope that called the
# function.
macro(close_case)
    math(EXPR cases "${cases} + 1")
    if(NOT "${reasons}" STREQUAL "")
        math(EXPR failed "${failed} + 1")
        string(APPEND failures "${reasons}")
    endif()
    set(cases ${cases} PARENT_SCOPE)
    set(failed ${failed} PARENT_SCOPE)
    set(failures "${failures}" PARENT_SCOPE)
endmacro()

# accepted(<label> <tree> [<argument>...]): the root configures into <tree>, its cache names the project, and RECORD holds the
# host's platform, INTERNAL.
function(accepted label tree)
    configure("${tree}" "${source}" ${ARGN})
    set(reasons "")
    set(want "${RECORD}:INTERNAL=${host}")
    if(NOT r_rc EQUAL 0)
        string(APPEND reasons "  ${label}: the configure failed (${r_rc}): ${r_text}\n")
    else()
        if(NOT r_project)
            string(APPEND reasons "  ${label}: its cache names no project in CMAKE_PROJECT_NAME, so project() did not run\n")
        endif()
        if("${r_record}" STREQUAL "")
            string(APPEND reasons "  ${label}: the cache holds no ${RECORD}, want ${want}: the guard records the platform of a "
                                  "tree that it accepts\n")
        elseif(NOT "${r_record}" STREQUAL "${want}")
            string(APPEND reasons "  ${label}: the cache holds '${r_record}', want '${want}'\n")
        endif()
    endif()
    close_case()
endfunction()

# refused(<label> <tree> <text> [<argument>...]): the root refuses <tree> in the configure step, saying <text>, before project(),
# and leaves RECORD as the tree held it.
function(refused label tree text)
    configure("${tree}" "${source}" ${ARGN})
    set(reasons "")
    # CMake ends a configure step that fails with this line. A configure that fails after that step passed, at its generate step,
    # does not say it: with Ninja, a root that returns before project() fails there, for the generator finds its tool in project().
    string(FIND "${r_text}" "Configuring incomplete, errors occurred!" incomplete)
    if(r_rc EQUAL 0)
        string(APPEND reasons "  ${label}: the configure passed, and the guard must refuse the tree\n")
    elseif(incomplete EQUAL -1)
        string(APPEND reasons "  ${label}: the configure failed (${r_rc}), but not in its configure step, and the guard must "
                              "refuse the tree there, where CMake then says 'Configuring incomplete, errors occurred!': "
                              "${r_text}\n")
    else()
        string(FIND "${r_text}" "${text}" at)
        if(at EQUAL -1)
            string(APPEND reasons "  ${label}: the refusal does not say '${text}': ${r_text}\n")
        endif()
        if(r_project)
            string(APPEND reasons "  ${label}: refused after project(), for its cache names the project in CMAKE_PROJECT_NAME: the "
                                  "guard runs before project(), so that a refused tree is left with no compiler detected\n")
        endif()
        if(NOT "${r_record}" STREQUAL "${r_before}")
            set(held "no ${RECORD}")
            if(NOT "${r_before}" STREQUAL "")
                set(held "'${r_before}'")
            endif()
            set(left "no ${RECORD}")
            if(NOT "${r_record}" STREQUAL "")
                set(left "'${r_record}'")
            endif()
            string(APPEND reasons "  ${label}: the refused configure left ${left} in the cache, which held ${held}: CMake "
                                  "saves the cache of a failed configure, so a refused tree keeps its record, or the next "
                                  "configure reads another\n")
        endif()
    endif()
    close_case()
endfunction()

# subproject(<label> <tree>): the parent that adds the root, below, configures into <tree>.
function(subproject label tree)
    configure("${tree}" "${run}/parent")
    set(reasons "")
    if(NOT r_rc EQUAL 0)
        string(APPEND reasons "  ${label}: the configure failed (${r_rc}): ${r_text}\n")
    endif()
    close_case()
endfunction()

# ── accepted ─────────────────────────────────────────────────────────────────
accepted("${KIND}-${host} configures and records the platform" "${run}/1/${KIND}-${host}")
accepted("${KIND}-${host} configures again and keeps its record" "${run}/1/${KIND}-${host}")
accepted("build, which claims no platform, configures and records the platform" "${run}/3/build")
accepted("${host}, with no kind, configures and records the platform" "${run}/4/${host}")
if(DEFINED SANITIZE_OPTION)
    # A sanitizer tree configured for the mode in its name, and a sanitizer in a tree that is not named for one.
    accepted("asan-${host}-gcc13 with ${SANITIZE_OPTION}=asan configures and records the platform" "${run}/5/asan-${host}-gcc13"
             "-D${SANITIZE_OPTION}=asan")
    accepted("${KIND}-${host} with ${SANITIZE_OPTION}=asan configures and records the platform" "${run}/6/${KIND}-${host}"
             "-D${SANITIZE_OPTION}=asan")
endif()
accepted("asanx-${host}, whose kind only starts like a sanitizer's, configures and records the platform" "${run}/7/asanx-${host}")

# ── refused ──────────────────────────────────────────────────────────────────
# A tree that recorded the lie, whose name claims nothing: its cache holds the record that a first configure on the other
# architecture writes. It is configured twice, the second time over the cache that the first refusal saved.
file(WRITE "${run}/8/scratch/CMakeCache.txt" "${RECORD}:INTERNAL=${other}\n")
set(recorded "\"scratch\" was first configured on ${other}, but this host is ${host}")
refused("scratch, which recorded ${other}, is refused and keeps its record" "${run}/8/scratch" "${recorded}")
refused("scratch, refused once, is refused again and keeps its record" "${run}/8/scratch" "${recorded}")
refused("${KIND}-${other} is refused" "${run}/9/${KIND}-${other}" "\"${KIND}-${other}\" is for ${other}, but this host is ${host}")
refused("${other}, with no kind, is refused" "${run}/10/${other}" "\"${other}\" is for ${other}, but this host is ${host}")
refused("${KIND}-${os}, with no architecture, is refused" "${run}/11/${KIND}-${os}"
        "\"${KIND}-${os}\" is for ${os}, but this host is ${host}")
if(DEFINED SANITIZE_OPTION)
    # The text names the tree, the sanitizer of its name and the mode that the configure is given.
    set(named "is named for the asan sanitizer, but ${SANITIZE_OPTION} is")
    refused("asan-${host} with no ${SANITIZE_OPTION} is refused" "${run}/12/asan-${host}" "\"asan-${host}\" ${named} 'OFF'")
    refused("asan-${host} with ${SANITIZE_OPTION}=tsan is refused" "${run}/13/asan-${host}" "\"asan-${host}\" ${named} 'tsan'"
            "-D${SANITIZE_OPTION}=tsan")
else()
    # The project has no sanitizer mode, so every tree named for a sanitizer is refused, whatever follows the platform.
    set(none "for the project has no sanitizer mode")
    set(no_mode "sanitizer, but this project has no sanitizer mode")
    refused("asan-${host}-gcc13 is refused, ${none}" "${run}/5/asan-${host}-gcc13"
            "\"asan-${host}-gcc13\" is named for the asan ${no_mode}")
    refused("asan-${host} is refused, ${none}" "${run}/12/asan-${host}" "\"asan-${host}\" is named for the asan ${no_mode}")
    refused("tsan-${host} is refused, ${none}" "${run}/13/tsan-${host}" "\"tsan-${host}\" is named for the tsan ${no_mode}")
endif()

# ── a subproject ─────────────────────────────────────────────────────────────
# The parent adds the root as a consumer does, in a tree whose name claims the lie: a guard that ran there would refuse it.
file(WRITE "${run}/parent/CMakeLists.txt"
     "cmake_minimum_required(VERSION 4.0)\n"
     "project(parent LANGUAGES NONE)\n"
     "add_subdirectory([==[${source}]==] root)\n")
subproject("the root, added by a parent in ${KIND}-${other}, configures: the guard runs at the top level only"
           "${run}/14/${KIND}-${other}")

# ── the verdict ──────────────────────────────────────────────────────────────
if(failed GREATER 0)
    set(call "RECORD ${RECORD}")
    if(DEFINED SANITIZE_OPTION)
        string(APPEND call " SANITIZE \"\${${SANITIZE_OPTION}}\" SANITIZE_OPTION ${SANITIZE_OPTION}")
    endif()
    message(FATAL_ERROR "the build-tree guard of ${source}: ${failed} of ${cases} cases do not hold (host ${host}, lie ${other}):\n"
                        "${failures}"
                        "A root that keeps the rules calls build_tools_guard_tree(${call}), of modules/build_tools_platform.cmake, "
                        "before project() and where it is the top-level project. The trees are in ${run}.")
endif()
file(REMOVE_RECURSE "${run}")
message(STATUS "tree name: all ${cases} cases hold for ${source} (host ${host}, lie ${other})")
