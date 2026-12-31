# One executable per suite; each defines its own main().
set(FLYWHEEL_DAG_TESTS
  test_aad_dual
  test_aad_forward
  test_aad_gradient_node
  test_aad_node
  test_aad_partials
  test_aad_reverse
  test_aad_tangent_node
  test_aad_temporal_tangent
  test_aad_tape
  test_aad_timeseries
  test_allocation_counter
  test_clean_inputs
  test_compute_module
  test_dag
  test_dag_async
  test_dag_graph
  test_dag_memoize
  test_dag_ops
  test_dag_reduce
  test_dag_reduce_choice
  test_dag_reduce_roots
  test_dag_reduce_timeseries
  test_dag_replay
  test_dag_state_store
  test_dag_thread_fence
  test_dag_traversal
  test_engine_state
  test_engine_stateful_discovery
  test_json_state_store
  test_lazy_invalidation
  test_log_capture
  test_reduction_node
  test_remote_engines
  test_remote_link
  test_remote_local_socket
  test_remote_local_socket_engines
  test_remote_replay
  test_remote_transport
  test_remote_wire
  test_ring_buffer
  test_stateful_node_base
  test_timeseries
  test_value_slot
  test_wake_state
  test_window_status
  test_window_status_integration
)

# The suites that count allocations. allocation_counter.cpp replaces the global
# operator new and operator delete (allocation_counter.hpp), and a replacement
# is the whole program's, so it is linked into these and no other suite. The
# benchmark compiles it too (benchmarks/CMakeLists.txt).
set(FLYWHEEL_DAG_COUNTING_TESTS
  test_aad_gradient_node
  test_aad_node
  test_aad_tangent_node
  test_aad_tape
  test_allocation_counter
  test_dag_reduce
  test_dag_reduce_choice
  test_dag_reduce_roots
  test_dag_reduce_timeseries
  test_dag_replay
  test_reduction_node
  test_remote_link
  test_remote_local_socket
  test_remote_transport
  test_remote_wire
  test_value_slot
)

foreach(test IN LISTS FLYWHEEL_DAG_TESTS)
  add_executable(${test} ${test}.cpp)
  if(test IN_LIST FLYWHEEL_DAG_COUNTING_TESTS)
    target_sources(${test} PRIVATE allocation_counter.cpp)
  endif()
  target_link_libraries(${test} PRIVATE flywheel::dag GTest::gtest)
  add_test(NAME ${test} COMMAND ${test})
endforeach()

# This suite starts a second process and waits for what it does, with no clock of its own to give up by: the timeout
# bounds a hang and decides no result.
set_tests_properties(test_remote_local_socket_engines PROPERTIES TIMEOUT 120)

# The engine as a downstream project sees it: pulled in with FetchContent, built
# and run (consumer/). It reuses the dependency sources this build has already
# fetched, so it needs no network. Building spdlog again takes longer than the
# default timeout allows.
add_test(NAME test_consumer_subproject
  COMMAND ${CMAKE_CTEST_COMMAND}
    --build-and-test ${CMAKE_CURRENT_SOURCE_DIR}/consumer
                     ${CMAKE_CURRENT_BINARY_DIR}/consumer
    --build-generator ${CMAKE_GENERATOR}
    --build-options -DFLYWHEEL_DAG_SOURCE_DIR=${PROJECT_SOURCE_DIR}
                    -DFETCHCONTENT_SOURCE_DIR_SPDLOG=${spdlog_SOURCE_DIR}
                    -DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON=${nlohmann_json_SOURCE_DIR}
                    -DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}
    --test-command consumer)
set_tests_properties(test_consumer_subproject PROPERTIES TIMEOUT 600)

# Which platform a build tree is for, and whether its name tells the truth. The
# root CMakeLists.txt calls build_tools_guard_tree, of the copy of build-tools,
# before project(), and the copy's check_tree_name.cmake holds that wiring: it
# configures the real root into trees named for the host and for the other
# architecture, and as a parent's subproject. The arguments below give each
# configure the tests, examples, benchmarks and install rules off, and spdlog and
# nlohmann/json from the sources this build has fetched, so it compiles nothing
# of the project's and needs no network. The guard's rules are tested in
# build-tools.
set(_tree_name_configure_args
  -DFLYWHEEL_DAG_BUILD_TESTS=OFF
  -DFLYWHEEL_DAG_BUILD_EXAMPLES=OFF
  -DFLYWHEEL_DAG_BUILD_BENCHMARKS=OFF
  -DFLYWHEEL_DAG_INSTALL=OFF
  -DFETCHCONTENT_FULLY_DISCONNECTED=ON
  -DFETCHCONTENT_SOURCE_DIR_SPDLOG=${spdlog_SOURCE_DIR}
  -DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON=${nlohmann_json_SOURCE_DIR})
add_test(NAME test_tree_name
  COMMAND ${CMAKE_COMMAND}
    -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
    -DSCRATCH_DIR=${CMAKE_CURRENT_BINARY_DIR}/tree_name
    -DGENERATOR=${CMAKE_GENERATOR}
    -DRECORD=FLYWHEEL_DAG_TREE_PLATFORM
    -DKIND=relwithdebinfo
    -DSANITIZE_OPTION=FLYWHEEL_DAG_SANITIZE
    "-DCONFIGURE_ARGS=${_tree_name_configure_args}"
    -P ${PROJECT_SOURCE_DIR}/cmake/shared/checks/check_tree_name.cmake)

# The installed package. These tests are registered wherever the root promises
# install rules, never from anything the install block itself sets. Everything
# they install goes into its own prefix under package/.
if(FLYWHEEL_DAG_INSTALL)
  set(package_dir ${CMAKE_CURRENT_BINARY_DIR}/package)

  # Installs this build into an empty prefix and checks that the prefix holds
  # the engine alone.
  add_test(NAME test_install
    COMMAND ${CMAKE_COMMAND}
      -DBINARY_DIR=${PROJECT_BINARY_DIR}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DPREFIX=${package_dir}/engine
      -DINCLUDEDIR=${CMAKE_INSTALL_INCLUDEDIR}
      -DDATADIR=${CMAKE_INSTALL_DATADIR}
      -DCONFIG=$<CONFIG>
      -P ${CMAKE_CURRENT_SOURCE_DIR}/check_install.cmake)
  set_tests_properties(test_install PROPERTIES FIXTURES_SETUP installed_engine)

  # Which find_package version requests the installed package accepts: SameMajorVersion,
  # so an old consumer asking for 0.3 is refused rather than handed an engine that needs
  # C++23 and CMake 4. Reads the version file the install ships; nothing is built. The
  # table is derived from PROJECT_VERSION, and REFUSED adds the requests of the 0.x
  # series' consumers, which must be refused too.
  add_test(NAME test_package_version
    COMMAND ${CMAKE_COMMAND}
      -DVERSION_FILE=${PROJECT_BINARY_DIR}/flywheel_dagConfigVersion.cmake
      -DPROJECT_VERSION=${PROJECT_VERSION}
      "-DREFUSED=0.3;0.3.2;0.9"
      -P ${PROJECT_SOURCE_DIR}/cmake/shared/checks/check_package_version.cmake)

  # spdlog and nlohmann/json in a prefix of their own, as a package manager
  # provides them. Like test_consumer_subproject, it builds spdlog, which takes
  # longer than the default timeout allows.
  add_test(NAME install_dependencies
    COMMAND ${CMAKE_COMMAND}
      -DSPDLOG_SOURCE_DIR=${spdlog_SOURCE_DIR}
      -DNLOHMANN_JSON_SOURCE_DIR=${nlohmann_json_SOURCE_DIR}
      -DBINARY_DIR=${package_dir}/dependencies-build
      -DPREFIX=${package_dir}/dependencies
      -DGENERATOR=${CMAKE_GENERATOR}
      -DCONFIG=$<CONFIG>
      -P ${CMAKE_CURRENT_SOURCE_DIR}/install_dependencies.cmake)
  set_tests_properties(install_dependencies PROPERTIES
    FIXTURES_SETUP installed_dependencies
    TIMEOUT 600)

  # A consumer that finds the installed engine with find_package. The engine's
  # config finds spdlog and nlohmann/json as installed packages.
  add_test(NAME test_consumer_package
    COMMAND ${CMAKE_CTEST_COMMAND}
      --build-and-test ${CMAKE_CURRENT_SOURCE_DIR}/consumer
                       ${package_dir}/consumer
      --build-generator ${CMAKE_GENERATOR}
      --build-options -DFLYWHEEL_DAG_PACKAGE_VERSION=${PROJECT_VERSION}
                      -DCMAKE_PREFIX_PATH=${package_dir}/engine$<SEMICOLON>${package_dir}/dependencies
                      -DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}
      --test-command consumer)
  set_tests_properties(test_consumer_package PROPERTIES
    FIXTURES_REQUIRED "installed_engine;installed_dependencies")

  # A consumer that fetches its own spdlog and nlohmann/json, then finds the
  # installed engine in a prefix that holds the engine alone. The engine's
  # config must use the consumer's copies. The consumer builds spdlog, like
  # test_consumer_subproject.
  add_test(NAME test_consumer_package_own_dependencies
    COMMAND ${CMAKE_CTEST_COMMAND}
      --build-and-test ${CMAKE_CURRENT_SOURCE_DIR}/consumer
                       ${package_dir}/consumer_own_dependencies
      --build-generator ${CMAKE_GENERATOR}
      --build-options -DFLYWHEEL_DAG_PACKAGE_VERSION=${PROJECT_VERSION}
                      -DCMAKE_PREFIX_PATH=${package_dir}/engine
                      -DCONSUMER_FETCHES_DEPENDENCIES=ON
                      -DFETCHCONTENT_SOURCE_DIR_SPDLOG=${spdlog_SOURCE_DIR}
                      -DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON=${nlohmann_json_SOURCE_DIR}
                      -DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}
      --test-command consumer)
  set_tests_properties(test_consumer_package_own_dependencies PROPERTIES
    FIXTURES_REQUIRED installed_engine
    TIMEOUT 600)
endif()

# The warning flags reach every translation unit of this project and none of its dependencies'. The scan is build-tools'
# (cmake/shared/checks/check_warning_flags.cmake), where its cases are tested, and it takes the flags from the copy's
# build_tools_get_warning_flags, which the root calls; its header has the rules. Every unit of this project carries every flag,
# -Werror exactly where FLYWHEEL_DAG_WARNINGS_AS_ERRORS is on, and nothing that undoes one, and no unit of a dependency carries
# -Wpedantic or -Werror=deprecated-declarations. Each of DIRECTORIES, those of tests/, examples/ and benchmarks/ that the tree
# builds, holds a unit of this project, and the scan reads at least MIN_UNITS of them, 20, well under what a tree holds.
# Registered wherever the root CMakeLists.txt promises the flags (the top level, for the ids GNU, Clang and AppleClang), never
# from anything the code that sets them decides: a slip there must fail this test, not unregister it. The scan reads
# compile_commands.json, which only the Makefile and Ninja generators write.
if(_flywheel_dag_top_level AND CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$"
   AND (CMAKE_GENERATOR MATCHES "Makefiles" OR CMAKE_GENERATOR STREQUAL "Ninja"))
  set(_warning_directories tests)
  if(FLYWHEEL_DAG_BUILD_EXAMPLES)
    list(APPEND _warning_directories examples)
  endif()
  if(FLYWHEEL_DAG_BUILD_BENCHMARKS)
    list(APPEND _warning_directories benchmarks)
  endif()
  # The option's value as if() reads it, as the copy's module reads the value that the root gives it: ON or OFF, so that an empty
  # value, which is false there, is not one that the scan refuses as not set.
  set(_warnings_as_errors OFF)
  if(FLYWHEEL_DAG_WARNINGS_AS_ERRORS)
    set(_warnings_as_errors ON)
  endif()
  add_test(NAME test_warning_flags
    COMMAND ${CMAKE_COMMAND}
      -DBINARY_DIR=${CMAKE_BINARY_DIR}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DCOMPILER_ID=${CMAKE_CXX_COMPILER_ID}
      -DWARNINGS_AS_ERRORS=${_warnings_as_errors}
      "-DDIRECTORIES=${_warning_directories}"
      -DMIN_UNITS=20
      -P ${PROJECT_SOURCE_DIR}/cmake/shared/checks/check_warning_flags.cmake)
endif()

# -Werror is the default. test_warning_flags reads the running tree, and a tree keeps the value of an option that it was once
# given, so nothing there notices what the default is. The check configures the real root offline into scratch trees, with no
# option and with the option off, and a parent project that pulls the engine in, and runs build-tools' scan over each tree's
# compile_commands.json, a tree of the root as test_warning_flags runs it and the parent's in the scan's mode for a parent's
# tree: with no option every unit of this project has -Werror, with the option off none has, and in a parent's tree neither the
# parent's own unit nor this project's has a flag of the list. It reads each tree's cache and configure output too: the option
# holds the value of the case, the flags are not in the cache, a configure with the option off says so, and a parent's cache is
# left alone. It compiles nothing and needs no network. Registered as test_warning_flags is.
if(_flywheel_dag_top_level AND CMAKE_CXX_COMPILER_ID MATCHES "^(GNU|Clang|AppleClang)$"
   AND (CMAKE_GENERATOR MATCHES "Makefiles" OR CMAKE_GENERATOR STREQUAL "Ninja"))
  add_test(NAME test_warning_option
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DSCRATCH_DIR=${CMAKE_CURRENT_BINARY_DIR}/warning_option
      -DGENERATOR=${CMAKE_GENERATOR}
      -DCXX=${CMAKE_CXX_COMPILER}
      -DCOMPILER_ID=${CMAKE_CXX_COMPILER_ID}
      -DSPDLOG_SOURCE_DIR=${spdlog_SOURCE_DIR}
      -DNLOHMANN_JSON_SOURCE_DIR=${nlohmann_json_SOURCE_DIR}
      -DGOOGLETEST_SOURCE_DIR=${googletest_SOURCE_DIR}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/check_warning_option.cmake)
endif()

# CI builds and tests what the default builds. No workflow, nor a local action that one uses, names
# FLYWHEEL_DAG_WARNINGS_AS_ERRORS outside a YAML comment, so that no leg turns -Werror off, and in a run of GitHub Actions,
# which sets GITHUB_ACTIONS=true, the running tree's cache has the option on: that holds the routes that name no option on a
# line, as a repository variable or a script. The check is build-tools' (cmake/shared/checks/check_workflow_options.cmake), where
# its cases are tested. Registered at the top level, where the checkout it reads is the engine's and the cache holds the option.
if(_flywheel_dag_top_level)
  add_test(NAME test_workflow_options
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DOPTIONS=FLYWHEEL_DAG_WARNINGS_AS_ERRORS
      -DBINARY_DIR=${CMAKE_BINARY_DIR}
      -P ${PROJECT_SOURCE_DIR}/cmake/shared/checks/check_workflow_options.cmake)
endif()

# The option reaches the units. The check configures the real root offline into scratch trees, with no option and with each mode, and
# reads each tree's compile_commands.json: with a mode, build-tools' coverage scan (cmake/shared/checks/check_sanitizer_coverage.cmake)
# requires every unit, the fetched spdlog's among them, to carry the mode's options, and with no option no unit carries a -fsanitize
# option. It configures a parent project too, which pulls the engine in with the option on its command line and must find every unit
# uninstrumented. It compiles nothing and needs no network. It reads a compile database, which only the Makefile and Ninja
# generators write, so it is registered for those at the top level, like test_warning_flags.
if(_flywheel_dag_top_level
   AND (CMAKE_GENERATOR MATCHES "Makefiles" OR CMAKE_GENERATOR STREQUAL "Ninja"))
  add_test(NAME test_sanitize_option
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DSCRATCH_DIR=${CMAKE_CURRENT_BINARY_DIR}/sanitize_option
      -DGENERATOR=${CMAKE_GENERATOR}
      -DSPDLOG_SOURCE_DIR=${spdlog_SOURCE_DIR}
      -DNLOHMANN_JSON_SOURCE_DIR=${nlohmann_json_SOURCE_DIR}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/check_sanitize_option.cmake)
endif()

# In a sanitizer tree only: what proves the options are live. FLYWHEEL_DAG_SANITIZE is a build option, so only the tree it is set in
# registers these. The runner and the scan are build-tools' (cmake/shared/checks/), and build-tools tests their cases.
#
# A canary commits one deliberate violation and is registered only in the mode that must catch it. check_sanitizer_canary.cmake
# requires a non-zero exit AND the sanitizer's own report, so a tree whose options never reached the compiler goes red here while every
# real test stays green. The expectation is a regex taken from the first line of the report, the same text from GCC's runtime and
# Clang's. The canaries sit in a directory of their own, sanitizer_canary/, because test_clang_tidy_wiring expects every source
# directly in tests/ to be compiled by a target in every tree.
#
# test_sanitizer_coverage shows that no other unit was left out: check_sanitizer_coverage.cmake requires every compile unit and every
# link line to carry the mode's options, the fetched dependencies' included. It reads the compile_commands.json and the link.txt files
# that the Makefiles generator writes, and its floors, 40 units and 25 link lines, are well under what a tree has.
if(_flywheel_dag_top_level
   AND (FLYWHEEL_DAG_SANITIZE STREQUAL "asan" OR FLYWHEEL_DAG_SANITIZE STREQUAL "tsan"))
  function(flywheel_dag_add_sanitizer_canary name expected_report)
    add_executable(${name} sanitizer_canary/${name}.cpp)
    if(ARGN)
      target_link_libraries(${name} PRIVATE ${ARGN})
    endif()
    add_test(NAME ${name}
      COMMAND ${CMAKE_COMMAND}
        -DCANARY=$<TARGET_FILE:${name}>
        "-DEXPECT=${expected_report}"
        -P ${PROJECT_SOURCE_DIR}/cmake/shared/checks/check_sanitizer_canary.cmake)
  endfunction()

  if(FLYWHEEL_DAG_SANITIZE STREQUAL "asan")
    flywheel_dag_add_sanitizer_canary(sanitizer_canary_asan  "AddressSanitizer: heap-use-after-free")
    flywheel_dag_add_sanitizer_canary(sanitizer_canary_ubsan "runtime error: signed integer overflow")
    # LeakSanitizer is part of AddressSanitizer's runtime on Linux, and Apple's has none. The canary runs with the environment of
    # ctest, so ASAN_OPTIONS=detect_leaks=0 turns the leak detector off and this test red.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
      flywheel_dag_add_sanitizer_canary(sanitizer_canary_lsan "LeakSanitizer: detected memory leaks")
    endif()
  else()
    find_package(Threads REQUIRED)
    flywheel_dag_add_sanitizer_canary(sanitizer_canary_tsan "ThreadSanitizer: data race" Threads::Threads)
  endif()

  if(CMAKE_GENERATOR MATCHES "Makefiles")
    add_test(NAME test_sanitizer_coverage
      COMMAND ${CMAKE_COMMAND}
        -DBUILD_DIR=${CMAKE_BINARY_DIR}
        -DMODE=${FLYWHEEL_DAG_SANITIZE}
        -DMIN_UNITS=40
        -DMIN_EXECUTABLES=25
        -P ${PROJECT_SOURCE_DIR}/cmake/shared/checks/check_sanitizer_coverage.cmake)
  endif()
endif()

# Every public header refuses to compile below C++23, and says why. The suite
# builds as C++23, so nothing else would notice a guard that stopped working:
# this preprocesses each header at C++17 and at C++20 and expects the guard's
# message. The guard is an #error, which preprocessing reaches. HEADERS is a glob,
# so a header added later is covered. It runs the compiler itself with -std= and
# -E, so it is registered for GCC and Clang, at the top level.
if(_flywheel_dag_top_level AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  add_test(NAME test_standard_guard
    COMMAND ${CMAKE_COMMAND}
      -DCXX=${CMAKE_CXX_COMPILER}
      -DINCLUDE_DIR=${PROJECT_SOURCE_DIR}/include
      -DHEADERS=flywheel/*.hpp
      -DSTANDARD=23
      -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/standard_guard
      -P ${PROJECT_SOURCE_DIR}/cmake/shared/checks/check_standard_guard.cmake)
endif()

# Every public header compiles as the only include of a unit. The suite includes the headers in its own order, so nothing
# else would notice one that needs another to come first: this compiles each alone at C++23 with the tree's compiler,
# -fsyntax-only, and reads the headers with a glob when it runs, so a header added later is covered. It sees what the
# tree's standard library does not hide. A header that uses a name of the standard library, and gets the name's header
# through another standard header, passes here; clang_tidy_headers_alone, in the clang-tidy gate, is the same script
# through a tool whose library keeps its headers apart. Registered for GCC and Clang, at the top level, like
# test_standard_guard.
if(_flywheel_dag_top_level AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  add_test(NAME test_headers_alone
    COMMAND ${CMAKE_COMMAND}
      -DCXX=${CMAKE_CXX_COMPILER}
      -DINCLUDE_DIR=${PROJECT_SOURCE_DIR}/include
      "-DDEPENDENCY_INCLUDE_DIRS=${spdlog_SOURCE_DIR}/include|${nlohmann_json_SOURCE_DIR}/include"
      -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/headers_alone
      -P ${CMAKE_CURRENT_SOURCE_DIR}/check_headers_alone.cmake)
endif()

# The CRTP bases (OpNodeImpl, NodeImpl, StatefulNodeBase) keep their constructors private to the class they are the
# base of, so that `class Wrong : public OpNodeImpl<Other>` does not compile. The suite derives them correctly, so
# nothing else would notice a constructor that is public or protected: this compiles a wrong derivation of each, with
# -std=c++23 and -fsyntax-only, and expects an access error. Registered for GCC and Clang, at the top level, like
# test_standard_guard.
if(_flywheel_dag_top_level AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  add_test(NAME test_crtp_access
    COMMAND ${CMAKE_COMMAND}
      -DCXX=${CMAKE_CXX_COMPILER}
      -DINCLUDE_DIR=${PROJECT_SOURCE_DIR}/include
      -DSPDLOG_SOURCE_DIR=${spdlog_SOURCE_DIR}
      -DNLOHMANN_JSON_SOURCE_DIR=${nlohmann_json_SOURCE_DIR}
      -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/crtp_access
      -P ${CMAKE_CURRENT_SOURCE_DIR}/check_crtp_access.cmake)
endif()

# StatefulDiscovery.CastWorksOnEveryStatefulNodeType builds one of every stateful node type, and nothing in C++ lists the
# classes that derive a base, so a class that the test leaves out goes unnoticed. This reads the classes that derive
# StatefulNodeBase from the headers and fails on one that the test does not build. The check is a plain cmake -P script,
# so it runs in every tree. Registered at the top level, where the checkout it reads is the engine's.
if(_flywheel_dag_top_level)
  add_test(NAME test_stateful_node_list
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/check_stateful_node_list.cmake)
  add_test(NAME test_stateful_restore_list
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DTEST_FILE=${CMAKE_CURRENT_SOURCE_DIR}/stateful_node_rows.hpp
      "-DOPENER=inline std::vector<StatefulNodeRow> everyStatefulNode()"
      -P ${CMAKE_CURRENT_SOURCE_DIR}/check_stateful_node_list.cmake)
endif()

# The global allocation functions are tests/allocation_counter.cpp's alone. A program that defines some of its own
# counts some of its allocations, and in a sanitized build it gets the rest from the sanitizer, which does not forward
# them: AddressSanitizer aborts when the standard library takes memory from one family and returns it to the other. A
# program that links gtest finds that out in the sanitizer job, and one that does not may never. This reads every .hpp,
# .inl and .cpp under include/, tests/, benchmarks/ and examples/, and fails on an allocation function that any file
# but the counter declares, and on a counter that defines other than the twenty. The check is a plain cmake -P script,
# so it runs in every tree. Registered at the top level, where the checkout it reads is the engine's.
if(_flywheel_dag_top_level)
  add_test(NAME test_allocation_functions
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/check_allocation_functions.cmake)
endif()

# CI diffs `bench_hot_path --invariants` against benchmarks/expected_invariants.txt. That holds the benchmark to the
# file, and nothing holds the file: one that is regenerated to make the diff pass takes a regression in with it. This
# holds the file to what is true of the rows however the engine computes them: the cycle count is the default run's,
# no row allocates, the two quiet rows deliver nothing, and the two folds of the op rows deliver the same. It reads
# the file and runs no benchmark, so it runs in every tree. Registered at the top level, where the checkout it reads
# is the engine's.
if(_flywheel_dag_top_level)
  add_test(NAME test_bench_invariants
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/check_bench_invariants.cmake)
  # bench_remote's file, held the same way: no row allocates, and the chain delivers the same with a quiet link beside
  # it as with none.
  add_test(NAME test_bench_remote_invariants
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DINVARIANTS=${PROJECT_SOURCE_DIR}/benchmarks/expected_remote_invariants.txt
      -DQUIET_ROWS=
      -DPAIR=no-link,idle-link
      -P ${CMAKE_CURRENT_SOURCE_DIR}/check_bench_invariants.cmake)
  # The same file again for its other pair: two engines deliver the same over a local socket as over the in-process
  # transport.
  add_test(NAME test_bench_remote_invariants_socket
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DINVARIANTS=${PROJECT_SOURCE_DIR}/benchmarks/expected_remote_invariants.txt
      -DQUIET_ROWS=
      -DPAIR=loopback,socket
      -P ${CMAKE_CURRENT_SOURCE_DIR}/check_bench_invariants.cmake)
  add_test(NAME test_bench_remote_invariants_rejects_a_socket_that_differs
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DINVARIANTS=${CMAKE_CURRENT_SOURCE_DIR}/bench_invariants/remote_socket_differs.txt
      -DQUIET_ROWS=
      -DPAIR=loopback,socket
      -P ${CMAKE_CURRENT_SOURCE_DIR}/check_bench_invariants.cmake)
  set_tests_properties(test_bench_remote_invariants_rejects_a_socket_that_differs PROPERTIES
    PASS_REGULAR_EXPRESSION "loopback reads callbacks=400000 checksum=2 and socket reads callbacks=400000 checksum=3")
  # A file whose link row delivers other than the chain's is refused, and so is one that allocates.
  add_test(NAME test_bench_remote_invariants_rejects_a_pair_that_differs
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DINVARIANTS=${CMAKE_CURRENT_SOURCE_DIR}/bench_invariants/remote_pair_differs.txt
      -DQUIET_ROWS=
      -DPAIR=no-link,idle-link
      -P ${CMAKE_CURRENT_SOURCE_DIR}/check_bench_invariants.cmake)
  set_tests_properties(test_bench_remote_invariants_rejects_a_pair_that_differs PROPERTIES
    PASS_REGULAR_EXPRESSION "no-link reads callbacks=200000 checksum=1 and idle-link reads callbacks=200001")
  add_test(NAME test_bench_remote_invariants_rejects_an_allocation
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DINVARIANTS=${CMAKE_CURRENT_SOURCE_DIR}/bench_invariants/remote_allocates.txt
      -DQUIET_ROWS=
      -DPAIR=no-link,idle-link
      -P ${CMAKE_CURRENT_SOURCE_DIR}/check_bench_invariants.cmake)
  set_tests_properties(test_bench_remote_invariants_rejects_an_allocation PROPERTIES
    PASS_REGULAR_EXPRESSION "loopback reads allocs/cycle=2")
endif()

# The engine issues its standalone fences through dag::threadFence(), which keeps GCC's -Wtsan quiet for a fence that
# orders atomics only. Nothing else would notice a bare std::atomic_thread_fence, or a pragma that does not work, in a
# tree that is not built under ThreadSanitizer, which is every tree but a tsan one. This scans the headers for a bare
# fence, compiles the helper and an engine unit with -fsanitize=thread (compile only, so no ThreadSanitizer runtime is
# needed), and on GCC checks that a bare fence draws the warning. Registered for GCC and Clang, at the top level, like
# test_crtp_access.
if(_flywheel_dag_top_level AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  add_test(NAME test_tsan_fences
    COMMAND ${CMAKE_COMMAND}
      -DCXX=${CMAKE_CXX_COMPILER}
      -DCXX_ID=${CMAKE_CXX_COMPILER_ID}
      -DINCLUDE_DIR=${PROJECT_SOURCE_DIR}/include
      -DSPDLOG_SOURCE_DIR=${spdlog_SOURCE_DIR}
      -DNLOHMANN_JSON_SOURCE_DIR=${nlohmann_json_SOURCE_DIR}
      -DWORK_DIR=${CMAKE_CURRENT_BINARY_DIR}/tsan_fences
      -P ${CMAKE_CURRENT_SOURCE_DIR}/check_tsan_fences.cmake)
endif()

# CMakePresets.json names one build tree per kind and platform and says which of
# them a host can use, and README.md names only those trees. The copy's
# check_presets.cmake reads the file with string(JSON), holds it to one shape
# for the kinds below (a sanitizer kind sets its FLYWHEEL_DAG_SANITIZE mode),
# asks CMake to list the presets for this host, and reads README.md. A new kind
# is an edit to KINDS as well as to the file. Registered at the top level, where
# the file means something, and never from anything the file itself decides.
if(_flywheel_dag_top_level)
  add_test(NAME test_presets
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DHOST_SYSTEM_NAME=${CMAKE_HOST_SYSTEM_NAME}
      "-DKINDS=relwithdebinfo:RelWithDebInfo;release:Release;debug:Debug;asan:RelWithDebInfo:asan;tsan:RelWithDebInfo:tsan"
      -DSANITIZE_OPTION=FLYWHEEL_DAG_SANITIZE
      -DDOCS=README.md
      -P ${PROJECT_SOURCE_DIR}/cmake/shared/checks/check_presets.cmake)
endif()

# One CMake floor. The root CMakeLists.txt states it, and every other minimum in
# the checkout and the README say the same. Registered at the top level, where the
# checkout it reads is the engine's.
if(_flywheel_dag_top_level)
  add_test(NAME test_cmake_floor
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -P ${PROJECT_SOURCE_DIR}/cmake/shared/checks/check_cmake_floor.cmake)
endif()

# What a cold configure fetches. Every dependency that a CMake file of the checkout declares is a shallow clone of a tag,
# an archive with a SHA-256, or a SOURCE_DIR that fetches nothing: a clone at full depth is a repository's whole history
# on every runner, and an archive with no hash is not pinned. The check is a plain cmake -P script, so it runs in every
# tree. Registered at the top level, where the checkout it reads is the engine's.
if(_flywheel_dag_top_level)
  add_test(NAME test_fetch_declarations
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/check_fetch_declarations.cmake)
endif()

# The copy of build-tools in cmake/shared/ is the tag that its MANIFEST names, and is never edited in place: a fix is made in
# build-tools, and reaches this project when the copy is written again from a later tag. test_build_tools_copy holds each file to the
# SHA-256 in the MANIFEST, offline, and CI holds the copy to the tag itself (ci.yml). The modules and the checks of the copy are
# tested in build-tools.
if(_flywheel_dag_top_level)
  add_test(NAME test_build_tools_copy
    COMMAND ${CMAKE_COMMAND}
      -DCOPY_DIR=${PROJECT_SOURCE_DIR}/cmake/shared
      -P ${PROJECT_SOURCE_DIR}/cmake/shared/checks/check_copy.cmake)
endif()

# No CMake file of the checkout calls a non-target directive. CMake 4.5 reports add_compile_options() and six like it, and the strict
# configure that CI runs makes each report an error, but a CMake before 4.5 reports nothing, so a configure on such a host cannot show
# one. build-tools' check_non_target_directives.cmake reads the code of every CMakeLists.txt, *.cmake and *.cmake.in of the checkout
# instead, and a hit names file:line and the command. Two things are exempt: the copy of build-tools, whose files build-tools checks,
# and check_strict_configure.cmake, whose projects make a call. It asks for at least three files, so that a moved layout cannot pass
# by reading nothing. Registered at the top level, where the checkout it reads is the engine's.
if(_flywheel_dag_top_level)
  add_test(NAME test_non_target_directives
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DMIN_FILES=3
      "-DEXEMPT=cmake/shared;tests/check_strict_configure.cmake"
      -P ${PROJECT_SOURCE_DIR}/cmake/shared/checks/check_non_target_directives.cmake)
endif()

# The strict configure flags. CI's three workflows, the README and CLAUDE.md spell them -Werror=author -Werror=deprecated, and the
# check holds the five to that spelling, since a gate spelled wrong passes without a word. That the flags make a warning an error is
# tested in build-tools (its test_cmake_diagnostics). Registered at the top level, where the checkout it reads is the engine's.
if(_flywheel_dag_top_level)
  add_test(NAME test_strict_flags
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      "-DFILES=.github/workflows/ci.yml;.github/workflows/clang-tidy.yml;.github/workflows/sanitizers.yml;README.md;CLAUDE.md"
      -P ${PROJECT_SOURCE_DIR}/cmake/shared/checks/check_strict_flags.cmake)
endif()

# The strict configure that CI runs configures the real project. On CMake 4.5 or later, which reports a directory-wide include path as a
# non-target-directive and makes that an error under -Werror=author, the check configures the root offline into scratch trees, in the
# default, asan and tsan configurations: each must exit 0 with no CMake Error, googletest's own calls must be the warnings that the
# root's demotion makes of them, and none may be for a file of this project. With no flags the configure says nothing about the
# category. A parent project that pulls the engine in and then fetches a dependency of its own that makes the same call must still get
# the error, since only the top level demotes. Before 4.5 it is skipped and says so. It compiles nothing and needs no network.
# Registered at the top level, under the Makefile and Ninja generators, for an id that holds GNU or Clang: it configures the
# real root, as test_warning_option does.
if(_flywheel_dag_top_level AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang"
   AND (CMAKE_GENERATOR MATCHES "Makefiles" OR CMAKE_GENERATOR STREQUAL "Ninja"))
  add_test(NAME test_strict_configure
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DSCRATCH_DIR=${CMAKE_CURRENT_BINARY_DIR}/strict_configure
      -DGENERATOR=${CMAKE_GENERATOR}
      -DCXX=${CMAKE_CXX_COMPILER}
      -DSPDLOG_SOURCE_DIR=${spdlog_SOURCE_DIR}
      -DNLOHMANN_JSON_SOURCE_DIR=${nlohmann_json_SOURCE_DIR}
      -DGOOGLETEST_SOURCE_DIR=${googletest_SOURCE_DIR}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/check_strict_configure.cmake)
endif()

# The clang-tidy workflow cannot be run here, so this holds what a run would find out late or not at all. The check is
# build-tools' (cmake/shared/checks/check_clang_tidy_workflow.cmake), where its cases are tested; its header has the rules: the
# workflow names the LLVM major that the root registers the gate with, _flywheel_dag_llvm_major, in one place; it turns the gate
# on, with the strict configure flags; it runs only the clang_tidy_ tests; nothing lets it pass by failing; and its matrix is the
# two legs below, a Linux and a macOS one, each a configure and a test preset. Registered at the top level, where the checkout it
# reads is the engine's.
if(_flywheel_dag_top_level)
  add_test(NAME test_ci_clang_tidy
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DWORKFLOW=.github/workflows/clang-tidy.yml
      -DOPTION_NAME=FLYWHEEL_DAG_CLANG_TIDY
      -DMAJOR=${_flywheel_dag_llvm_major}
      "-DLEGS=ubuntu-latest:relwithdebinfo-linux-x86_64;macos-latest:relwithdebinfo-macos-arm64"
      "-DCONFIGURE_WITH=-Werror=author;-Werror=deprecated"
      -P ${PROJECT_SOURCE_DIR}/cmake/shared/checks/check_clang_tidy_workflow.cmake)
  add_test(NAME test_ci_include_cleaner
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/check_ci_include_cleaner.cmake)
endif()

# The sanitizer workflow cannot be run here either, so this holds what a run would find out late or not at all: that every mode
# of its matrix is one that build_tools_get_sanitizer_flags (cmake/shared/modules/build_tools_sanitizers.cmake) accepts and has a
# configure, a build and a test preset for the runner; that its configure carries the strict flags and leaves the mode and the build
# type to the preset; that every ctest command runs the whole suite, the canaries and test_sanitizer_coverage included; that nothing
# lets it pass by failing (no continue-on-error, no || true, no cache, no suppressions=); and the runtime options, the timeout and
# the order of steps that a sanitizer run needs. Registered at the top level, where the checkout it reads is the engine's.
if(_flywheel_dag_top_level)
  add_test(NAME test_ci_sanitizers
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/check_ci_sanitizers.cmake)
endif()

# The Linux jobs log GCC's effective target, and CI runs the same x86-64 suite both at the default target and at baseline.
if(_flywheel_dag_top_level)
  add_test(NAME test_ci_targets
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/check_ci_targets.cmake)
endif()

# .clang-tidy and .clangd are the one configuration that the clang-tidy gate and the editor share, and the root registers the gate
# after its last add_subdirectory. The check is build-tools' (cmake/shared/checks/check_clang_tidy_config.cmake), where its cases are
# tested; its header has the rules: the header filter admits every header below HEADER_DIRS and the own header's canary below
# include/ at OWN_HEADER_DIR, the root's call's, and no other place of the canaries; the exclusion keeps out every fetched
# dependency's header; .clang-tidy sets no WarningsAsErrors; and .clangd names a compile database and no checks of its own. It needs
# no clang-tidy and no build, since the editor reads the files whether or not the gate is on, so it runs in every tree. Registered
# at the top level, where the checkout it reads is the engine's.
if(_flywheel_dag_top_level)
  add_test(NAME test_clang_tidy_config
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      "-DHEADER_DIRS=include;tests;examples;benchmarks"
      -DOWN_HEADER_DIR=flywheel
      -P ${PROJECT_SOURCE_DIR}/cmake/shared/checks/check_clang_tidy_config.cmake)
endif()

# That the root registers the gate for the units the targets compile, and for no other file, and leaves it to the top level. The
# check configures the real root in the four combinations of the examples and the benchmarks, with sh for the tool, and asks each
# tree for its tests with `ctest --show-only=json-v1`; it configures the root with a tool that is not there and with the tests off,
# which the root must refuse before it fetches anything, and as a parent's subproject, which must register no clang_tidy_ test. It
# compiles nothing, runs no clang-tidy and needs no network. It reads a compile database, which only the Makefile and Ninja
# generators write, so it is registered for those at the top level, like test_warning_flags.
if(_flywheel_dag_top_level
   AND (CMAKE_GENERATOR MATCHES "Makefiles" OR CMAKE_GENERATOR STREQUAL "Ninja"))
  add_test(NAME test_clang_tidy_wiring
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DSCRATCH_DIR=${CMAKE_CURRENT_BINARY_DIR}/clang_tidy_wiring
      -DGENERATOR=${CMAKE_GENERATOR}
      -DMAJOR=${_flywheel_dag_llvm_major}
      -DSPDLOG_SOURCE_DIR=${spdlog_SOURCE_DIR}
      -DNLOHMANN_JSON_SOURCE_DIR=${nlohmann_json_SOURCE_DIR}
      -DGOOGLETEST_SOURCE_DIR=${googletest_SOURCE_DIR}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/check_clang_tidy_wiring.cmake)
endif()

# What CI ignores. A workflow that skips a push because it changed only documentation is right
# when its run reads none of it, and silently wrong when it reads some. This holds every
# paths-ignore list to the checkout: the two triggers of a workflow agree, each entry matches a
# file, no entry covers what the build or the lint reads (the lint's canaries, in the copy's
# checks/clang_tidy_canary/, are build inputs by their extensions), and
# a workflow that runs more than the lint (LINT_TESTS, the clang_tidy_ tests) ignores nothing
# that a check reads. A check reads each file that a script in CHECK_DIRS names by its path in
# the checkout, and the files of READS, which the checks read through a parameter or a glob,
# where no search for a name can see them. Registered at the top level, where the checkout it
# reads is the engine's.
if(_flywheel_dag_top_level)
  add_test(NAME test_ci_paths
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      "-DCHECK_DIRS=tests;cmake/shared/checks"
      "-DREADS=CLAUDE.md;docs/engine_rules.md"
      -DLINT_TESTS=^clang_tidy_
      -P ${PROJECT_SOURCE_DIR}/cmake/shared/checks/check_ci_paths.cmake)
endif()

# The files Claude Code loads stay small. CLAUDE.md and the engine rules it imports are in every
# session's context, so they have byte budgets; a CLAUDE.md anywhere in the checkout loads on demand, and Claude Code
# keeps only the start of one past 40,000 characters, so none may pass 38,000. The budgets are these three numbers,
# the one place they are written. The check is a plain cmake -P script, so it runs in every tree. Registered at the
# top level, where the checkout it reads is the engine's.
if(_flywheel_dag_top_level)
  add_test(NAME test_claude_md_budget
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR}
      -DROOT_BYTES=6500 -DFILE_CHARS=38000
      -DIMPORTS=docs/engine_rules.md -DIMPORT_BYTES=6000
      -P ${PROJECT_SOURCE_DIR}/cmake/shared/checks/check_claude_md_budget.cmake)
endif()

# Comments state what is true of the code now. History lives in the commit, the issue and the plan, so a comment cites no
# closed issue and points at no plan. check_comment_refs.cmake reads every file under include/, tests/, benchmarks/,
# examples/, cmake/ and .github/ and every file at the top that is not a document, and fails on a reference to an issue
# that OPEN_ISSUES does not name, on a pointer into the plans, and on a number in OPEN_ISSUES that no file cites.
# OPEN_ISSUES is the one place the issues the code may cite are written: a comment cites an open issue only where it
# states the limitation the issue tracks, and the number leaves the list with the last such comment. The check is a
# plain cmake -P script, so it runs in every tree.
#
# Its own behaviour is held by fixtures in tests/comment_refs/, which the scan skips because they cite issues on
# purpose: a tree it must accept, a tree with a problem of every kind, and a tree with nothing to scan. Each problem has
# a test of its own that passes on the text of that problem, because a PASS_REGULAR_EXPRESSION ignores the exit status:
# a script that accepts the tree, or one that dies of something else, fails every one of them. The patterns spell a
# reference with a bracket expression, [#] and [/], so that this file holds no reference itself.
# Registered at the top level, where the checkout it reads is the engine's.
if(_flywheel_dag_top_level)
  set(_comment_refs_script   ${CMAKE_CURRENT_SOURCE_DIR}/check_comment_refs.cmake)
  set(_comment_refs_fixtures ${CMAKE_CURRENT_SOURCE_DIR}/comment_refs)

  add_test(NAME test_comment_refs
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${PROJECT_SOURCE_DIR} -DOPEN_ISSUES=81
      -P ${_comment_refs_script})

  add_test(NAME test_comment_refs_accepts
    COMMAND ${CMAKE_COMMAND}
      -DSOURCE_DIR=${_comment_refs_fixtures}/accepts -DOPEN_ISSUES=31,32
      -P ${_comment_refs_script})

  # A run the check must refuse: the test's name, the text of the one problem it must print, and the arguments of the run.
  function(flywheel_dag_comment_refs_refuses name problem)
    add_test(NAME test_comment_refs_${name}
      COMMAND ${CMAKE_COMMAND} ${ARGN} -P ${_comment_refs_script})
    set_tests_properties(test_comment_refs_${name} PROPERTIES PASS_REGULAR_EXPRESSION "${problem}")
  endfunction()

  # tests/comment_refs/rejects names one open issue (31) that no file cites, and cites others line by line.
  function(flywheel_dag_comment_refs_rejects name problem)
    flywheel_dag_comment_refs_refuses(rejects_${name} "${problem}"
      -DSOURCE_DIR=${_comment_refs_fixtures}/rejects -DOPEN_ISSUES=31)
  endfunction()

  flywheel_dag_comment_refs_rejects(include
    "include/flywheel/refs\\.hpp:13 cites flywheel-dag[#]12, which")
  flywheel_dag_comment_refs_rejects(second_reference_in_a_file
    "include/flywheel/refs\\.hpp:15 cites flywheel-dag[#]13, which")
  flywheel_dag_comment_refs_rejects(issue_url
    "include/flywheel/refs\\.hpp:16 cites flywheel-dag[/]issues[/]21, which")
  flywheel_dag_comment_refs_rejects(pull_request_url
    "include/flywheel/refs\\.hpp:17 cites flywheel-dag[/]pull[/]22, which")
  flywheel_dag_comment_refs_rejects(longer_number
    "include/flywheel/refs\\.hpp:18 cites flywheel-dag[#]310, which")
  flywheel_dag_comment_refs_rejects(tests
    "tests/CMakeLists\\.txt:2 cites flywheel-dag[#]14, which")
  flywheel_dag_comment_refs_rejects(plan_pointer
    "tests/CMakeLists\\.txt:3 points into the plans directory")
  flywheel_dag_comment_refs_rejects(benchmarks
    "benchmarks/CMakeLists\\.txt:2 cites flywheel-dag[#]15, which")
  flywheel_dag_comment_refs_rejects(examples
    "examples/CMakeLists\\.txt:2 cites flywheel-dag[#]16, which")
  flywheel_dag_comment_refs_rejects(cmake
    "cmake/refs\\.cmake:2 cites flywheel-dag[#]17, which")
  flywheel_dag_comment_refs_rejects(github
    "\\.github/workflows/ci\\.yml:2 cites flywheel-dag[#]18, which")
  flywheel_dag_comment_refs_rejects(root_cmake
    "[ ]CMakeLists\\.txt:2 cites flywheel-dag[#]19, which")
  flywheel_dag_comment_refs_rejects(tool_config
    "\\.clang-tidy:2 cites flywheel-dag[#]20, which")
  flywheel_dag_comment_refs_rejects(unused_open_issue
    "flywheel-dag[#]31 is in OPEN_ISSUES and no file cites it")

  # A tree with nothing to read, and the arguments the check refuses.
  flywheel_dag_comment_refs_refuses(rejects_nothing_to_scan "nothing to scan under"
    -DSOURCE_DIR=${_comment_refs_fixtures}/rejects_nothing_to_scan -DOPEN_ISSUES=)
  flywheel_dag_comment_refs_refuses(rejects_no_source_dir "SOURCE_DIR is not set"
    -DOPEN_ISSUES=31)
  flywheel_dag_comment_refs_refuses(rejects_no_open_issues "OPEN_ISSUES is not set"
    -DSOURCE_DIR=${_comment_refs_fixtures}/accepts)
  flywheel_dag_comment_refs_refuses(rejects_malformed_open_issues "OPEN_ISSUES is '31,x', not issue numbers"
    -DSOURCE_DIR=${_comment_refs_fixtures}/accepts -DOPEN_ISSUES=31,x)
endif()

# The clang-tidy gate (the clang_tidy_ tests) is not registered here. Its units are the sources of every target of the project, those
# of examples/ and benchmarks/ too, so the root registers it after its last add_subdirectory, through build_tools_add_clang_tidy_tests
# of the copy of build-tools (cmake/shared/modules/build_tools_clang_tidy.cmake). The canaries that it copies into the build tree are
# the copy's, in cmake/shared/checks/clang_tidy_canary.
