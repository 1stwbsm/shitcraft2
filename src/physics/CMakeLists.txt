# src/physics/CMakeLists.txt — static library sc_physics (owner: physics).
#
# The library links nothing itself: symbols it uses from sc_core (SC_ALLOC, profiler, asserts)
# and sc_world (sc_world_get_block, sc_block_get, snapshots) are resolved by the final
# executable, or by tests/physics/shim.c in the unit tests. Warning flags / sanitizers come
# from the root project (debug preset).

add_library(sc_physics STATIC
    phys_tree.c
    phys_narrow.c
    phys_voxel.c
    phys_kcc.c
    phys_character.c
)

target_include_directories(sc_physics
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/../../include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_features(sc_physics PUBLIC c_std_17)

# Determinism: never contract a*b+c into FMA behind our back (bit-identical across builds).
if (CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(sc_physics PRIVATE -ffp-contract=off)
endif()

if (NOT MSVC)
    target_link_libraries(sc_physics PUBLIC m)
endif()
