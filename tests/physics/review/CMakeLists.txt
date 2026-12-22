# tests/physics/review/ — code-review repro programs (M5a review), kept for regression hunting.
# NOT part of the main build. Standalone: configure this directory directly, e.g.
#   cmake -S tests/physics/review -B build-review -G Ninja -DCMAKE_BUILD_TYPE=Debug
# The regressions they found are covered by tests/physics/test_phys_voxel.c (graze fuzz etc.).
cmake_minimum_required(VERSION 3.20)
project(revphys C)
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
get_filename_component(W ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
add_compile_options(-Wall -Wextra -Wpedantic -Werror)
option(SAN "sanitizers" ON)
if (SAN)
  add_compile_options(-fsanitize=address,undefined,float-cast-overflow -fno-sanitize-recover=all -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined,float-cast-overflow)
endif()
add_subdirectory(${W}/src/physics physics)
add_subdirectory(${W}/tests/physics tests)
foreach(p repro bench2 kccrep degen dbg capfuzz sink)
  add_executable(${p} ${p}.c)
  target_link_libraries(${p} PRIVATE sc_physics sc_physics_core_shim sc_physics_fake_world)
  target_include_directories(${p} PRIVATE ${W}/src/physics ${W}/tests/physics)
endforeach()
