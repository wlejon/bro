add_library(bro_dynamics STATIC
    world.cpp
    world_diff.cpp
    world_queries.cpp
    world_snapshot.cpp
    world_fields.cpp
    world_field_surface.cpp
    world_sdf.cpp
    world_rays.cpp
    world_contacts.cpp
    world_warnings.cpp
    world_instances.cpp
    world_colliders.cpp
    world_frames.cpp
    world_joints.cpp
    thin.cpp
    thin_near.cpp
    thin_bodies.cpp
    thin_joints.cpp
    world_water.cpp
    water_mesh.cpp
    water_held.cpp
    water_wakes.cpp
    thin_air.cpp
    thin_pairs.cpp
    thin_tear.cpp
    thin_colour.cpp
    thin_solver.cpp
    structure.cpp
    structure_build.cpp
    structure_solver.cpp
    structure_fracture.cpp
    event_tap.cpp
)

target_include_directories(bro_dynamics PUBLIC ${bro_SOURCE_DIR}/src)
# Box3D stays behind dynamics/world.h: nothing outside this directory includes its headers.
target_link_libraries(bro_dynamics PRIVATE box3d PUBLIC bromath)
target_compile_features(bro_dynamics PUBLIC cxx_std_20)

if(MSVC)
    target_compile_options(bro_dynamics PRIVATE /MP /permissive- /utf-8)
else()
    # As Box3D is built: a multiply and an add fused into one, as gcc and clang
    # do where the CPU has it (every arm64), steps a world differently there.
    target_compile_options(bro_dynamics PRIVATE -ffp-contract=off)
endif()

if(BRO_BUILD_TESTS)
    add_executable(bro_world_snapshot_test tests/test_world_snapshot.cpp)
    target_link_libraries(bro_world_snapshot_test PRIVATE bro_dynamics box3d)
    add_test(NAME bro_world_snapshot_test COMMAND bro_world_snapshot_test)
endif()
