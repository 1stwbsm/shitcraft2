# tests/mesher — unit tests + benchmark for the voxel mesher (owner: voxel-mesher).
#
# Works two ways:
#  * Standalone (before Milestone 1 lands):
#      cmake -S tests/mesher -B build-mesher -G Ninja -DCMAKE_BUILD_TYPE=Debug
#      cmake --build build-mesher && ctest --test-dir build-mesher --output-on-failure
#    Debug enables ASan+UBSan. The bench is meaningful only in Release/RelWithDebInfo.
#  * From the root CMake (add_subdirectory(tests/mesher)): links the mesher sources with the
#    test shim (shim.c), NOT sc_core/sc_world, so it stays independent of other modules.
#    Once the real core/world are linkable the shim can be dropped (follow-up).
cmake_minimum_required(VERSION 3.20)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(sc_mesher_tests C)
    enable_testing()
    set(CMAKE_C_STANDARD 17)
    set(CMAKE_C_STANDARD_REQUIRED ON)
    set(CMAKE_C_EXTENSIONS OFF)
    if(CMAKE_BUILD_TYPE STREQUAL "Debug" AND NOT MSVC)
        add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all)
        add_link_options(-fsanitize=address,undefined)
    endif()
endif()

set(_SC_ROOT ${CMAKE_CURRENT_LIST_DIR}/../..)
include(${_SC_ROOT}/src/world/mesh/mesh.cmake)

set(_MESHER_TEST_COMMON
    ${SC_MESH_SOURCES}
    ${CMAKE_CURRENT_LIST_DIR}/shim.c
    ${CMAKE_CURRENT_LIST_DIR}/testworld.c)

function(_sc_mesher_target name main)
    add_executable(${name} ${_MESHER_TEST_COMMON} ${main})
    target_include_directories(${name} PRIVATE ${_SC_ROOT}/include ${CMAKE_CURRENT_LIST_DIR})
    target_link_libraries(${name} PRIVATE sc_world_mesh)   # mesh.h via the INTERFACE target
    if(COMMAND sc_module_setup)
        sc_module_setup(${name})   # root build: project warnings, sanitizers, FP flags
    elseif(MSVC)
        target_compile_options(${name} PRIVATE /W4 /WX)
    else()
        target_compile_options(${name} PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    if(NOT MSVC)
        target_link_libraries(${name} PRIVATE m)
    endif()
endfunction()

find_package(Threads REQUIRED)
_sc_mesher_target(test_mesher ${CMAKE_CURRENT_LIST_DIR}/test_mesher.c)
target_link_libraries(test_mesher PRIVATE Threads::Threads)
_sc_mesher_target(bench_mesher ${CMAKE_CURRENT_LIST_DIR}/bench_mesher.c)

add_test(NAME mesher_unit COMMAND test_mesher)
set_tests_properties(mesher_unit PROPERTIES LABELS "unit;mesher")
# Bench is opt-in (label "bench"); 3 reps keeps it short when run under ctest.
add_test(NAME mesher_bench COMMAND bench_mesher 3)
set_tests_properties(mesher_bench PROPERTIES LABELS "bench;mesher")
