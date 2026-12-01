cmake_minimum_required(VERSION 3.20)
project(SDF_Engine VERSION 0.1.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# DXC compiler path (from ENGINE_DESIGN.md §11)
set(DXC_PATH "" CACHE FILEPATH "Path to DXC shader compiler")
if(NOT EXISTS "${DXC_PATH}")
    find_program(SDF_DXC NAMES dxc HINTS "X:/_Soft_For_SDF/dxc-1.9.2609/bin/x64" "$ENV{WindowsSdkVerBinPath}/x64")
    if(SDF_DXC)
        set(DXC_PATH "${SDF_DXC}")
    else()
        set(DXC_PATH dxc)
    endif()
endif()

# Third-party dependencies: Dear ImGui, hlsl++, Eigen
add_library(imgui STATIC
    third_party/imgui/imgui.cpp
    third_party/imgui/imgui_draw.cpp
    third_party/imgui/imgui_tables.cpp
    third_party/imgui/imgui_widgets.cpp
    third_party/imgui/imgui_test_hooks.cpp
    third_party/imgui/backends/imgui_impl_win32.cpp
    third_party/imgui/backends/imgui_impl_dx12.cpp
)

target_include_directories(imgui PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui/backends
)

target_compile_definitions(imgui PUBLIC
    IMGUI_IMPL_WIN32_DISABLE_GAMEPAD
)

# hlsl++ is header-only
add_library(hlslpp INTERFACE)
target_include_directories(hlslpp INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/hlslpp/include
)

# Eigen is header-only
add_library(eigen INTERFACE)
target_include_directories(eigen INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/eigen
)

# sdf_core: header-only shared SDF evaluation (will be created in S1)
# add_library(sdf_core INTERFACE)
# target_include_directories(sdf_core INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)

# sdf_engine: main engine library
add_library(sdf_engine STATIC
    src/stub.cpp
    src/octree_atlas.cpp
    src/gpu_memory_manager.cpp
    src/voxelizer.cpp
    src/sdf_cpu_api.cpp
    src/sdf_bounds.cpp
    src/edit_bvh.cpp
    src/edit_bvh_upload.cpp
    src/brick_program.cpp
    src/dirty_region.cpp
    src/brick_atlas_layout.cpp
    src/render.cpp
    src/sdf_primitives_cpu.cpp
    src/sdf_reference.cpp
    src/brick_cache.cpp
    src/export_obj.cpp
    src/render_extras.cpp
)

target_include_directories(sdf_engine PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

target_link_libraries(sdf_engine PUBLIC
    imgui
    hlslpp
    eigen
    d3d12
    dxgi
    dxguid
)

# TODO S2+: add real engine sources

# sdf_bench: benchmark/test executable with Dear ImGui window
add_executable(sdf_bench WIN32
    bench/main.cpp
)

target_link_libraries(sdf_bench PRIVATE
    sdf_engine
    imgui
    hlslpp
    eigen
    d3d12.lib
    dxgi.lib
    d3dcompiler.lib
)

# Шейдер встроен в EXE: запуск из другой папки не подхватит старый CSO.
function(embed_compute TARGET SHADER SYMBOL)
    set(header "${CMAKE_CURRENT_BINARY_DIR}/${SYMBOL}.h")
    add_custom_command(
        OUTPUT "${header}"
        COMMAND "${DXC_PATH}" -T cs_6_0 -E CSMain -Ges -Gis -O3 -WX
                -Vn ${SYMBOL} -Fh "${header}" "${CMAKE_CURRENT_SOURCE_DIR}/${SHADER}"
        DEPENDS ${SHADER} shaders/sdf_core.hlsli ${ARGN}
        VERBATIM
    )
    target_sources(${TARGET} PRIVATE "${header}")
    target_include_directories(${TARGET} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
endfunction()

add_executable(sdf_sample_shapes EXCLUDE_FROM_ALL bench/offline/sample_shapes.cpp)
target_link_libraries(sdf_sample_shapes PRIVATE sdf_engine)

add_executable(edit_bvh_bench EXCLUDE_FROM_ALL bench/offline/edit_bvh_bench.cpp)
target_link_libraries(edit_bvh_bench PRIVATE sdf_engine)

add_executable(check_blend_band EXCLUDE_FROM_ALL bench/offline/check_blend_band.cpp)
target_link_libraries(check_blend_band PRIVATE sdf_engine)

add_library(bench_guard STATIC bench/bench_guard.cpp)
target_include_directories(bench_guard PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/bench")
add_library(bench_compute STATIC bench/compute_readback.cpp bench/bench_d3d12.cpp)
target_link_libraries(bench_compute PUBLIC d3d12 dxgi bench_guard)
add_executable(sdf_accuracy_test bench/sdf_accuracy_test.cpp bench/primitive_dispatch_check.cpp
    bench/operation_dispatch_check.cpp bench/world_transform_check.cpp)
embed_compute(sdf_accuracy_test bench/sdf_accuracy_cs.hlsl sdf_accuracy_bytecode bench/sdf_accuracy_cases.inc)
embed_compute(sdf_accuracy_test bench/primitive_dispatch_cs.hlsl primitive_dispatch_bytecode
    shaders/sdf_dispatch.hlsli include/sdf_primitive_ids.inc)
embed_compute(sdf_accuracy_test bench/operation_dispatch_cs.hlsl operation_dispatch_bytecode
    shaders/sdf_operations.hlsli include/sdf_operation_ids.inc)
embed_compute(sdf_accuracy_test bench/world_transform_cs.hlsl world_transform_bytecode
    shaders/sdf_transform.hlsli shaders/sdf_dispatch.hlsli include/sdf_primitive_ids.inc)
target_link_libraries(sdf_accuracy_test PRIVATE sdf_engine bench_compute)

add_executable(sdf_oracle_bench bench/oracle_bench.cpp bench/oracle_scene.cpp bench/oracle_validator.cpp)
embed_compute(sdf_oracle_bench shaders/oracle.hlsl oracle_bytecode)
target_link_libraries(sdf_oracle_bench PRIVATE bench_compute)

add_executable(edit_bvh_gpu_bench bench/edit_bvh_gpu_bench.cpp)
embed_compute(edit_bvh_gpu_bench bench/edit_bvh_query_cs.hlsl edit_bvh_query_bytecode shaders/edit_bvh.hlsli)
target_link_libraries(edit_bvh_gpu_bench PRIVATE sdf_engine bench_compute)

add_executable(brick_program_gpu_bench bench/brick_program_gpu_bench.cpp)
embed_compute(brick_program_gpu_bench bench/brick_program_gpu_cs.hlsl brick_program_gpu_bytecode
    shaders/brick_program.hlsli shaders/sdf_transform.hlsli shaders/sdf_dispatch.hlsli shaders/sdf_operations.hlsli
    include/sdf_primitive_ids.inc include/sdf_operation_ids.inc)
target_link_libraries(brick_program_gpu_bench PRIVATE sdf_engine bench_compute)

add_library(bench_atlas STATIC bench/atlas_texture_readback.cpp)
target_link_libraries(bench_atlas PUBLIC bench_compute)
embed_compute(bench_atlas shaders/bake.hlsl s4_atlas_bake_bytecode
    shaders/brick_atlas_layout.hlsli shaders/brick_atlas_access.hlsli shaders/brick_program.hlsli shaders/sdf_transform.hlsli
    shaders/sdf_dispatch.hlsli shaders/sdf_operations.hlsli include/sdf_primitive_ids.inc include/sdf_operation_ids.inc)
embed_compute(bench_atlas bench/brick_atlas_sample_cs.hlsl s4_atlas_sample_bytecode
    shaders/brick_atlas_layout.hlsli shaders/brick_atlas_access.hlsli)
target_include_directories(bench_atlas INTERFACE "${CMAKE_CURRENT_BINARY_DIR}")
add_executable(brick_atlas_gpu_bench bench/brick_atlas_gpu_bench.cpp)
target_link_libraries(brick_atlas_gpu_bench PRIVATE sdf_engine bench_atlas)
add_executable(atlas_surface_bench bench/atlas_surface_bench.cpp)
target_link_libraries(atlas_surface_bench PRIVATE sdf_engine bench_atlas)
add_executable(atlas_axis_bench bench/atlas_axis_bench.cpp bench/oracle_validator.cpp)
target_link_libraries(atlas_axis_bench PRIVATE sdf_engine bench_atlas)

add_executable(atlas_bake_1000_bench bench/atlas_bake_1000_bench.cpp)
target_link_libraries(atlas_bake_1000_bench PRIVATE sdf_engine bench_atlas)

add_library(oracle_atlas_fixture STATIC bench/oracle_atlas_fixture.cpp
    bench/oracle_native_scene.cpp bench/oracle_scene.cpp)
target_link_libraries(oracle_atlas_fixture PUBLIC sdf_engine bench_atlas)
add_executable(atlas_oracle_bake_bench bench/atlas_oracle_bake_bench.cpp)
target_link_libraries(atlas_oracle_bake_bench PRIVATE oracle_atlas_fixture)

add_library(bench_camera_frame STATIC
    src/engine.cpp
    bench/camera_frame_readback.cpp
    bench/fast_fp32_render.cpp
    bench/lod_fp32_render.cpp)
target_link_libraries(bench_camera_frame PUBLIC sdf_engine bench_compute)
add_library(sdf_runtime ALIAS bench_camera_frame)
set(camera_frame_shader_dependencies
    shaders/camera_render_layout.hlsli shaders/camera_ray.hlsli shaders/camera_cell.hlsli
    shaders/camera_dda.hlsli shaders/camera_event.hlsli shaders/camera_quotient.hlsli
    shaders/cell_intersection.hlsli)
embed_compute(bench_camera_frame shaders/render.hlsl render_bytecode ${camera_frame_shader_dependencies})
embed_compute(bench_camera_frame shaders/brick_summary_fp32.hlsl brick_summary_fp32_bytecode shaders/render_fp32_common.hlsli)
embed_compute(bench_camera_frame shaders/render_fp32.hlsl render_fp32_bytecode shaders/render_fp32_common.hlsli shaders/soderlund_cell.hlsli)
embed_compute(bench_camera_frame shaders/render_fp32_diag.hlsl render_fp32_diag_bytecode shaders/render_fp32.hlsl shaders/render_fp32_common.hlsli shaders/soderlund_cell.hlsli)
set(lod_common_dependencies shaders/brick_cache.hlsli shaders/brick_cache_lod_common.hlsli)
set(lod_sdf_dependencies shaders/sdf_core.hlsli shaders/sdf_transform.hlsli shaders/sdf_dispatch.hlsli shaders/sdf_operations.hlsli)
embed_compute(bench_camera_frame shaders/lod_evict_lru_cs.hlsl lod_evict_lru_bytecode ${lod_common_dependencies})
embed_compute(bench_camera_frame shaders/lod_request_prep_cs.hlsl lod_request_prep_bytecode ${lod_common_dependencies})
embed_compute(bench_camera_frame shaders/lod_select_programs_cs.hlsl lod_select_programs_bytecode ${lod_common_dependencies} shaders/edit_bvh.hlsli ${lod_sdf_dependencies})
embed_compute(bench_camera_frame shaders/lod_select_programs_basic_cs.hlsl lod_select_programs_basic_bytecode shaders/lod_select_programs_cs.hlsl ${lod_common_dependencies} shaders/edit_bvh.hlsli ${lod_sdf_dependencies})
embed_compute(bench_camera_frame shaders/lod_bake_bricks_cs.hlsl lod_bake_bricks_bytecode ${lod_common_dependencies} ${lod_sdf_dependencies})
embed_compute(bench_camera_frame shaders/lod_bake_bricks_basic_cs.hlsl lod_bake_bricks_basic_bytecode shaders/lod_bake_bricks_cs.hlsl ${lod_common_dependencies} ${lod_sdf_dependencies})
embed_compute(bench_camera_frame shaders/render_fp32_lod.hlsl render_fp32_lod_bytecode ${lod_common_dependencies} shaders/soderlund_cell.hlsli shaders/normals.hlsli)
embed_compute(bench_camera_frame shaders/render_fp32_lod_diag.hlsl render_fp32_lod_diag_bytecode shaders/render_fp32_lod.hlsl ${lod_common_dependencies} shaders/soderlund_cell.hlsli shaders/normals.hlsli)
embed_compute(bench_camera_frame shaders/lod_shade_material_cs.hlsl lod_shade_material_bytecode ${lod_common_dependencies} shaders/edit_bvh.hlsli shaders/normals.hlsli ${lod_sdf_dependencies})
embed_compute(bench_camera_frame shaders/lod_ssao_cs.hlsl lod_ssao_bytecode ${lod_common_dependencies} shaders/normals.hlsli shaders/brick_cache.hlsli)
embed_compute(bench_camera_frame shaders/lod_path_render_cs.hlsl lod_path_render_bytecode ${lod_common_dependencies} shaders/edit_bvh.hlsli shaders/normals.hlsli ${lod_sdf_dependencies})
embed_compute(bench_camera_frame shaders/lod_denoise_cs.hlsl lod_denoise_bytecode ${lod_common_dependencies} shaders/brick_cache.hlsli)
embed_compute(bench_camera_frame shaders/render_fp32_error_cs.hlsl render_fp32_error_bytecode ${lod_common_dependencies} ${lod_sdf_dependencies})
embed_compute(bench_camera_frame shaders/render_fp32_error_basic_cs.hlsl render_fp32_error_basic_bytecode shaders/render_fp32_error_cs.hlsl ${lod_common_dependencies} ${lod_sdf_dependencies})
embed_compute(bench_camera_frame shaders/lod_request_commit_cs.hlsl lod_request_commit_bytecode ${lod_common_dependencies} shaders/brick_cache.hlsli)
embed_compute(bench_camera_frame shaders/lod_rehash_compact_cs.hlsl lod_rehash_compact_bytecode ${lod_common_dependencies} shaders/brick_cache.hlsli)
embed_compute(bench_camera_frame shaders/lod_invalidate_dirty_cs.hlsl lod_invalidate_dirty_bytecode ${lod_common_dependencies} shaders/brick_cache.hlsli)
embed_compute(bench_camera_frame shaders/lod_invalidate_commit_cs.hlsl lod_invalidate_commit_bytecode ${lod_common_dependencies} shaders/brick_cache.hlsli)
embed_compute(bench_camera_frame shaders/lod_verify_k4_hash_cs.hlsl lod_verify_k4_hash_bytecode ${lod_common_dependencies} shaders/brick_cache.hlsli)
target_include_directories(bench_camera_frame INTERFACE "${CMAKE_CURRENT_BINARY_DIR}")
add_executable(render_bench bench/render_bench.cpp bench/oracle_validator.cpp)
target_link_libraries(render_bench PRIVATE oracle_atlas_fixture bench_camera_frame bcrypt)
embed_compute(render_bench shaders/render_preview.hlsl render_preview_bytecode
    shaders/render.hlsl ${camera_frame_shader_dependencies})
embed_compute(render_bench shaders/render_viewport.hlsl render_viewport_bytecode
    shaders/render_preview.hlsl shaders/render.hlsl ${camera_frame_shader_dependencies})
embed_compute(render_bench shaders/render_viewport_slab.hlsl render_viewport_slab_bytecode
    shaders/render_viewport.hlsl shaders/render_preview.hlsl shaders/render.hlsl
    ${camera_frame_shader_dependencies})
embed_compute(bench_camera_frame shaders/render_viewport_slab_wide.hlsl render_viewport_slab_wide_bytecode
    shaders/render_viewport_slab.hlsl shaders/render_viewport.hlsl shaders/render_preview.hlsl shaders/render.hlsl
    ${camera_frame_shader_dependencies})
foreach(stage first_unknown resume)
    embed_compute(render_bench shaders/render_viewport_${stage}.hlsl render_viewport_${stage}_bytecode
        shaders/camera_continuation.hlsli shaders/render_viewport_slab_wide.hlsl
        shaders/render_viewport_slab.hlsl shaders/render_viewport.hlsl shaders/render_preview.hlsl shaders/render.hlsl
        ${camera_frame_shader_dependencies})
endforeach()
embed_compute(bench_camera_frame shaders/slab_classify.hlsl slab_classify_bytecode
    shaders/slab_clip.hlsli shaders/camera_render_layout.hlsli shaders/camera_event.hlsli)
embed_compute(bench_camera_frame shaders/slab_append.hlsl slab_append_bytecode)
add_executable(camera_display_bench bench/camera_display_bench.cpp)
target_link_libraries(camera_display_bench PRIVATE bench_camera_frame)
add_test(NAME camera_display_hardware COMMAND camera_display_bench)
set_tests_properties(camera_display_hardware PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 20)
foreach(view ortho perspective)
    add_test(NAME camera_frame_${view}_hardware COMMAND ${CMAKE_COMMAND}
        "-DPROGRAM=$<TARGET_FILE:render_bench>" "-DVIEW=${view}"
        "-DDUMP_ROOT=${CMAKE_BINARY_DIR}/camera-frame-tests/$<CONFIG>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_camera_frame.cmake")
    set_tests_properties(camera_frame_${view}_hardware PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 20)
endforeach()
foreach(mode preview viewport)
    add_test(NAME camera_frame_${mode}_ortho_hardware COMMAND ${CMAKE_COMMAND}
        "-DPROGRAM=$<TARGET_FILE:render_bench>" "-DVIEW=ortho" "-DMODE=${mode}"
        "-DDUMP_ROOT=${CMAKE_BINARY_DIR}/camera-frame-${mode}-tests/$<CONFIG>"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_camera_frame.cmake")
    set_tests_properties(camera_frame_${mode}_ortho_hardware PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 20)
endforeach()

add_test(NAME camera_frame_viewport_tiled_hardware COMMAND ${CMAKE_COMMAND}
    "-DPROGRAM=$<TARGET_FILE:render_bench>" -DVIEW=ortho -DMODE=viewport -DTILE_PIXELS=257
    "-DDUMP_ROOT=${CMAKE_BINARY_DIR}/camera-frame-viewport-tiled-tests/$<CONFIG>"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/run_camera_frame.cmake")
set_tests_properties(camera_frame_viewport_tiled_hardware PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 20)

add_library(concept_scene_fixture STATIC bench/concept_scene.cpp)
target_link_libraries(concept_scene_fixture PUBLIC sdf_engine)
target_include_directories(concept_scene_fixture PUBLIC bench)
add_executable(concept_scene_bench bench/concept_scene_bench.cpp)
target_link_libraries(concept_scene_bench PRIVATE concept_scene_fixture bench_atlas)
foreach(level blockout detailed stress)
    add_test(NAME concept_${level}_hardware COMMAND concept_scene_bench --level ${level}
        --dump "${CMAKE_BINARY_DIR}/concept-scene-tests/$<CONFIG>/${level}")
    set_tests_properties(concept_${level}_hardware PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 20)
endforeach()

add_executable(oracle_frame_bench bench/oracle_frame_bench.cpp
    bench/oracle_native_scene.cpp bench/oracle_scene.cpp bench/oracle_validator.cpp)
target_link_libraries(oracle_frame_bench PRIVATE sdf_engine bench_atlas)
embed_compute(oracle_frame_bench bench/oracle_frame_cs.hlsl oracle_frame_bytecode
    bench/s2_first_hit.hlsli
    shaders/brick_atlas_access.hlsli shaders/brick_program.hlsli shaders/sdf_transform.hlsli
    shaders/sdf_dispatch.hlsli shaders/sdf_operations.hlsli include/sdf_primitive_ids.inc include/sdf_operation_ids.inc)

add_executable(first_hit_gpu_bench bench/first_hit_gpu_bench.cpp
    bench/oracle_native_scene.cpp bench/oracle_validator.cpp)
target_link_libraries(first_hit_gpu_bench PRIVATE sdf_engine bench_compute)
embed_compute(first_hit_gpu_bench bench/first_hit_gpu_cs.hlsl first_hit_gpu_bytecode bench/s2_first_hit.hlsli)

add_executable(cell_intersection_bench bench/cell_intersection_bench.cpp)
target_link_libraries(cell_intersection_bench PRIVATE bench_compute)
embed_compute(cell_intersection_bench bench/cell_intersection_cs.hlsl cell_intersection_bytecode
    shaders/cell_intersection.hlsli)
if(MSVC)
    target_compile_options(cell_intersection_bench PRIVATE /fp:strict)
endif()

add_executable(camera_event_bench bench/camera_event_bench.cpp)
target_link_libraries(camera_event_bench PRIVATE bench_compute)
embed_compute(camera_event_bench bench/camera_event_cs.hlsl camera_event_bytecode
    shaders/camera_event.hlsli)
if(MSVC)
    target_compile_options(camera_event_bench PRIVATE /fp:strict)
endif()

add_executable(camera_quotient_bench bench/camera_quotient_bench.cpp)
target_link_libraries(camera_quotient_bench PRIVATE bench_compute)
embed_compute(camera_quotient_bench bench/camera_quotient_cs.hlsl camera_quotient_bytecode
    shaders/camera_quotient.hlsli shaders/camera_event.hlsli)
if(MSVC)
    target_compile_options(camera_quotient_bench PRIVATE /fp:strict)
endif()

add_executable(camera_dda_bench bench/camera_dda_bench.cpp)
target_link_libraries(camera_dda_bench PRIVATE bench_compute)
embed_compute(camera_dda_bench bench/camera_dda_cs.hlsl camera_dda_bytecode
    bench/camera_dda_trace.hlsli shaders/camera_dda.hlsli shaders/camera_event.hlsli)
if(MSVC)
    target_compile_options(camera_dda_bench PRIVATE /fp:strict)
endif()

add_executable(camera_cell_bench bench/camera_cell_bench.cpp)
target_link_libraries(camera_cell_bench PRIVATE bench_compute)
embed_compute(camera_cell_bench bench/camera_cell_cs.hlsl camera_cell_bytecode
    bench/camera_cell_trace.hlsli shaders/camera_cell.hlsli shaders/camera_dda.hlsli
    shaders/camera_quotient.hlsli shaders/camera_event.hlsli shaders/cell_intersection.hlsli)
if(MSVC)
    target_compile_options(camera_cell_bench PRIVATE /fp:strict)
endif()

add_executable(atlas_dispatch_bench bench/atlas_dispatch_bench.cpp)
target_link_libraries(atlas_dispatch_bench PRIVATE sdf_engine bench_atlas)
embed_compute(atlas_dispatch_bench bench/atlas_dispatch_cs.hlsl atlas_dispatch_bytecode)
add_executable(atlas_dispatch_contract_test tests/atlas_dispatch_contract_test.cpp)
target_link_libraries(atlas_dispatch_contract_test PRIVATE bench_atlas)

add_executable(atlas_traversal_bench bench/atlas_traversal_bench.cpp)
target_link_libraries(atlas_traversal_bench PRIVATE sdf_engine bench_atlas)
embed_compute(atlas_traversal_bench bench/atlas_fixture_bake_cs.hlsl atlas_fixture_bake_bytecode
    bench/atlas_traversal_layout.hlsli shaders/brick_atlas_access.hlsli)
embed_compute(atlas_traversal_bench bench/atlas_traversal_cs.hlsl atlas_traversal_bytecode
    bench/atlas_traversal_layout.hlsli shaders/brick_atlas_access.hlsli
    shaders/atlas_dda.hlsli shaders/cell_intersection.hlsli)
if(MSVC)
    target_compile_options(atlas_traversal_bench PRIVATE /fp:strict)
endif()
foreach(section roundtrip traversal negative)
    add_test(NAME atlas_${section}_hardware COMMAND atlas_traversal_bench ${section})
    set_tests_properties(atlas_${section}_hardware PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 20)
endforeach()

# Helper function for HLSL shader compilation
function(add_hlsl_shader TARGET SHADER_FILE SHADER_TYPE ENTRY_POINT OUTPUT_NAME)
    get_filename_component(SHADER_NAME ${SHADER_FILE} NAME_WE)
    set(OUTPUT_FILE "${CMAKE_CURRENT_BINARY_DIR}/shaders/${OUTPUT_NAME}.cso")

    add_custom_command(
        OUTPUT ${OUTPUT_FILE}
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/shaders"
        COMMAND ${DXC_PATH} -T ${SHADER_TYPE}_6_5 -E ${ENTRY_POINT} -HV 2021 -Gis -O3 -WX -Zi -Qembed_debug -Fo ${OUTPUT_FILE} ${CMAKE_CURRENT_SOURCE_DIR}/${SHADER_FILE}
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/${SHADER_FILE}
        COMMENT "Compiling HLSL shader ${SHADER_FILE}"
        VERBATIM
    )

    target_sources(${TARGET} PRIVATE ${OUTPUT_FILE})
endfunction()

# Tests
enable_testing()
add_test(NAME sdf_g6_hardware COMMAND sdf_accuracy_test)
add_test(NAME sdf_oracle_hardware COMMAND sdf_oracle_bench 1000 128)
add_test(NAME edit_bvh_gpu_hardware COMMAND edit_bvh_gpu_bench)
add_test(NAME brick_program_gpu_hardware COMMAND brick_program_gpu_bench)
add_test(NAME brick_atlas_gpu_hardware COMMAND brick_atlas_gpu_bench)
add_test(NAME atlas_surface_hardware COMMAND atlas_surface_bench)
add_test(NAME atlas_axis_data_hardware COMMAND atlas_axis_bench)
add_test(NAME atlas_bake_1000_hardware COMMAND atlas_bake_1000_bench)
add_test(NAME atlas_oracle_bake_hardware COMMAND atlas_oracle_bake_bench)
add_test(NAME oracle_frame_hardware COMMAND oracle_frame_bench --width 64)
add_test(NAME first_hit_gpu_hardware COMMAND first_hit_gpu_bench)
set_tests_properties(first_hit_gpu_hardware PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 20)
add_test(NAME cell_intersection_hardware COMMAND cell_intersection_bench)
set_tests_properties(cell_intersection_hardware PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 20)
add_test(NAME camera_event_hardware COMMAND camera_event_bench)
set_tests_properties(camera_event_hardware PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 20)
add_test(NAME camera_quotient_hardware COMMAND camera_quotient_bench)
set_tests_properties(camera_quotient_hardware PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 20)
add_test(NAME camera_dda_hardware COMMAND camera_dda_bench)
set_tests_properties(camera_dda_hardware PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 20)
add_test(NAME camera_cell_hardware COMMAND camera_cell_bench)
set_tests_properties(camera_cell_hardware PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 20)
add_test(NAME atlas_dispatch_hardware COMMAND atlas_dispatch_bench)
add_test(NAME atlas_dispatch_contract COMMAND atlas_dispatch_contract_test)
set_tests_properties(sdf_g6_hardware sdf_oracle_hardware edit_bvh_gpu_hardware brick_program_gpu_hardware
    brick_atlas_gpu_hardware atlas_surface_hardware atlas_axis_data_hardware atlas_bake_1000_hardware atlas_oracle_bake_hardware
    oracle_frame_hardware atlas_dispatch_hardware
    PROPERTIES RESOURCE_LOCK sdf_gpu TIMEOUT 20)

# SDF-Studio (P-005): SceneDocument / .mcsg codec / Compiler, core runtime, and Win32 app
add_library(sdf_studio_doc STATIC
    studio/doc/scene_document.cpp
    studio/doc/mcsg_codec.cpp
    studio/doc/contour_builder.cpp
    studio/doc/document_compiler.cpp
    studio/doc/studio_history.cpp
    studio/doc/studio_clipboard.cpp
    studio/rig/creature_rig.cpp
    studio/kitbash/kitbash_library.cpp
    studio/kitbash/kitbash_builtins.cpp
    studio/studio_camera.cpp
    studio/agent/agent_json.cpp
)
target_include_directories(sdf_studio_doc PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/studio
)
target_link_libraries(sdf_studio_doc PUBLIC
    sdf_runtime
    hlslpp
    dwrite
)

add_library(sdf_studio_core STATIC
    studio/studio_icons.cpp
    studio/studio_gizmo.cpp
    studio/studio_host.cpp
    studio/studio_app.cpp
    studio/studio_live_server.cpp
    studio/kitbash/kitbash_thumbnails.cpp
    studio/input/space_nav_hid.cpp
    studio/input/pen_stroke_machine.cpp
)
embed_compute(sdf_studio_core shaders/studio_viewport_overlay_cs.hlsl studio_viewport_overlay_bytecode
    shaders/brick_cache_lod_common.hlsli shaders/brick_cache.hlsli shaders/normals.hlsli)
target_include_directories(sdf_studio_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/studio
    ${CMAKE_CURRENT_BINARY_DIR}
)
target_link_libraries(sdf_studio_core PUBLIC
    sdf_studio_doc
    sdf_runtime
    imgui
    hlslpp
    d3d12
    dxgi
    dxguid
    d3dcompiler
    comdlg32
    windowscodecs
    ws2_32
)

add_executable(sdf_studio WIN32
    studio/main.cpp
)
target_link_libraries(sdf_studio PRIVATE
    sdf_studio_core
)

add_library(sdf_studio_agent STATIC
    studio/agent/qa_inspector.cpp
    studio/agent/agent_session.cpp
    studio/agent/agent_session_tools.cpp
)
target_include_directories(sdf_studio_agent PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/studio
)
target_link_libraries(sdf_studio_agent PUBLIC
    sdf_studio_doc
    sdf_runtime
    ws2_32
)

add_executable(sdf_studio_cli
    studio/agent/cli_main.cpp
)
target_link_libraries(sdf_studio_cli PRIVATE
    sdf_studio_agent
)

add_subdirectory(tests)
