# Shitcraft 2.0 — top-level build.
# Owner: engine-core. One static library per module (ARCHITECTURE §3); modules whose
# directories do not exist yet get an empty stub library so link lists are final from day one.
cmake_minimum_required(VERSION 3.20)
project(shitcraft2 VERSION 0.1.0 LANGUAGES C)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(SC_PLATFORM_HEADLESS "Build without SDL (headless backend only; no window)" OFF)
option(SC_USE_SDL2 "Use the SDL2 backend instead of SDL3 (not implemented in M1)" OFF)
option(SC_FETCH_SDL3 "Fetch and build SDL3 from source when find_package(SDL3) fails" OFF)
option(SC_BUILD_TESTS "Build unit tests and benchmarks" ON)
set(SC_SANITIZE "" CACHE STRING "Sanitizer set: '', 'asan' (ASan+UBSan) or 'tsan'")
set_property(CACHE SC_SANITIZE PROPERTY STRINGS "" asan tsan)

include(cmake/SCCompilerFlags.cmake)
include(cmake/SCModules.cmake)

# ---------------------------------------------------------------- third party
add_subdirectory(third_party/glad)

if(NOT SC_PLATFORM_HEADLESS)
  if(SC_USE_SDL2)
    message(FATAL_ERROR "SC_USE_SDL2: the SDL2 backend is not implemented yet (M1 ships SDL3 + headless)")
  endif()
  find_package(SDL3 CONFIG QUIET)
  if(NOT SDL3_FOUND)
    if(SC_FETCH_SDL3)
      include(FetchContent)
      set(SDL_SHARED OFF CACHE BOOL "" FORCE)
      set(SDL_STATIC ON CACHE BOOL "" FORCE)
      set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
      FetchContent_Declare(SDL3 GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
                                GIT_TAG release-3.2.10 GIT_SHALLOW TRUE)
      FetchContent_MakeAvailable(SDL3)
    else()
      message(FATAL_ERROR "SDL3 not found. Install SDL3 dev files, pass -DSC_FETCH_SDL3=ON, "
                          "or configure with -DSC_PLATFORM_HEADLESS=ON.")
    endif()
  endif()
  if(TARGET SDL3::SDL3)
    set(SC_SDL_TARGET SDL3::SDL3)
  else()
    set(SC_SDL_TARGET SDL3::SDL3-static)
  endif()
endif()

find_package(Threads REQUIRED)

# ---------------------------------------------------------------- engine modules
# Threads/sync primitives: the lowest layer (core needs mutexes; no other deps).
add_library(sc_platform_base STATIC src/platform/thread_posix.c src/platform/thread_win32.c)
sc_module_setup(sc_platform_base)
target_link_libraries(sc_platform_base PUBLIC Threads::Threads)

file(GLOB SC_CORE_SOURCES CONFIGURE_DEPENDS src/core/*.c)
add_library(sc_core STATIC ${SC_CORE_SOURCES})
sc_module_setup(sc_core)
target_link_libraries(sc_core PUBLIC sc_platform_base)
if(NOT WIN32)
  target_link_libraries(sc_core PUBLIC m)
endif()

file(GLOB SC_ECS_SOURCES CONFIGURE_DEPENDS src/ecs/*.c)
add_library(sc_ecs STATIC ${SC_ECS_SOURCES})
sc_module_setup(sc_ecs)
target_link_libraries(sc_ecs PUBLIC sc_core)

# Window/input backends. Input + action bindings + script playback are shared.
add_library(sc_platform_headless STATIC src/platform/input.c src/platform/headless.c)
sc_module_setup(sc_platform_headless)
target_link_libraries(sc_platform_headless PUBLIC sc_core)
target_compile_definitions(sc_platform_headless PUBLIC SC_PLATFORM_HEADLESS=1)

add_library(sc_platform INTERFACE)
if(SC_PLATFORM_HEADLESS)
  target_link_libraries(sc_platform INTERFACE sc_platform_headless)
else()
  add_library(sc_platform_sdl3 STATIC src/platform/input.c src/platform/sdl3_window.c
                                      src/platform/sdl3_input.c)
  sc_module_setup(sc_platform_sdl3)
  target_link_libraries(sc_platform_sdl3 PUBLIC sc_core glad ${SC_SDL_TARGET})
  target_link_libraries(sc_platform INTERFACE sc_platform_sdl3)
endif()

# Domain modules (owned by other agents). Each is a static library; empty stub until written.
sc_add_domain_module(sc_world   src/world)
sc_add_domain_module(sc_physics src/physics)
sc_add_domain_module(sc_anim    src/anim)
sc_add_domain_module(sc_render  src/render)
sc_add_domain_module(sc_audio   src/audio)
sc_add_domain_module(sc_ui      src/ui)
sc_add_domain_module(sc_game    src/game)

# ---------------------------------------------------------------- executable
add_executable(shitcraft2 src/main.c)
sc_module_setup(shitcraft2)
target_link_libraries(shitcraft2 PRIVATE sc_game sc_ui sc_audio sc_render sc_anim sc_physics
                                         sc_world sc_platform sc_ecs sc_core)
if(NOT SC_PLATFORM_HEADLESS)
  target_link_libraries(shitcraft2 PRIVATE glad)
endif()
# Run from the build dir with logs/config written there, not into the source tree.
set_target_properties(shitcraft2 PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})

# ---------------------------------------------------------------- tests
if(SC_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
