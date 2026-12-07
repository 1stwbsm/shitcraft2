# SCModules.cmake — helpers for engine module libraries.
# Owner: engine-core.

# Common setup for first-party targets: include paths, warnings.
function(sc_module_setup target)
  get_target_property(_type ${target} TYPE)
  if(_type STREQUAL "INTERFACE_LIBRARY")
    return()
  endif()
  target_include_directories(${target} PUBLIC ${PROJECT_SOURCE_DIR}/include
                                       PRIVATE ${PROJECT_SOURCE_DIR}/src)
  sc_target_warnings(${target})
endfunction()

# sc_add_domain_module(<target> <dir>): static library from <dir>/**/*.c, or an empty stub
# library (generated source in the build tree) when the module has no sources yet.
function(sc_add_domain_module target dir)
  file(GLOB_RECURSE _srcs CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/${dir}/*.c)
  if(NOT _srcs)
    set(_stub ${CMAKE_BINARY_DIR}/stubs/${target}_stub.c)
    if(NOT EXISTS ${_stub})
      file(WRITE ${_stub}
        "/* ${target}_stub.c — generated placeholder: module '${dir}' has no sources yet. */\n"
        "typedef int ${target}_stub_unused;\n")
    endif()
    set(_srcs ${_stub})
  endif()
  add_library(${target} STATIC ${_srcs})
  sc_module_setup(${target})
  target_link_libraries(${target} PUBLIC sc_ecs sc_core)
endfunction()
