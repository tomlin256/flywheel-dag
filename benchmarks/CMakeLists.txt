# A measurement tool, not a test: EXCLUDE_FROM_ALL, and deliberately not
# registered with ctest, because a wall-clock threshold would be a flaky test.
# Build and run it on demand:
#
#   cmake --build --preset relwithdebinfo-macos-arm64 --target bench_hot_path
#   ./build/relwithdebinfo-macos-arm64/bin/bench_hot_path
#
# or the tree for your host (relwithdebinfo-linux-arm64, relwithdebinfo-linux-x86_64).
#
# It counts allocations through the counter that the test suites link, tests/allocation_counter.cpp, which
# replaces all twenty of the global allocation functions for the whole program (tests/allocation_counter.hpp).
# The counter needs nothing of the tests', so a tree with the tests off builds the benchmark all the same.
add_executable(bench_hot_path EXCLUDE_FROM_ALL
  bench_hot_path.cpp bench_report.cpp ${PROJECT_SOURCE_DIR}/tests/allocation_counter.cpp)
target_include_directories(bench_hot_path PRIVATE ${PROJECT_SOURCE_DIR}/tests)
target_link_libraries(bench_hot_path PRIVATE flywheel::dag)

# What a link to another engine costs a cycle (dag_remote.hpp). A program of its own, so that its rows cannot move
# bench_hot_path's by layout. Same counter, same report, and its own file of exact columns.
add_executable(bench_remote EXCLUDE_FROM_ALL
  bench_remote.cpp bench_report.cpp ${PROJECT_SOURCE_DIR}/tests/allocation_counter.cpp)
target_include_directories(bench_remote PRIVATE ${PROJECT_SOURCE_DIR}/tests)
target_link_libraries(bench_remote PRIVATE flywheel::dag)

add_executable(bench_temporal_chain EXCLUDE_FROM_ALL bench_temporal_chain.cpp)
target_link_libraries(bench_temporal_chain PRIVATE flywheel::dag)

# No fused multiply-adds. arm64 compilers fuse a * b + c by default, and x86-64
# without -mfma cannot, so the two would differ in the last bit of a result.
# The checksum is compared on both CI platforms, so it must not depend on that.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(bench_hot_path PRIVATE -ffp-contract=off)
  target_compile_options(bench_remote PRIVATE -ffp-contract=off)
endif()

# The report format is tested, because CI compares the benchmark's output with
# a committed file. The timings are not.
if(FLYWHEEL_DAG_BUILD_TESTS)
  add_executable(test_bench_report test_bench_report.cpp bench_report.cpp)
  target_link_libraries(test_bench_report PRIVATE GTest::gtest)
  add_test(NAME test_bench_report COMMAND test_bench_report)
endif()
