# tests/ — test tree root. Owner: qa-tester (harness, integration, soak). engine-core seeded
# this file in M1 to register its unit tests (tests/core, tests/ecs); qa-tester may restructure.
foreach(_dir core ecs)
  if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${_dir}/CMakeLists.txt)
    add_subdirectory(${_dir})
  endif()
endforeach()
