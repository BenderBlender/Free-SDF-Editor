#pragma once

#include "bench_guard.h"
#include "render.h"
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

// Geometry input — восемь raw binary32 слов, без промежуточного округления.
using CameraFrameRawRay = std::array<uint32_t, 8>;
enum class CameraFrameFormat { Diagnostic, Viewport };
struct CameraSlabShaders {
    std::span<const uint8_t> classify, append;
    bool wide_trace = false;
    std::span<const uint8_t> resume{};
};
inline constexpr uint32_t camera_viewport_resident_output_cap = 64u * 1024u * 1024u;
inline constexpr uint32_t camera_viewport_tile_pixel_limit = 65535u;

struct CameraFrameSample {
    double frame_wall_ms = 0;
    double upload_gpu_ms = 0, render_gpu_ms = 0, readback_gpu_ms = 0;
    double slab_classify_gpu_ms = 0, slab_append_gpu_ms = 0;
    double prefix_gpu_ms = 0, resume_gpu_ms = 0;
    double pipeline_setup_ms = 0, resource_setup_ms = 0;
    double readback_cpu_ms = 0, submit_wall_ms = 0;
    bool packets_equal = false;
};

struct CameraFrameResult {
    std::vector<uint32_t> packets;
    // Только диагностический прогон читает причину завершения первой отложенной ячейки.
    std::vector<uint32_t> continuation_states;
    std::vector<int16_t> uploaded_atlas;
    std::vector<std::byte> input_bytes;
    bool raw_upload_equal = false;
    double pipeline_setup_ms = 0;
    double resource_setup_ms = 0;
    double upload_gpu_ms = 0;
    double render_gpu_ms = 0;
    double prefix_gpu_ms = 0, resume_gpu_ms = 0;
    uint32_t prefix_batches = 0, resume_batches = 0;
    uint32_t prefix_max_groups = 0, resume_max_groups = 0;
    double slab_classify_gpu_ms = 0, slab_append_gpu_ms = 0, slab_counter_gpu_ms = 0;
    uint32_t slab_classify_batches = 0, slab_append_batches = 0;
    uint32_t slab_survivors = 0, slab_empty_tiles = 0, slab_full_tiles = 0;
    double max_render_batch_ms = 0;
    uint32_t render_batches = 0;
    uint32_t max_dispatched_groups = 0;
    uint32_t trace_group_threads = 0;
    uint32_t viewport_tile_count = 0;
    uint32_t viewport_readback_chunks = 0;
    uint32_t viewport_max_tile_pixels = 0;
    double readback_gpu_ms = 0;
    double readback_cpu_ms = 0;
    double submit_wall_ms = 0;
    double frame_wall_ms = 0, fixture_to_frame_wall_ms = 0;
    std::vector<CameraFrameSample> samples;
};

// Raw atlas и summaries берутся только из одного immutable pack. Equality
// полного raw readback проверяется до первого render dispatch этого snapshot.
// Плитки доступны для Viewport. При большом каноническом входе input_bytes пуст.
CameraFrameResult camera_frame_readback(BenchGpuBudget& budget,
    const sdf::PackedCameraScene& scene, std::span<const uint8_t> shader,
    std::span<const CameraFrameRawRay> rays, std::span<const uint32_t, 13> display_words,
    std::span<const uint8_t> matcap_rgba, uint32_t width, uint32_t height, uint32_t tau_power,
    CameraFrameFormat format = CameraFrameFormat::Diagnostic, uint32_t tile_pixels = 0,
    CameraSlabShaders slab = {});

// The result holds the cold frame. Samples include it and every subsequent
// frame on the same D3D12 device and immutable scene resources.
CameraFrameResult camera_frame_series(BenchGpuBudget& budget,
    const sdf::PackedCameraScene& scene, std::span<const uint8_t> shader,
    std::span<const CameraFrameRawRay> rays, std::span<const uint32_t, 13> display_words,
    std::span<const uint8_t> matcap_rgba, uint32_t width, uint32_t height, uint32_t tau_power,
    CameraFrameFormat format, uint32_t tile_pixels, CameraSlabShaders slab, uint32_t repeat_frames);

// Scene, shader bytecode and matcap must outlive the session. Each call renders
// a complete tiled viewport for the supplied rays and display basis.
class CameraViewportSession {
public:
    CameraViewportSession(const sdf::PackedCameraScene& scene, std::span<const uint8_t> shader,
        std::span<const uint8_t> matcap_rgba, uint32_t width, uint32_t height,
        uint32_t tau_power, uint32_t tile_pixels, CameraSlabShaders slab = {});
    ~CameraViewportSession();
    // Rebuild scene resources on the next render and retain the device and PSOs.
    void set_scene(const sdf::PackedCameraScene& scene);
    CameraFrameResult render(BenchGpuBudget& budget, std::span<const CameraFrameRawRay> rays,
        std::span<const uint32_t, 13> display_words);
private:
    struct State;
    std::unique_ptr<State> state_;
};
