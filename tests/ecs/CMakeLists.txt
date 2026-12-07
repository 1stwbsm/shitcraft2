# tests/ecs — engine-core ECS unit tests and benchmark. Owner: engine-core.
add_executable(test_ecs test_ecs.c)
sc_module_setup(test_ecs)
target_include_directories(test_ecs PRIVATE ${PROJECT_SOURCE_DIR}/tests/core)
target_link_libraries(test_ecs PRIVATE sc_ecs sc_core)
add_test(NAME test_ecs COMMAND test_ecs ${CMAKE_CURRENT_BINARY_DIR}/tmp/test_ecs)
set_tests_properties(test_ecs PROPERTIES LABELS "unit;threads" TIMEOUT 300)

add_executable(bench_ecs bench_ecs.c)
sc_module_setup(bench_ecs)
target_include_directories(bench_ecs PRIVATE ${PROJECT_SOURCE_DIR}/tests/core)
target_link_libraries(bench_ecs PRIVATE sc_ecs sc_core)
add_test(NAME bench_ecs COMMAND bench_ecs ${CMAKE_CURRENT_BINARY_DIR}/tmp/bench_ecs)
set_tests_properties(bench_ecs PROPERTIES LABELS "bench" TIMEOUT 300)

# Regression tests for Lead review findings (M1). repro_cmd_race also runs under TSan.
foreach(_t repro_cmd_race repro_ecs_review)
  add_executable(${_t} ${_t}.c)
  sc_module_setup(${_t})
  target_include_directories(${_t} PRIVATE ${PROJECT_SOURCE_DIR}/tests/core)
  target_link_libraries(${_t} PRIVATE sc_ecs sc_core)
  add_test(NAME ${_t} COMMAND ${_t} ${CMAKE_CURRENT_BINARY_DIR}/tmp/${_t})
  set_tests_properties(${_t} PROPERTIES LABELS "unit;threads" TIMEOUT 300)
endforeach()
