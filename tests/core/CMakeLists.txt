# tests/core — engine-core unit tests, benchmarks and main-loop smoke tests. Owner: engine-core.
# Label "threads": run under the tsan preset. Label "bench": prints budget numbers (budgets are
# only enforced in non-sanitized builds).

function(sc_unit_test name)
  cmake_parse_arguments(T "" "" "SOURCES;LIBS;LABELS" ${ARGN})
  add_executable(${name} ${T_SOURCES})
  sc_module_setup(${name})
  target_include_directories(${name} PRIVATE ${PROJECT_SOURCE_DIR}/tests/core)
  target_link_libraries(${name} PRIVATE ${T_LIBS})
  set(_tmp ${CMAKE_CURRENT_BINARY_DIR}/tmp/${name})
  add_test(NAME ${name} COMMAND ${name} ${_tmp})
  set_tests_properties(${name} PROPERTIES LABELS "unit;${T_LABELS}" TIMEOUT 300)
endfunction()

sc_unit_test(test_memory   SOURCES test_memory.c   LIBS sc_core)
sc_unit_test(test_config   SOURCES test_config.c   LIBS sc_core)
sc_unit_test(test_console  SOURCES test_console.c  LIBS sc_core)
sc_unit_test(test_timestep SOURCES test_timestep.c LIBS sc_ecs sc_core LABELS threads)
sc_unit_test(test_jobs     SOURCES test_jobs.c     LIBS sc_core LABELS threads)
sc_unit_test(test_events   SOURCES test_events.c   LIBS sc_core LABELS threads)
sc_unit_test(test_input    SOURCES test_input.c    LIBS sc_platform_headless sc_core)
sc_unit_test(bench_core    SOURCES bench_core.c    LIBS sc_core LABELS bench)

# Main-loop smoke tests (headless). The 600-tick real-time run is the M1 acceptance check.
add_test(NAME smoke_headless_600_unthrottled
         COMMAND shitcraft2 --headless --ticks 600 --unthrottled --user-dir ${CMAKE_CURRENT_BINARY_DIR}/tmp/smoke1)
add_test(NAME smoke_headless_600_realtime
         COMMAND shitcraft2 --headless --ticks 600 --user-dir ${CMAKE_CURRENT_BINARY_DIR}/tmp/smoke2)
add_test(NAME smoke_headless_script
         COMMAND shitcraft2 --headless --unthrottled --ticks 100000
                 --script ${CMAKE_CURRENT_SOURCE_DIR}/data/smoke.script
                 --user-dir ${CMAKE_CURRENT_BINARY_DIR}/tmp/smoke3)
set_tests_properties(smoke_headless_600_unthrottled smoke_headless_600_realtime smoke_headless_script
                     PROPERTIES LABELS "smoke;threads" TIMEOUT 120)
set_tests_properties(smoke_headless_600_unthrottled PROPERTIES
                     PASS_REGULAR_EXPRESSION "sim ticks 600 in")
set_tests_properties(smoke_headless_script PROPERTIES
                     PASS_REGULAR_EXPRESSION "gore_level = 3.*sim ticks 121 in")
