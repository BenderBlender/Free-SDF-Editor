# Benchmark harness with ImGui window
add_executable(sdfbench
    main.cpp
    edit_demo_window.cpp
    ../engine/bench/edit_demo_scene.cpp
    ../engine/bench/edit_demo_bake.cpp
)

target_link_libraries(sdfbench PRIVATE
    sdf_engine
    imgui
    bench_camera_frame
    bench_atlas
    shell32
)
target_compile_options(sdfbench PRIVATE /utf-8)

# Windows subsystem
set_target_properties(sdfbench PROPERTIES
    WIN32_EXECUTABLE TRUE
)
