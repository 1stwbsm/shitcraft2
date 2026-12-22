# tests/physics/CMakeLists.txt — physics unit tests and benchmarks (owner: physics).
#
# Every test links sc_physics plus shim.c, which fakes the sc_core / sc_world symbols physics
# uses (in-memory voxel grid, libc allocator, no-op profiler), so the tests do not need the
# real core or world modules.

set(SC_PHYS_TESTS tree narrow voxel kcc determinism)
foreach(t ${SC_PHYS_TESTS})
    add_executable(test_phys_${t} test_phys_${t}.c shim.c)
    target_link_libraries(test_phys_${t} PRIVATE sc_physics)
    target_include_directories(test_phys_${t} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../src/physics)
    add_test(NAME physics.${t} COMMAND test_phys_${t})
    set_tests_properties(physics.${t} PROPERTIES LABELS "unit;physics")
endforeach()

add_executable(bench_physics bench_physics.c shim.c)
target_link_libraries(bench_physics PRIVATE sc_physics)
target_include_directories(bench_physics PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../../src/physics)
add_test(NAME physics.bench_quick COMMAND bench_physics --quick)
set_tests_properties(physics.bench_quick PROPERTIES LABELS "bench;physics")
