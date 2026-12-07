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
