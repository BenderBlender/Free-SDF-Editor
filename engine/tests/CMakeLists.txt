# engine/tests/CMakeLists.txt — Unit tests for SDF engine

# Fetch Catch2
include(FetchContent)
FetchContent_Declare(
    Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG v3.7.1
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(Catch2)

add_executable(engine_tests
    test_sdf_core.cpp
    test_world_transform.cpp
    test_boolean_fields.cpp
    test_oracle_validator.cpp
    test_first_hit_cases.cpp
    test_cell_intersection.cpp
    test_camera_event.cpp
    test_camera_quotient.cpp
    test_camera_dda.cpp
    test_camera_cell.cpp
    test_camera_native_prepare.cpp
    test_camera_scene_pack.cpp
    test_camera_ray.cpp
    test_edit_demo_scene.cpp
    ../bench/edit_demo_scene.cpp
    test_concept_scene.cpp
    test_atlas_dda.cpp
    test_resident_render_scene.cpp
    test_bench_guard.cpp
    test_rounded_shapes.cpp
    test_round_cone.cpp
    test_link_hex.cpp
    test_coin_stretched.cpp
    test_frustum_bicapsule.cpp
    test_primitive_bounds.cpp
    test_dirty_region.cpp
    test_edit_bvh.cpp
    test_edit_bvh_upload.cpp
    test_brick_program.cpp
    test_g5_cpu_fuzz.cpp
    test_brick_atlas_layout.cpp
    test_brick_round_culling.cpp
    test_oracle_native_scene.cpp
    ../bench/oracle_validator.cpp
    ../bench/oracle_native_scene.cpp
    ../bench/oracle_scene.cpp
)

target_link_libraries(engine_tests PRIVATE
    Catch2::Catch2WithMain
    sdf_engine
    bench_guard
    concept_scene_fixture
)

target_include_directories(engine_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../include
    ${CMAKE_CURRENT_SOURCE_DIR}/../third_party/hlslpp/include
)

# Catch2 discovery
list(APPEND CMAKE_MODULE_PATH ${catch2_SOURCE_DIR}/extras)
include(CTest)
include(Catch)
catch_discover_tests(engine_tests PROPERTIES TIMEOUT 15)

add_executable(check_slab_dda ../bench/offline/check_slab_dda.cpp)
target_include_directories(check_slab_dda PRIVATE ../bench ../shaders)
if(MSVC)
    target_compile_options(check_slab_dda PRIVATE /fp:strict)
endif()
add_test(NAME slab_dda_cpu COMMAND check_slab_dda)
set_tests_properties(slab_dda_cpu PROPERTIES TIMEOUT 15)

add_executable(guard_stall_child guard_stall_child.cpp)
target_link_libraries(guard_stall_child PRIVATE bench_guard)
add_test(NAME bench_guard_stall COMMAND ${CMAKE_COMMAND}
    "-DPROGRAM=$<TARGET_FILE:guard_stall_child>" -DMODE=stall -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_bench_limit.cmake")
add_test(NAME bench_guard_gpu COMMAND ${CMAKE_COMMAND}
    "-DPROGRAM=$<TARGET_FILE:sdf_oracle_bench>" -DMODE=gpu -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_bench_limit.cmake")
add_test(NAME bench_guard_fence COMMAND ${CMAKE_COMMAND}
    "-DPROGRAM=$<TARGET_FILE:guard_stall_child>" -DMODE=fence -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_bench_limit.cmake")
add_test(NAME bench_guard_default_budget COMMAND ${CMAKE_COMMAND}
    "-DPROGRAM=$<TARGET_FILE:guard_stall_child>" -DMODE=replay -P "${CMAKE_CURRENT_SOURCE_DIR}/expect_bench_limit.cmake")
set_tests_properties(bench_guard_stall bench_guard_gpu bench_guard_fence bench_guard_default_budget
    PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 12)

add_executable(lod_fp32_tests test_lod_fp32_renderer.cpp)
target_link_libraries(lod_fp32_tests PRIVATE bench_camera_frame oracle_atlas_fixture)
add_test(NAME lod_fp32_tests COMMAND lod_fp32_tests)
set_tests_properties(lod_fp32_tests PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 30)

add_executable(g3_dirty_tests test_g3_dirty_rebake.cpp)
target_link_libraries(g3_dirty_tests PRIVATE bench_camera_frame oracle_atlas_fixture)
add_test(NAME g3_dirty_tests COMMAND g3_dirty_tests)
set_tests_properties(g3_dirty_tests PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 45)

add_executable(g5_determinism_tests test_g5_determinism_fuzz.cpp)
target_link_libraries(g5_determinism_tests PRIVATE bench_camera_frame oracle_atlas_fixture)
add_test(NAME g5_determinism_tests COMMAND g5_determinism_tests)
set_tests_properties(g5_determinism_tests PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 60)

add_executable(engine_api_test test_engine_api.cpp)
target_link_libraries(engine_api_test PRIVATE sdf_runtime)
add_test(NAME engine_api_test COMMAND engine_api_test)
set_tests_properties(engine_api_test PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 60)

add_executable(normal_accuracy_g1_tests test_normal_accuracy_g1.cpp)
target_link_libraries(normal_accuracy_g1_tests PRIVATE bench_camera_frame oracle_atlas_fixture)
add_test(NAME normal_accuracy_g1_tests COMMAND normal_accuracy_g1_tests)
set_tests_properties(normal_accuracy_g1_tests PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 60)

add_executable(pen_strokes_g4_tests test_pen_strokes_g4.cpp)
target_link_libraries(pen_strokes_g4_tests PRIVATE bench_camera_frame oracle_atlas_fixture)
add_test(NAME pen_strokes_g4_tests COMMAND pen_strokes_g4_tests)
set_tests_properties(pen_strokes_g4_tests PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 90)

add_executable(export_obj_g8_tests test_export_obj_g8.cpp)
target_link_libraries(export_obj_g8_tests PRIVATE bench_camera_frame oracle_atlas_fixture)
add_test(NAME export_obj_g8_tests COMMAND export_obj_g8_tests)
set_tests_properties(export_obj_g8_tests PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 120)

add_executable(sdf_studio_viewport_hardware test_studio_viewport.cpp)
target_link_libraries(sdf_studio_viewport_hardware PRIVATE Catch2::Catch2WithMain sdf_studio_core)
add_test(NAME sdf_studio_viewport_hardware COMMAND sdf_studio_viewport_hardware)
set_tests_properties(sdf_studio_viewport_hardware PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 60)

add_executable(sdf_doc_test test_studio_doc.cpp)
target_link_libraries(sdf_doc_test PRIVATE Catch2::Catch2WithMain sdf_studio_doc bench_guard)
target_compile_definitions(sdf_doc_test PRIVATE
    SDF_FIXTURE_ROOT="${CMAKE_SOURCE_DIR}/Protoype/Magical/MagicaCSG-Demo/MagicaCSG-Demo"
)
add_test(NAME sdf_doc_test COMMAND sdf_doc_test)
set_tests_properties(sdf_doc_test PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 60)

add_executable(sdf_studio_workflow_test test_studio_workflow.cpp)
target_link_libraries(sdf_studio_workflow_test PRIVATE Catch2::Catch2WithMain sdf_studio_core bench_guard)
target_compile_definitions(sdf_studio_workflow_test PRIVATE
    SDF_FIXTURE_ROOT="${CMAKE_SOURCE_DIR}/Protoype/Magical/MagicaCSG-Demo/MagicaCSG-Demo"
    SDF_WORK_TMP_DIR="${CMAKE_SOURCE_DIR}/.work/tmp"
)
add_test(NAME sdf_studio_workflow_test COMMAND sdf_studio_workflow_test)
set_tests_properties(sdf_studio_workflow_test PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 60)

add_executable(sdf_studio_input_test test_studio_input.cpp)
target_link_libraries(sdf_studio_input_test PRIVATE Catch2::Catch2WithMain sdf_studio_core bench_guard)
add_test(NAME sdf_studio_input_test COMMAND sdf_studio_input_test)
set_tests_properties(sdf_studio_input_test PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 60)

add_executable(sdf_studio_materials_export_test test_studio_materials_export.cpp)
target_link_libraries(sdf_studio_materials_export_test PRIVATE Catch2::Catch2WithMain sdf_studio_core bench_guard)
target_compile_definitions(sdf_studio_materials_export_test PRIVATE
    SDF_FIXTURE_ROOT="${CMAKE_SOURCE_DIR}/Protoype/Magical/MagicaCSG-Demo/MagicaCSG-Demo"
    SDF_WORK_TMP_DIR="${CMAKE_SOURCE_DIR}/.work/tmp"
)
add_test(NAME sdf_studio_materials_export_test COMMAND sdf_studio_materials_export_test)
set_tests_properties(sdf_studio_materials_export_test PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 90)

add_executable(sdf_studio_creature_test test_studio_creature.cpp)
target_link_libraries(sdf_studio_creature_test PRIVATE Catch2::Catch2WithMain sdf_studio_core bench_guard)
target_compile_definitions(sdf_studio_creature_test PRIVATE
    SDF_WORK_TMP_DIR="${CMAKE_SOURCE_DIR}/.work/tmp"
)
add_test(NAME sdf_studio_creature_test COMMAND sdf_studio_creature_test)
set_tests_properties(sdf_studio_creature_test PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 60)

add_executable(sdf_studio_repro_00 test_studio_repro_00.cpp)
target_link_libraries(sdf_studio_repro_00 PRIVATE Catch2::Catch2WithMain sdf_studio_core bench_guard)
target_compile_definitions(sdf_studio_repro_00 PRIVATE
    SDF_WORK_TMP_DIR="${CMAKE_SOURCE_DIR}/.work/tmp"
)
add_test(NAME sdf_studio_repro_00 COMMAND sdf_studio_repro_00)
set_tests_properties(sdf_studio_repro_00 PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 60)

add_executable(sdf_studio_agent_test test_studio_agent.cpp)
target_link_libraries(sdf_studio_agent_test PRIVATE Catch2::Catch2WithMain sdf_studio_agent sdf_studio_core bench_guard ws2_32)
target_compile_definitions(sdf_studio_agent_test PRIVATE
    SDF_WORK_TMP_DIR="${CMAKE_SOURCE_DIR}/.work/tmp"
)
add_test(NAME sdf_studio_agent_test COMMAND sdf_studio_agent_test)
set_tests_properties(sdf_studio_agent_test PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 90)

add_executable(sdf_studio_tester_daemon EXCLUDE_FROM_ALL studio_ui_tester_daemon.cpp)
target_link_libraries(sdf_studio_tester_daemon PRIVATE sdf_studio_core ws2_32)


