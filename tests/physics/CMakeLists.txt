# tests/physics/CMakeLists.txt — physics unit tests and benchmarks (owner: physics).
#
# Link shape: sc_physics + core + fake world.
#   core       = the real sc_core when the target exists (tests then use core's allocator and
#                leak report via sc_core_init/sc_core_shutdown), otherwise core_shim.c.
#   fake world = fake_world.c (only sc_world_* / sc_block_*): an in-memory grid tests control.

if (TARGET sc_core)
    set(SC_PHYS_TEST_CORE sc_core)
    set(SC_PHYS_TEST_DEFS SC_PHYS_TEST_REAL_CORE=1)
else()
    add_library(sc_physics_core_shim STATIC core_shim.c)
    target_include_directories(sc_physics_core_shim PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/../../include)
    target_compile_features(sc_physics_core_shim PUBLIC c_std_17)
    if (COMMAND sc_target_warnings)
        sc_target_warnings(sc_physics_core_shim)
    endif()
    set(SC_PHYS_TEST_CORE sc_physics_core_shim)
    set(SC_PHYS_TEST_DEFS "")
endif()

add_library(sc_physics_fake_world OBJECT fake_world.c test_util.c)
target_include_directories(sc_physics_fake_world PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../../src/physics)
target_compile_features(sc_physics_fake_world PUBLIC c_std_17)
if (COMMAND sc_target_warnings)
    sc_target_warnings(sc_physics_fake_world)
endif()
if (SC_PHYS_TEST_DEFS)
    target_compile_definitions(sc_physics_fake_world PUBLIC ${SC_PHYS_TEST_DEFS})
endif()

set(SC_PHYS_TEST_LIBS sc_physics ${SC_PHYS_TEST_CORE} sc_physics_fake_world)

# Determinism: the scenario's inputs come from sc_rng_range (lo + (hi-lo)*u). With -march=native
# GCC fuses that into an FMA unless contraction is off, changing the golden hash (measured:
# 285643d1cfc17e20 vs b02e9b2931ff9a78). The real sc_core needs the same flag project-wide.
if (CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(sc_physics_fake_world PRIVATE -ffp-contract=off)
    if (TARGET sc_physics_core_shim)
        target_compile_options(sc_physics_core_shim PRIVATE -ffp-contract=off)
    endif()
endif()
if (CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    set(SC_PHYS_TEST_CAST $<$<CONFIG:Debug>:-fsanitize=float-cast-overflow>)
endif()

set(SC_PHYS_TESTS tree narrow voxel kcc determinism)
foreach(t ${SC_PHYS_TESTS})
    add_executable(test_phys_${t} test_phys_${t}.c)
    target_link_libraries(test_phys_${t} PRIVATE ${SC_PHYS_TEST_LIBS})
    target_compile_options(test_phys_${t} PRIVATE ${SC_PHYS_TEST_CAST})
    if (COMMAND sc_target_warnings)
        sc_target_warnings(test_phys_${t})
    endif()
    add_test(NAME physics.${t} COMMAND test_phys_${t})
    set_tests_properties(physics.${t} PROPERTIES LABELS "unit;physics")
endforeach()

add_executable(bench_physics bench_physics.c)
target_link_libraries(bench_physics PRIVATE ${SC_PHYS_TEST_LIBS})
if (COMMAND sc_target_warnings)
    sc_target_warnings(bench_physics)
endif()
add_test(NAME physics.bench_quick COMMAND bench_physics --quick)
set_tests_properties(physics.bench_quick PROPERTIES LABELS "bench;physics")
