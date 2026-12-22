# mesh.cmake — CMake fragment for the voxel mesher (owner: voxel-mesher).
#
# Lead integration: from src/world/CMakeLists.txt, after add_library(sc_world ...):
#     include(${CMAKE_CURRENT_SOURCE_DIR}/mesh/mesh.cmake)
# This
#   * adds mesh.c to sc_world,
#   * defines the INTERFACE target `sc_world_mesh`, which carries the include dir for the
#     module-internal header "mesh.h". sc_world links it PRIVATE. The voxel renderer
#     (src/render/voxel/, voxel-mesher) does
#         target_link_libraries(sc_render PRIVATE sc_world_mesh)
#     so other modules don't see mesh.h through sc_world's public interface.
#
# Without an sc_world target it only defines SC_MESH_SOURCES and the sc_world_mesh target,
# which tests/mesher/CMakeLists.txt uses for its standalone build.

set(SC_MESH_INCLUDE_DIR ${CMAKE_CURRENT_LIST_DIR})
set(SC_MESH_SOURCES
    ${CMAKE_CURRENT_LIST_DIR}/mesh.c
    ${CMAKE_CURRENT_LIST_DIR}/mesh.h)

if(NOT TARGET sc_world_mesh)
    add_library(sc_world_mesh INTERFACE)
    target_include_directories(sc_world_mesh INTERFACE ${SC_MESH_INCLUDE_DIR})
endif()

if(TARGET sc_world)
    target_sources(sc_world PRIVATE ${SC_MESH_SOURCES})
    target_link_libraries(sc_world PRIVATE sc_world_mesh)
endif()
