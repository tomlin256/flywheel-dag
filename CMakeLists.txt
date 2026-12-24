# flywheel-dag — a header-only C++23 reactive DAG computation engine.
#
# Consume it with FetchContent (or add_subdirectory) and link flywheel::dag:
#
#   FetchContent_Declare(flywheel_dag
#     GIT_REPOSITORY https://github.com/tomlin256/flywheel-dag.git
#     GIT_TAG        v1.7.0)
#   FetchContent_MakeAvailable(flywheel_dag)
#   target_link_libraries(my_app PRIVATE flywheel::dag)
#
# or install it (cmake --install <build> --prefix <prefix>) and find it. The
# consumer then provides spdlog and nlohmann/json itself:
#
#   find_package(flywheel_dag 1 CONFIG REQUIRED)
#   target_link_libraries(my_app PRIVATE flywheel::dag)
#
# 4.0 is the floor: this project is CMake 4. It is a plain
# minimum, not a <min>...<max> range: a range flips every policy up to <max> to
# NEW, which needs its own audit. Every policy up to 4.0 is NEW here, including
# CMP0156 (a static library is listed once on a link line where the linker allows
# it, so Apple's ld stops warning "ignoring duplicate libraries" on every relink)
# and CMP0179 (the first occurrence is the one kept). test_cmake_floor holds every
# other minimum in the tree, and the README, to this one.
cmake_minimum_required(VERSION 4.0)

# ─────────────────────────────────────────────────────────────────────────────
# Top-level or subproject.
#
# Tests, examples, benchmarks, install rules and every build-wide setting below
# apply only when this is the top-level project. A consumer's build settings are
# its own: it never inherits the engine's test targets or googletest, and the
# engine lands in its install prefix only if it sets FLYWHEEL_DAG_INSTALL. It is
# decided before project(), because the build-tree guard below applies to the top
# level only.
# ─────────────────────────────────────────────────────────────────────────────
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(_flywheel_dag_top_level ON)
else()
    set(_flywheel_dag_top_level OFF)
endif()

# ─────────────────────────────────────────────────────────────────────────────
# Which platform is this build tree for?
#
# A build tree belongs to one OS and one architecture, and a checkout that is
# built on macOS and in a Linux container needs a tree for each:
# build/<kind>-<os>-<arch>, which CMakePresets.json spells out. The guard is
# build_tools_guard_tree, of cmake/shared/modules/build_tools_platform.cmake, a
# copy of build-tools, where it is tested; its header has the rules and the
# reasons. It refuses a tree whose name claims another platform, a tree named
# for a sanitizer (asan-..., tsan-...) that is not configured for it, and a tree
# that was first configured on another platform, and records the platform of a
# tree that it accepts in FLYWHEEL_DAG_TREE_PLATFORM.
#
# It runs before project(), so that a refused tree is left with no compiler
# detected, and a checkout without its copy of build-tools stops here. It reads
# FLYWHEEL_DAG_SANITIZE from the cache, where the command line, a preset or an
# earlier configure has put it, because the option is declared further down.
# The top level only: a consumer's tree is the consumer's. test_tree_name holds
# this wiring.
# ─────────────────────────────────────────────────────────────────────────────
if(_flywheel_dag_top_level)
    include(${CMAKE_CURRENT_LIST_DIR}/cmake/shared/modules/build_tools_platform.cmake)
    build_tools_guard_tree(RECORD FLYWHEEL_DAG_TREE_PLATFORM
                           SANITIZE "${FLYWHEEL_DAG_SANITIZE}" SANITIZE_OPTION FLYWHEEL_DAG_SANITIZE)
endif()

project(FLYWHEEL_DAG VERSION 1.7.0 LANGUAGES CXX)

# Export compile_commands.json for clangd and other tooling.
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(FLYWHEEL_DAG_BUILD_TESTS      "Build the engine's tests"                           ${_flywheel_dag_top_level})
option(FLYWHEEL_DAG_BUILD_EXAMPLES   "Build the examples"                                 ${_flywheel_dag_top_level})
option(FLYWHEEL_DAG_BUILD_BENCHMARKS "Add the benchmarks, which build on demand"          ${_flywheel_dag_top_level})
option(FLYWHEEL_DAG_INSTALL          "Generate the install rules and the package config" ${_flywheel_dag_top_level})

# clang-tidy as a gate, registered at the end of this file. FLYWHEEL_DAG_CLANG_TIDY names the tool that holds this project's own
# sources to .clang-tidy: a command on PATH, or a path. Empty, the default, leaves the clang_tidy_ tests out, and no other value
# does: OFF, a true value, a tool that this host cannot run, a tool under a generator that writes no compile database of one
# configuration (a Makefiles generator and Ninja do), and a tool with the tests off, since the clang_tidy_ tests are registered with
# the tests, are each an error here, never a gate that is silently absent. FLYWHEEL_DAG_CLANG_TIDY_ARGS is a list of extra arguments
# for every run. The gate is build_tools_get_clang_tidy and build_tools_add_clang_tidy_tests, of
# cmake/shared/modules/build_tools_clang_tidy.cmake, a copy of build-tools, where they are tested; its header has the rules. The tool
# is resolved here, at the top level and before the first fetch, so that a refusal needs no network; a subproject never reads the
# option. _flywheel_dag_llvm_major is the tool's LLVM major, the one place in CMake that writes it: clang_tidy_version holds the tool
# to it, and test_ci_clang_tidy the workflow's LLVM_MAJOR. test_clang_tidy_wiring holds the refusals and the subproject.
set(FLYWHEEL_DAG_CLANG_TIDY "" CACHE STRING
    "clang-tidy command that holds the project's sources to .clang-tidy; empty leaves the clang_tidy_ tests out")
set(FLYWHEEL_DAG_CLANG_TIDY_ARGS "" CACHE STRING "Extra arguments for every clang-tidy run, a list")
set(FLYWHEEL_DAG_INCLUDE_CLEANER "" CACHE STRING "clang-include-cleaner command; empty leaves its tests out")
set(_flywheel_dag_llvm_major 23)
set(_flywheel_dag_clang_tidy "")
if(_flywheel_dag_top_level)
    include(${CMAKE_CURRENT_LIST_DIR}/cmake/shared/modules/build_tools_clang_tidy.cmake)
    build_tools_get_clang_tidy(_flywheel_dag_clang_tidy REQUESTED "${FLYWHEEL_DAG_CLANG_TIDY}" GENERATOR "${CMAKE_GENERATOR}"
                               OPTION_NAME FLYWHEEL_DAG_CLANG_TIDY)
    if(NOT "${_flywheel_dag_clang_tidy}" STREQUAL "" AND NOT FLYWHEEL_DAG_BUILD_TESTS)
        message(FATAL_ERROR "FLYWHEEL_DAG_CLANG_TIDY is set, and the clang_tidy_ tests are registered with the "
                            "tests: turn FLYWHEEL_DAG_BUILD_TESTS on")
    endif()
    if(NOT "${FLYWHEEL_DAG_INCLUDE_CLEANER}" STREQUAL "" AND NOT FLYWHEEL_DAG_BUILD_TESTS)
        message(FATAL_ERROR "FLYWHEEL_DAG_INCLUDE_CLEANER is set: turn FLYWHEEL_DAG_BUILD_TESTS on")
    endif()
endif()

if(_flywheel_dag_top_level)
    # RelWithDebInfo (-O2 -g -DNDEBUG) unless a build type was asked for: an
    # unset build type means no optimisation at all, which misrepresents every
    # allocation and timing the tests and examples exercise. An explicit
    # -DCMAKE_BUILD_TYPE=... is never overridden.
    get_property(_flywheel_dag_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
    if(NOT _flywheel_dag_multi_config AND NOT CMAKE_BUILD_TYPE)
        set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING
            "Build type (Debug|Release|RelWithDebInfo|MinSizeRel)" FORCE)
        message(STATUS "flywheel-dag: CMAKE_BUILD_TYPE not set — defaulting to RelWithDebInfo")
    endif()

    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
endif()

# ─────────────────────────────────────────────────────────────────────────────
# Sanitizers (top level only, opt-in).
#
#   -DFLYWHEEL_DAG_SANITIZE=asan    AddressSanitizer + UndefinedBehaviorSanitizer
#   -DFLYWHEEL_DAG_SANITIZE=tsan    ThreadSanitizer
#
# The default, OFF, changes nothing. Any other value is a configure error that lists the modes. build_tools_get_sanitizer_flags, of
# cmake/shared/modules/build_tools_sanitizers.cmake, a copy of build-tools, where it is tested, has the options of each mode and the
# reasons for them. The options reach every target of the tree, so a tree is one mode or none.
#
# The mode is read and checked here, before anything is fetched, so a mistyped value stops the configure at once. The options are
# given to the targets after the last add_subdirectory ("Options for targets" below), the fetched dependencies' included, because
# ThreadSanitizer needs the dependencies instrumented too. A subproject ignores the option: the engine is header-only, a consumer
# instruments its own targets, and an option that instrumented the engine's fetched spdlog alone would be partial instrumentation.
# Nothing goes on flywheel_dag's INTERFACE or in CMAKE_CXX_FLAGS. test_sanitize_option holds all of this.
# ─────────────────────────────────────────────────────────────────────────────
if(_flywheel_dag_top_level)
    include(${CMAKE_CURRENT_LIST_DIR}/cmake/shared/modules/build_tools_sanitizers.cmake)
    set(FLYWHEEL_DAG_SANITIZE "OFF" CACHE STRING "Sanitizer: OFF, asan (address + undefined) or tsan (thread)")
    set_property(CACHE FLYWHEEL_DAG_SANITIZE PROPERTY STRINGS OFF asan tsan)
    build_tools_get_sanitizer_flags(_flywheel_dag_sanitize_compile _flywheel_dag_sanitize_link "${FLYWHEEL_DAG_SANITIZE}"
                                    OPTION_NAME FLYWHEEL_DAG_SANITIZE)
    if(_flywheel_dag_sanitize_compile)
        message(STATUS "flywheel-dag: sanitizer '${FLYWHEEL_DAG_SANITIZE}' (${_flywheel_dag_sanitize_link})")
    endif()
endif()

# ─────────────────────────────────────────────────────────────────────────────
# Dependencies: spdlog and nlohmann/json, and googletest for the tests.
#
# A parent that already provides a target (find_package, or its own
# FetchContent) is used as-is. A parent that declares the same FetchContent name
# first wins that way too, so a build holds one copy of each.
#
# Each is fetched small. spdlog and googletest are shallow clones of their tags.
# nlohmann/json is json.tar.xz, the archive that its release publishes for this:
# the headers and the CMake files, pinned by its SHA-256. CMake's shallow clone
# fetches the tip of every branch and tag, and for that repository the tips are
# hundreds of megabytes. A move to another version of it changes the URL and the
# hash together. test_fetch_declarations holds every declaration in the checkout
# to one of the two forms.
# ─────────────────────────────────────────────────────────────────────────────
# CMake 4.5 reports an include path that a whole directory shares, which googletest sets in two of its CMakeLists.txt files, as a
# non-target-directive, and -Werror=author makes that an error. A dependency is not ours to change, so what this project fetches
# reports it as a warning, and its own files still get the error. A macro runs with the diagnostics that were in force where it was
# defined, and FetchContent_MakeAvailable adds a subdirectory through macros that include(FetchContent) defines, so the demotion is in
# force for that include and not for the later call. The module has no include guard, so an include in a subproject would define the
# macros again for its parent's later calls, with the demotion: only the top level demotes. Before 4.5 the category does not exist.
# test_strict_configure holds all of this.
if(_flywheel_dag_top_level AND NOT CMAKE_VERSION VERSION_LESS 4.5)
    block(SCOPE_FOR DIAGNOSTICS)
        cmake_diagnostic(DEMOTE CMD_NON_TARGET_DIRECTIVE WARN)
        include(FetchContent)
    endblock()
else()
    include(FetchContent)
endif()

if(NOT TARGET spdlog::spdlog)
    FetchContent_Declare(
      spdlog
      GIT_REPOSITORY https://github.com/gabime/spdlog.git
      GIT_TAG        v1.17.0
      GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(spdlog)
endif()

if(NOT TARGET nlohmann_json::nlohmann_json)
    FetchContent_Declare(
      nlohmann_json
      URL      https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
      URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa
    )
    FetchContent_MakeAvailable(nlohmann_json)
endif()

if(FLYWHEEL_DAG_BUILD_TESTS)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    FetchContent_Declare(
      googletest
      GIT_REPOSITORY https://github.com/google/googletest.git
      GIT_TAG        v1.18.0
      GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(googletest)
endif()

# ─────────────────────────────────────────────────────────────────────────────
# The engine. flywheel_dag is the real target; consumers link the alias,
# flywheel::dag (an ALIAS cannot be the subject of target_* commands). The
# install exports it under the same name: EXPORT_NAME dag, in the flywheel::
# namespace.
#
# The include path and the dependencies are $<BUILD_INTERFACE:...>, which is
# its content in a build tree and empty in the export. The export cannot name
# the dependencies: the copies this build fetched are its own targets, in no
# export set. The package config links the copies the consumer has instead
# (cmake/flywheel_dagConfig.cmake.in).
# ─────────────────────────────────────────────────────────────────────────────
add_library(flywheel_dag INTERFACE)
add_library(flywheel::dag ALIAS flywheel_dag)
target_include_directories(flywheel_dag INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(flywheel_dag INTERFACE
    $<BUILD_INTERFACE:spdlog::spdlog>
    $<BUILD_INTERFACE:nlohmann_json::nlohmann_json>)
# C++23 is the engine's floor. This usage requirement raises a
# consumer's target to it, whether the consumer adds the engine as a subproject or
# finds the installed package. A standard the consumer sets higher is left alone.
# The headers refuse a lower one (dag.hpp), so tests/consumer fails to compile if
# this line stops reaching a consumer.
target_compile_features(flywheel_dag INTERFACE cxx_std_23)
set_target_properties(flywheel_dag PROPERTIES EXPORT_NAME dag)

# ─────────────────────────────────────────────────────────────────────────────
# Install: the engine alone, meaning its headers, a find_package(flywheel_dag)
# config and the LICENSE file. Every installed file exists once configure
# finishes, so nothing needs building first. spdlog and nlohmann/json are not
# installed: a consumer provides them, as installed packages or through its own
# FetchContent before find_package. test_install checks the installed set.
# ─────────────────────────────────────────────────────────────────────────────
if(FLYWHEEL_DAG_INSTALL)
    include(GNUInstallDirs)
    include(CMakePackageConfigHelpers)

    # share/, not lib/: a header-only package does not depend on the architecture.
    set(_flywheel_dag_config_dir ${CMAKE_INSTALL_DATADIR}/cmake/flywheel_dag)

    install(TARGETS flywheel_dag EXPORT flywheel_dagTargets
            INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
    # Headers only, so an editor backup or a .DS_Store is never installed.
    install(DIRECTORY include/flywheel DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
            FILES_MATCHING PATTERN "*.hpp" PATTERN "*.inl")
    install(EXPORT flywheel_dagTargets NAMESPACE flywheel::
            DESTINATION ${_flywheel_dag_config_dir})

    configure_package_config_file(cmake/flywheel_dagConfig.cmake.in
        ${CMAKE_CURRENT_BINARY_DIR}/flywheel_dagConfig.cmake
        INSTALL_DESTINATION ${_flywheel_dag_config_dir})
    # A major release may break the API, so a request for 1 accepts any 1.y.z and
    # nothing else, and a request for 0.3 is refused: that release predates C++23
    # and CMake 4. test_package_version holds the table.
    # ARCH_INDEPENDENT: headers do not care what pointer size the consumer has.
    write_basic_package_version_file(
        ${CMAKE_CURRENT_BINARY_DIR}/flywheel_dagConfigVersion.cmake
        COMPATIBILITY SameMajorVersion ARCH_INDEPENDENT)
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/flywheel_dagConfig.cmake
                  ${CMAKE_CURRENT_BINARY_DIR}/flywheel_dagConfigVersion.cmake
            DESTINATION ${_flywheel_dag_config_dir})

    # Every header's banner points to this file.
    install(FILES LICENSE DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/flywheel_dag)
endif()

# ─────────────────────────────────────────────────────────────────────────────
# Tests, examples and benchmarks (top-level by default).
# ─────────────────────────────────────────────────────────────────────────────
if(_flywheel_dag_top_level)
    # This project's own targets build with -Wall -Wextra -Wpedantic, and any
    # use of a [[deprecated]] API is an error. Those targets are the tests, the
    # example and the benchmark: they are what compile the engine's headers.
    # The list is build_tools_get_warning_flags', of
    # cmake/shared/modules/build_tools_warnings.cmake, a copy of build-tools,
    # where it is tested; its header has the flags, their order and the
    # reasons. It gives them to GCC, Clang and Apple's Clang alone (the ids GNU,
    # Clang and AppleClang, each matched whole), and a compiler that CMake
    # cannot identify stops the configure there. The flags are given to the
    # targets of tests/, examples/ and benchmarks/ alone ("Options for targets"
    # below), so third-party sources are unaffected. Nothing goes on
    # flywheel_dag's INTERFACE, and a subproject sets none of this, so a
    # consumer's flags stay its own. test_warning_flags and
    # test_consumer_subproject hold both halves.
    #
    # FLYWHEEL_DAG_WARNINGS_AS_ERRORS makes every warning an error, and it is on
    # by default, so that every build is as strict as CI's and no workflow has
    # to ask. -DFLYWHEEL_DAG_WARNINGS_AS_ERRORS=OFF relaxes a tree whose compiler
    # has a warning that the code does not answer yet. An option is cached, so a
    # tree keeps the value it was made with: a configure with the option off
    # says so, and cmake -UFLYWHEEL_DAG_WARNINGS_AS_ERRORS returns a tree to the
    # default. test_warning_option holds the default, the line, and that the
    # option reaches neither a dependency nor a consumer; test_workflow_options
    # holds that no workflow names it, and that a run of GitHub Actions has it
    # on.
    include(${CMAKE_CURRENT_LIST_DIR}/cmake/shared/modules/build_tools_warnings.cmake)
    option(FLYWHEEL_DAG_WARNINGS_AS_ERRORS
           "Make every compiler warning an error in this project's own targets" ON)
    build_tools_get_warning_flags(_flywheel_dag_warning_flags "${CMAKE_CXX_COMPILER_ID}"
                                  "${FLYWHEEL_DAG_WARNINGS_AS_ERRORS}")
    if(NOT FLYWHEEL_DAG_WARNINGS_AS_ERRORS)
        message(STATUS "flywheel-dag: warnings are not errors in this tree (FLYWHEEL_DAG_WARNINGS_AS_ERRORS is OFF)")
    endif()
endif()

if(FLYWHEEL_DAG_BUILD_TESTS)
    # include(CTest), not a bare enable_testing(): it writes the
    # DartConfiguration.tcl that gives every test a default TIMEOUT, so one hung
    # test cannot run until something outside kills it.
    set(DART_TESTING_TIMEOUT 120 CACHE STRING "Default per-test timeout (seconds)")
    include(CTest)
    add_subdirectory(tests)
endif()

if(FLYWHEEL_DAG_BUILD_EXAMPLES)
    add_subdirectory(examples)
endif()

if(FLYWHEEL_DAG_BUILD_BENCHMARKS)
    add_subdirectory(benchmarks)
endif()

# ─────────────────────────────────────────────────────────────────────────────
# Options for targets (top level only).
#
# The sanitizer options and the warning flags are given to targets, not to the directory: add_compile_options() and
# add_link_options() are non-target directives, which CMake 4.5 reports and a strict configure refuses. One function visits the
# finished tree: build_tools_add_target_options, of cmake/shared/, a copy of build-tools, where it is tested. So this sits after
# the last add_subdirectory, and a target made below it has none of the options: test_warning_flags and test_sanitizer_coverage fail
# on its units. The sanitizer options go to every target of the tree, the fetched dependencies' included, and the warning flags to
# the targets of tests/, examples/ and benchmarks/ alone, and to no dependency that one of them fetches. test_sanitize_option and
# test_warning_option hold the two uses.
# ─────────────────────────────────────────────────────────────────────────────
if(_flywheel_dag_top_level)
    include(${CMAKE_CURRENT_LIST_DIR}/cmake/shared/modules/build_tools_target_options.cmake)
    if(_flywheel_dag_sanitize_compile)
        build_tools_add_target_options(COMPILE ${_flywheel_dag_sanitize_compile} LINK ${_flywheel_dag_sanitize_link})
    endif()
    if(_flywheel_dag_warning_flags)
        build_tools_add_target_options(IN tests examples benchmarks COMPILE ${_flywheel_dag_warning_flags})
    endif()
endif()

# ─────────────────────────────────────────────────────────────────────────────
# The clang-tidy gate. Its units are the sources of the targets made above:
# the tests', the examples' and the benchmarks'. So it is registered here,
# after the last add_subdirectory, and a target made below this line is a unit
# that nothing registered (clang_tidy_units fails on it, and
# test_clang_tidy_config on a call before an add_subdirectory).
# build_tools_add_clang_tidy_tests, of the copy, registers a test for each unit,
# named by its path (tests/test_dag.cpp is clang_tidy_tests_test_dag), and the
# six that show the gate bites; the own header's canary goes below include/ at
# flywheel, the engine's headers' directory. The sanitizer canaries, in
# tests/sanitizer_canary, are left out: their defects are deliberate. The call
# is made where the tests are on, since the gate's tests are registered with
# them (a tool with the tests off is refused above) and EXCLUDE must name a
# directory that exists; with an empty tool it registers nothing and still
# checks the call. clang_tidy_headers_alone is this project's own: it compiles
# each of the engine's headers alone, with a unit's arguments, which ARGS_OUT
# gives, and the include directories of the two libraries they include.
# test_clang_tidy_wiring holds this wiring, and test_strict_configure configures
# a copy of this file with the tests off and no tests/ directory to read.
# ─────────────────────────────────────────────────────────────────────────────
if(_flywheel_dag_top_level AND FLYWHEEL_DAG_BUILD_TESTS)
    build_tools_add_clang_tidy_tests(TOOL "${_flywheel_dag_clang_tidy}" MAJOR ${_flywheel_dag_llvm_major}
                                     OWN_HEADER_DIR flywheel ARGS ${FLYWHEEL_DAG_CLANG_TIDY_ARGS}
                                     EXCLUDE tests/sanitizer_canary RESERVE clang_tidy_headers_alone
                                     ARGS_OUT _flywheel_dag_clang_tidy_args)
    if(NOT "${_flywheel_dag_clang_tidy}" STREQUAL "")
        # The arguments and the directories go to the script bar-separated, one argument each. On an Apple host the script is told
        # the tool's major, and stops unless the units met the libc++ of that LLVM: the SDK's is another, and may hide what this is
        # for.
        string(REPLACE ";" "|" _flywheel_dag_alone_args "${_flywheel_dag_clang_tidy_args}")
        set(_flywheel_dag_alone_library "")
        if(APPLE)
            set(_flywheel_dag_alone_library -DLIBCXX_MAJOR=${_flywheel_dag_llvm_major})
        endif()
        add_test(NAME clang_tidy_headers_alone
            COMMAND ${CMAKE_COMMAND} -DCLANG_TIDY=${_flywheel_dag_clang_tidy} "-DCLANG_TIDY_ARGS=${_flywheel_dag_alone_args}"
                    -DINCLUDE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/include
                    "-DDEPENDENCY_INCLUDE_DIRS=${spdlog_SOURCE_DIR}/include|${nlohmann_json_SOURCE_DIR}/include"
                    -DWORK_DIR=${PROJECT_BINARY_DIR}/clang_tidy_headers_alone ${_flywheel_dag_alone_library}
                    -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_headers_alone.cmake)
    endif()
    if(NOT "${FLYWHEEL_DAG_INCLUDE_CLEANER}" STREQUAL "")
        set(_flywheel_dag_cleaner_args
            -DTOOL=${FLYWHEEL_DAG_INCLUDE_CLEANER} -DMAJOR=${_flywheel_dag_llvm_major}
            -DINCLUDE_DIR=${CMAKE_CURRENT_SOURCE_DIR}/include
            "-DDEPENDENCY_INCLUDE_DIRS=${spdlog_SOURCE_DIR}/include|${nlohmann_json_SOURCE_DIR}/include")
        add_test(NAME clang_tidy_include_cleaner
            COMMAND ${CMAKE_COMMAND} ${_flywheel_dag_cleaner_args} -DWORK_DIR=${PROJECT_BINARY_DIR}/include_cleaner
                    -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_include_cleaner.cmake)
        set_tests_properties(clang_tidy_include_cleaner PROPERTIES TIMEOUT 600)
        add_test(NAME clang_tidy_include_cleaner_canary
            COMMAND ${CMAKE_COMMAND} -DTOOL=${FLYWHEEL_DAG_INCLUDE_CLEANER} -DMAJOR=${_flywheel_dag_llvm_major}
                    -DSCRIPT=${CMAKE_CURRENT_SOURCE_DIR}/tests/check_include_cleaner.cmake
                    -DWORK_DIR=${PROJECT_BINARY_DIR}/include_cleaner_canary
                    -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/check_include_cleaner_canary.cmake)
    endif()
endif()
