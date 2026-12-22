# mesh.cmake — CMake fragment for the voxel mesher (owner: voxel-mesher).
#
# Lead integration: from src/world/CMakeLists.txt, after add_library(sc_world ...):
#     include(${CMAKE_CURRENT_SOURCE_DIR}/mesh/mesh.cmake)
# Adds the mesher sources to sc_world and exposes src/world/mesh as a PRIVATE include dir
# (module-internal header "mesh.h"; the voxel renderer in src/render/voxel/ will include it
# through the same path once it exists).
#
# Without an sc_world target it only defines SC_MESH_SOURCES / SC_MESH_INCLUDE_DIR, which
# tests/mesher/CMakeLists.txt uses for its standalone build.

set(SC_MESH_INCLUDE_DIR ${CMAKE_CURRENT_LIST_DIR})
set(SC_MESH_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/mesh.c
    ${CMAKE_CURRENT_LIST_DIR}/mesh.h)

if(TARGET sc_world)
    target_sources(sc_world PRIVATE ${SC_MESH_SOURCES})
    target_include_directories(sc_world PRIVATE ${SC_MESH_INCLUDE_DIR})
endif()
