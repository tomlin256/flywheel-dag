add_executable(quickstart quickstart.cpp)
target_link_libraries(quickstart PRIVATE flywheel::dag)

add_executable(aad aad.cpp)
target_link_libraries(aad PRIVATE flywheel::dag)

add_executable(reduce reduce.cpp)
target_link_libraries(reduce PRIVATE flywheel::dag)

add_executable(fit fit.cpp)
target_link_libraries(fit PRIVATE flywheel::dag)

add_executable(two_engines two_engines.cpp)
target_link_libraries(two_engines PRIVATE flywheel::dag)

add_executable(two_processes two_processes.cpp)
target_link_libraries(two_processes PRIVATE flywheel::dag)

if(FLYWHEEL_DAG_BUILD_TESTS)
  # The example doubles as a test: its signal has exactly eight spikes in 2000
  # cycles, so a correct graph reports exactly eight episodes, each resolved.
  add_test(NAME example_quickstart COMMAND quickstart 2000)
  set_tests_properties(example_quickstart PROPERTIES
    PASS_REGULAR_EXPRESSION "onsets=8 resolved=8")

  # So does this one: its last line says whether the reverse sweep, the forward
  # sweeps and the bumps agree. It prints that line only when they do.
  add_test(NAME example_aad COMMAND aad)
  set_tests_properties(example_aad PROPERTIES
    PASS_REGULAR_EXPRESSION "reverse, forward and bumped agree")

  # And this one: its last line says whether a reduction's price at the vol its
  # solver found is the graph's price once the input is set there. It prints
  # that line only when it is.
  add_test(NAME example_reduce COMMAND reduce)
  set_tests_properties(example_reduce PROPERTIES
    PASS_REGULAR_EXPRESSION "the function and the graph agree")

  # And this one: its last line says whether every line its node fitted is the
  # closed form's least-squares line through the points. It prints that line
  # only when each is.
  add_test(NAME example_fit COMMAND fit)
  set_tests_properties(example_fit PROPERTIES
    PASS_REGULAR_EXPRESSION "the fit and the closed form agree")

  # And this one: its last line says whether a controller engine read every
  # load its worker engine sent, and none while the worker was away. It prints
  # that line only when it did.
  add_test(NAME example_two_engines COMMAND two_engines)
  set_tests_properties(example_two_engines PROPERTIES
    PASS_REGULAR_EXPRESSION "the controller saw every load, and none while the worker was away")

  # And this one, where there are Unix domain sockets: it starts its own worker
  # process, and its last line says whether the controller read the load of
  # every rate it set and then saw the worker go. It waits on no clock of its
  # own, so the timeout bounds a hang and decides no result.
  if(UNIX)
    add_test(NAME example_two_processes COMMAND two_processes)
    set_tests_properties(example_two_processes PROPERTIES
      PASS_REGULAR_EXPRESSION "a worker in another process answered every rate, and then left"
      TIMEOUT 120)
  endif()
endif()
