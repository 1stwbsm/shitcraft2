# SCCompilerFlags.cmake — warning sets, sanitizers and per-config defines.
# Owner: engine-core.
#   sc_target_warnings(<target>)  strict warnings (+ -Werror) for first-party targets.
# Third-party targets (third_party/*) never call it and compile with relaxed warnings.

if(MSVC)
  set(SC_WARNING_FLAGS /W4 /WX /experimental:c11atomics /wd4201)
else()
  set(SC_WARNING_FLAGS -Wall -Wextra -Wpedantic -Werror -Wshadow -Wvla
                       -Wstrict-prototypes -Wmissing-prototypes)
endif()

function(sc_target_warnings target)
  target_compile_options(${target} PRIVATE ${SC_WARNING_FLAGS})
endfunction()

# Deterministic floating point, project-wide (every target incl. third party and domain
# modules added via add_subdirectory): strict ISO C17 (CMAKE_C_EXTENSIONS OFF in the root),
# no FMA contraction (-ffp-contract=off; gnu17/-march=native would otherwise fuse a*b+c and
# change simulation hashes), /fp:precise on MSVC. Fast-math is rejected outright.
foreach(_v CMAKE_C_FLAGS CMAKE_C_FLAGS_DEBUG CMAKE_C_FLAGS_RELEASE CMAKE_C_FLAGS_RELWITHDEBINFO CMAKE_C_FLAGS_MINSIZEREL)
  if("${${_v}}" MATCHES "fast-math|Ofast|/fp:fast")
    message(FATAL_ERROR "${_v} contains fast-math (${${_v}}): breaks simulation determinism")
  endif()
endforeach()
if(MSVC)
  add_compile_options(/fp:precise)
elseif(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  add_compile_options(-ffp-contract=off)
endif()

# Sanitizers apply to every target (incl. third party) so instrumentation is consistent.
# float-cast-overflow is listed explicitly: GCC's -fsanitize=undefined does not include it.
if(SC_SANITIZE STREQUAL "asan")
  if(MSVC)
    add_compile_options(/fsanitize=address)
  else()
    add_compile_options(-fsanitize=address,undefined,float-cast-overflow -fno-sanitize-recover=all
                        -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined,float-cast-overflow)
  endif()
  add_compile_definitions(SC_SANITIZED=1)
elseif(SC_SANITIZE STREQUAL "tsan")
  if(MSVC)
    message(FATAL_ERROR "TSan is not available with MSVC")
  endif()
  add_compile_options(-fsanitize=thread -fno-omit-frame-pointer)
  add_link_options(-fsanitize=thread)
  add_compile_definitions(SC_SANITIZED=1 SC_TSAN=1)
elseif(NOT SC_SANITIZE STREQUAL "")
  message(FATAL_ERROR "Unknown SC_SANITIZE='${SC_SANITIZE}' (expected '', asan or tsan)")
endif()

# SC_DEBUG: asserts, tracked heap with guard bytes and leak report.
add_compile_definitions($<$<CONFIG:Debug>:SC_DEBUG=1>)
