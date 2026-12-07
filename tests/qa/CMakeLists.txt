# tests/qa — QA tests for the M1 gate and beyond. Owner: qa-tester.
# Every binary takes argv[1] = scratch dir and prints its RNG seed ("--seed N" replays).

function(sc_qa_test name)
  cmake_parse_arguments(T "" "TIMEOUT" "SOURCES;LIBS;LABELS;ENV;ARGS" ${ARGN})
  if(NOT TARGET ${name})
    add_executable(${name} ${T_SOURCES})
    sc_module_setup(${name})
    target_include_directories(${name} PRIVATE ${PROJECT_SOURCE_DIR}/tests/common)
    target_link_libraries(${name} PRIVATE ${T_LIBS})
  endif()
  if(NOT T_TIMEOUT)
    set(T_TIMEOUT 300)
  endif()
  add_test(NAME ${name} COMMAND ${name} ${CMAKE_CURRENT_BINARY_DIR}/tmp/${name} ${T_ARGS})
  set_tests_properties(${name} PROPERTIES LABELS "${T_LABELS}" TIMEOUT ${T_TIMEOUT})
  if(T_ENV)
    set_tests_properties(${name} PROPERTIES ENVIRONMENT "${T_ENV}")
  endif()
endfunction()

sc_qa_test(test_qa_console_fuzz  SOURCES test_qa_console_fuzz.c  LIBS sc_ecs sc_core LABELS "unit;fuzz")
# Cvar edge cases: one ctest entry per case. Cases that reproduce OPEN bugs are registered as
# expected failures (WILL_FAIL, label known_bug): they turn red when the bug is fixed, which is
# the signal to move them into the clean list. Bug ids: docs/qa/bugs/M1-NNN.md.
add_executable(test_qa_cvar_edges test_qa_cvar_edges.c)
sc_module_setup(test_qa_cvar_edges)
target_include_directories(test_qa_cvar_edges PRIVATE ${PROJECT_SOURCE_DIR}/tests/common)
target_link_libraries(test_qa_cvar_edges PRIVATE sc_ecs sc_core)
set(_cvar_clean t_int_overflow t_negative_on_unsigned t_bool_and_cheat)
set(_cvar_known_bug t_trailing_garbage t_float_overflow t_long_names t_long_values
                    t_archive_roundtrip_strings t_archive_pending_roundtrip)
foreach(_c ${_cvar_clean} ${_cvar_known_bug})
  add_test(NAME test_qa_cvar_edges.${_c}
           COMMAND test_qa_cvar_edges ${CMAKE_CURRENT_BINARY_DIR}/tmp/cvar_${_c} --only ${_c})
  set_tests_properties(test_qa_cvar_edges.${_c} PROPERTIES LABELS "unit" TIMEOUT 120)
endforeach()
foreach(_c ${_cvar_known_bug})
  set_tests_properties(test_qa_cvar_edges.${_c} PROPERTIES LABELS "unit;known_bug" WILL_FAIL TRUE)
endforeach()
sc_qa_test(test_qa_events_passes SOURCES test_qa_events_passes.c LIBS sc_ecs sc_core LABELS "unit;threads")
sc_qa_test(test_qa_ecs_model     SOURCES test_qa_ecs_model.c     LIBS sc_ecs sc_core LABELS "integration;threads"
           ENV "SC_QA_ECS_ROUNDS=6" TIMEOUT 900)

# Job-system soak: 60 s (label soak) and a 5 s stress variant that runs in every preset,
# including tsan (label threads).
sc_qa_test(test_qa_jobs_soak SOURCES test_qa_jobs_soak.c LIBS sc_ecs sc_core LABELS "soak" TIMEOUT 400)
add_test(NAME test_qa_jobs_stress COMMAND test_qa_jobs_soak ${CMAKE_CURRENT_BINARY_DIR}/tmp/test_qa_jobs_stress)
set_tests_properties(test_qa_jobs_stress PROPERTIES LABELS "integration;threads" TIMEOUT 300
                     ENVIRONMENT "SC_QA_SOAK_SECONDS=5")

# Headless soak, RSS must plateau (Linux /proc). 36000 unthrottled ticks (10 sim-minutes) take
# only ~0.2 s in optimised builds — too short to sample — so the ctest runs 360000 ticks
# (100 sim-minutes; ~2 s release, ~15 s debug). Real-time variant: pass --realtime by hand.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_test(NAME soak_headless_rss_360000
           COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/soak_headless_rss.sh $<TARGET_FILE:shitcraft2>
                   ${CMAKE_CURRENT_BINARY_DIR}/tmp/soak_headless_rss 360000 2048)
  set_tests_properties(soak_headless_rss_360000 PROPERTIES LABELS "soak" TIMEOUT 1200
                       PASS_REGULAR_EXPRESSION "PASS: RSS plateaued")
endif()

# GPU tests NEVER open a visible window (user requirement): every GL test runs with
# SDL_VIDEO_DRIVER=offscreen, which creates a real GL 4.6 context through EGL without a window.
# (The "dummy" driver has no GL: SDL_CreateWindow fails, so it is only usable for non-GL checks.)
# GPU vendor drivers (Mesa EGL loader, libnvidia-glcore, libdbus) leak a few KiB from modules
# that are dlclose'd before LSan runs, so their frames cannot be matched by suppressions:
# LeakSanitizer is off for these tests; the engine's own tracked-heap leak check still applies
# (shitcraft2 exits 3 on engine leaks). See docs/qa/README.md.
if(NOT SC_PLATFORM_HEADLESS AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(_gpu_env "SDL_VIDEO_DRIVER=offscreen;ASAN_OPTIONS=detect_leaks=0")
  add_test(NAME gpu_offscreen_smoke
           COMMAND shitcraft2 --frames 240 --screenshot ${CMAKE_CURRENT_BINARY_DIR}/tmp/offscreen.ppm
                   --user-dir ${CMAKE_CURRENT_BINARY_DIR}/tmp/gpu_offscreen_smoke)
  set_tests_properties(gpu_offscreen_smoke PROPERTIES LABELS "gpu" TIMEOUT 120 ENVIRONMENT "${_gpu_env}"
                       PASS_REGULAR_EXPRESSION "platform backend: sdl3.*screenshot 1280x720.*frames 240")
  # Input self-test through the SDL event queue (~, "/gore 3"+Enter, ~, F3). DISABLED until
  # bug M1-008 is fixed: offscreen has no vsync (~1300 fps), and the outcome is timing-dependent
  # (fails ~4 of 5 runs offscreen, ~1 of 10 even vsynced), so neither a pass nor a WILL_FAIL
  # expectation is stable. Re-enable (drop DISABLED/known_bug) with the fix. Skip needs Lead approval.
  add_test(NAME gpu_offscreen_selftest_input
           COMMAND shitcraft2 --frames 240 --selftest-input
                   --user-dir ${CMAKE_CURRENT_BINARY_DIR}/tmp/gpu_offscreen_selftest_input)
  set_tests_properties(gpu_offscreen_selftest_input PROPERTIES LABELS "gpu;known_bug" TIMEOUT 120
                       ENVIRONMENT "${_gpu_env}" DISABLED TRUE
                       PASS_REGULAR_EXPRESSION "gore_level = 3, console closed, prof_overlay 1")
endif()

# /timescale 0 ("0 pauses", console.c) must be reversible: the scripted /timescale 1 has to
# run. Expected failure until M1-007 is fixed (no tick runs while paused, so neither queued
# console commands nor input are processed: the sim stays at tick 1 until --frames ends it).
add_test(NAME smoke_pause_resume
         COMMAND shitcraft2 --headless --frames 3000 --script ${CMAKE_CURRENT_SOURCE_DIR}/data/pause_resume.script
                 --user-dir ${CMAKE_CURRENT_BINARY_DIR}/tmp/smoke_pause_resume)
set_tests_properties(smoke_pause_resume PROPERTIES LABELS "smoke;known_bug" TIMEOUT 120 WILL_FAIL TRUE
                     PASS_REGULAR_EXPRESSION "sim ticks 11 in")
