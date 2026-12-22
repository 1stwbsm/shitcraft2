# tests/ — test tree root. Owner: qa-tester (taken over from engine-core at the M1 QA gate).
#   core/, ecs/   module unit tests (owner: engine-core)
#   mesher/, physics/   module unit tests (owners: voxel-mesher, physics)
#   common/       shared QA framework headers (sc_qa.h, sc_qa_engine.h)
#   qa/           QA fuzz / edge-case / soak / integration / GPU-offscreen tests
# Labels: unit, integration, threads (run by the tsan preset), soak and bench (excluded from
# the default presets; run with `ctest --preset <p> -L soak` after removing the exclusion, or
# `ctest --test-dir build/<p> -L soak`), gpu (needs a GL-capable EGL device, no display).
foreach(_dir core ecs mesher physics qa)
  if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${_dir}/CMakeLists.txt)
    add_subdirectory(${_dir})
  endif()
endforeach()
