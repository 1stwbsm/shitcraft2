# src/physics/CMakeLists.txt — static library sc_physics (owner: physics).
#
# Links sc_core PUBLIC when that target exists (add src/core before src/physics in the root).
# World symbols (sc_world_get_block, sc_block_get, snapshots) are resolved by the executable's
# sc_world, or by tests/physics/fake_world.c in the unit tests (physics only depends on the
# sc_world.h contract, ARCHITECTURE §3). Warning flags / sanitizers come from the root preset.

add_library(sc_physics STATIC
    phys_common.c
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
if (COMMAND sc_target_warnings)          # M1 root: strict first-party warning set (+ -Werror)
    sc_target_warnings(sc_physics)
endif()

if (TARGET sc_core)
    target_link_libraries(sc_physics PUBLIC sc_core)
endif()

if (CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    # Determinism: never contract a*b+c into FMA. PUBLIC because phys_math_internal.h inlines
    # physics math into every target that includes it (tests, ragdoll, game); with
    # -march=native + PRIVATE the scenario hash changed (review M5a).
    target_compile_options(sc_physics PUBLIC -ffp-contract=off)
    # Debug: trap float->int conversion overflow (NaN / huge coordinates) in physics code.
    option(SC_PHYSICS_FLOAT_CAST_CHECK "Debug builds: -fsanitize=float-cast-overflow" ON)
    if (SC_PHYSICS_FLOAT_CAST_CHECK)
        target_compile_options(sc_physics PRIVATE $<$<CONFIG:Debug>:-fsanitize=float-cast-overflow>)
        target_link_options(sc_physics INTERFACE $<$<CONFIG:Debug>:-fsanitize=float-cast-overflow>)
    endif()
elseif (MSVC)
    target_compile_options(sc_physics PUBLIC /fp:precise)
endif()

if (NOT MSVC)
    target_link_libraries(sc_physics PUBLIC m)
endif()
