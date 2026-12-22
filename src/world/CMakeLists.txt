# src/world/CMakeLists.txt — sc_world. Lead integration glue: only the mesher has landed so far;
# world-gen's own build script (m2/world-gen/voxel-core) replaces this at its merge and
# must keep the mesh.cmake include.
add_library(sc_world STATIC)
include(${CMAKE_CURRENT_SOURCE_DIR}/mesh/mesh.cmake)
target_include_directories(sc_world PUBLIC ${PROJECT_SOURCE_DIR}/include)
sc_module_setup(sc_world)
target_link_libraries(sc_world PUBLIC sc_ecs sc_core)
