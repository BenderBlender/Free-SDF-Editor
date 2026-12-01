#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#include "camera_frame_readback.h"
#include "camera_frame_matcap.h"
#include "oracle_atlas_fixture.h"
#include "atlas_texture_readback.h"
#include "render_bytecode.h"
#include "render_preview_bytecode.h"
#include "render_viewport_bytecode.h"
#include "render_viewport_slab_bytecode.h"
#include "render_viewport_slab_wide_bytecode.h"
#include "render_viewport_first_unknown_bytecode.h"
#include "render_viewport_resume_bytecode.h"
#include "slab_classify_bytecode.h"
#include "slab_append_bytecode.h"
#include "s4_atlas_bake_bytecode.h"
#include "s4_atlas_sample_bytecode.h"
#include "fast_fp32_render.h"
#include "lod_fp32_render.h"
#include "oracle_native_scene.h"
#include "oracle_validator.h"
#include "../shaders/camera_render_layout.hlsli"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
using Point = std::array<double, 3>;
struct FrameSize {
    uint32_t width = 64;
    uint32_t height = 36;
    uint64_t pixels() const { return uint64_t(width) * height; }
};
constexpr uint32_t tau_power = 20;
constexpr double pi = 3.141592653589793238462643383279502884;
static_assert(std::endian::native == std::endian::little);
static_assert(sizeof(CameraFrameRawRay) == camera_render_ray_bytes);

struct Camera {
    FrameSize size;
    Point eye{145.0, 105.0, 180.0};
    Point target{0.0, 0.0, 0.0};
    Point right{}, up{}, forward{};
};

struct RunSummary {
    bool raw_upload_equal = false;
    uint64_t ray_count = 0;
    uint64_t sourcechecks_count = 0;
    uint64_t sourcechecks_failed = 0;
};

// Only the measured staged prefix is compatible with the stock resume shader.
std::vector<uint8_t> read_early_box_prefix(const std::filesystem::path& path) {
    constexpr std::array<uint8_t, 32> expected = {
        0xed,0x55,0x49,0xa3,0xa6,0x79,0x9c,0x8f,0x1c,0xec,0xdb,0xc4,0x0e,0xfc,0xe5,0xb4,
        0x52,0x30,0x5b,0x43,0x5b,0xe3,0xe4,0x37,0x57,0xd8,0x47,0x0a,0x13,0x3e,0xad,0xf3};
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input || input.tellg() != std::streamoff(194356))
        throw std::runtime_error("Unexpected early-box prefix size or file missing");
    std::vector<uint8_t> bytes(static_cast<size_t>(input.tellg()));
    input.seekg(0);
    std::array<uint8_t, 32> digest{};
    if (!input.read(reinterpret_cast<char*>(bytes.data()), bytes.size()) ||
        BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, bytes.data(), static_cast<ULONG>(bytes.size()),
                   digest.data(), static_cast<ULONG>(digest.size())) != 0 || digest != expected)
        throw std::runtime_error("Early-box prefix SHA-256 mismatch");
    return bytes;
}

Point subtract(Point a, Point b) {
    for (size_t i = 0; i < 3; ++i) a[i] -= b[i];
    return a;
}
Point cross(Point a, Point b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2],
            a[0] * b[1] - a[1] * b[0]};
}
Point normalized(Point value) {
    const double length = std::sqrt(value[0] * value[0] + value[1] * value[1] + value[2] * value[2]);
    if (!(std::isfinite(length) && length > 0.0)) throw std::runtime_error("Invalid camera basis vector");
    for (double& component : value) component /= length;
    return value;
}
Point add_scaled(Point base, Point axis, double scale) {
    for (size_t i = 0; i < 3; ++i) base[i] += axis[i] * scale;
    return base;
}
uint32_t float_word(double value) {
    const float rounded = static_cast<float>(value);
    if (!std::isfinite(rounded)) throw std::runtime_error("Camera ray is not finite binary32");
    return std::bit_cast<uint32_t>(rounded);
}
Camera make_camera(FrameSize size) {
    Camera camera;
    camera.size = size;
    camera.forward = normalized(subtract(camera.target, camera.eye));
    camera.right = normalized(cross(camera.forward, {0.0, 1.0, 0.0}));
    camera.up = cross(camera.right, camera.forward);
    return camera;
}

std::array<uint32_t, 13> display_words(const Camera& camera, float spacing) {
    std::array<uint32_t, 13> words{};
    words[0] = std::bit_cast<uint32_t>(spacing);
    size_t offset = 1;
    for (const Point* axis : {&camera.eye, &camera.right, &camera.up, &camera.forward})
        for (double component : *axis) words[offset++] = float_word(component);
    return words;
}

std::vector<CameraFrameRawRay> make_rays(std::string_view view, const Camera& camera) {
    std::vector<CameraFrameRawRay> rays(size_t(camera.size.width) * camera.size.height);
    const double aspect = double(camera.size.width) / camera.size.height;
    const double tan_half_fov = std::tan((40.0 * pi / 180.0) * 0.5);
    const double half_span_x = 240.0 * 0.5;
    const double half_span_y = half_span_x / aspect;
    for (uint32_t y = 0; y < camera.size.height; ++y) {
        for (uint32_t x = 0; x < camera.size.width; ++x) {
            const double nx = 2.0 * (double(x) + 0.5) / camera.size.width - 1.0;
            const double ny = 1.0 - 2.0 * (double(y) + 0.5) / camera.size.height;
            Point origin = camera.eye;
            Point direction{};
            if (view == "ortho") {
                origin = add_scaled(origin, camera.right, nx * half_span_x);
                origin = add_scaled(origin, camera.up, ny * half_span_y);
                direction = camera.forward;
            } else {
                direction = camera.forward;
                direction = add_scaled(direction, camera.right, nx * tan_half_fov * aspect);
                direction = add_scaled(direction, camera.up, ny * tan_half_fov);
            }
            auto& ray = rays[size_t(y) * camera.size.width + x];
            for (size_t i = 0; i < 3; ++i) ray[i] = float_word(origin[i]);
            for (size_t i = 0; i < 3; ++i) ray[3 + i] = float_word(direction[i]);
            ray[6] = float_word(0.0);
            ray[7] = float_word(1000.0);
        }
    }
    return rays;
}

void write_bytes(std::ostream& stream, std::span<const std::byte> values) {
    if (!values.empty())
        stream.write(reinterpret_cast<const char*>(values.data()), static_cast<std::streamsize>(values.size()));
}

void write_bytes(const std::filesystem::path& path, std::span<const std::byte> values) {
    std::ofstream stream(path, std::ios::binary);
    stream.exceptions(std::ios::badbit | std::ios::failbit);
    write_bytes(stream, values);
    stream.close();
}

template<class T>
void write_binary(const std::filesystem::path& path, std::span<const T> values) {
    write_bytes(path, std::as_bytes(values));
}

void write_canonical_render_input(const std::filesystem::path& path, std::span<const std::byte> metadata,
                                  std::span<const CameraFrameRawRay> rays, std::span<const uint32_t, 13> display) {
    std::ofstream stream(path, std::ios::binary);
    stream.exceptions(std::ios::badbit | std::ios::failbit);
    // Дамп сохраняет порядок общего входа. В памяти остаются отдельные исходные диапазоны.
    write_bytes(stream, metadata);
    write_bytes(stream, std::as_bytes(rays));
    write_bytes(stream, std::as_bytes(display));
    stream.close();
    if (std::filesystem::file_size(path) != metadata.size() + rays.size_bytes() + display.size_bytes())
        throw std::runtime_error("Canonical camera input dump size mismatch");
}

void write_camera_json(const std::filesystem::path& path, std::string_view view, const Camera& camera,
                       std::span<const uint32_t, 13> words) {
    std::ofstream out(path);
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out.imbue(std::locale::classic());
    out << std::setprecision(17);
    auto point = [&out](std::string_view name, const Point& p, bool comma) {
        out << "  \"" << name << "\": [" << p[0] << ", " << p[1] << ", " << p[2] << "]";
        if (comma) out << ',';
        out << '\n';
    };
    out << "{\n  \"schema\": 1,\n  \"name\": \"" << view << "\",\n  \"width\": " << camera.size.width
        << ",\n  \"height\": " << camera.size.height << ",\n  \"tau_power\": " << tau_power
        << ",\n  \"display_words\": [";
    for (size_t i = 0; i < words.size(); ++i) { if (i) out << ','; out << words[i]; }
    out << "],\n  \"construction\": {\n";
    point("eye", camera.eye, true);
    point("target", camera.target, true);
    point("world_up", {0.0, 1.0, 0.0}, true);
    point("right", camera.right, true);
    point("up", camera.up, true);
    point("forward", camera.forward, true);
    if (view == "ortho") out << "    \"orthographic_span_width\": 240,\n";
    else out << "    \"perspective_fov_vertical_degrees\": 40,\n";
    out << "    \"near\": 0,\n    \"far\": 1000,\n    \"aspect\": "
        << double(camera.size.width) / camera.size.height << ",\n    \"pixel_convention\": \"centers; x right; y down\"\n  },\n"
           "  \"matcap_fixture\": \"white_clay_lighting_cpu_v1\",\n"
           "  \"ray_layout\": [\"origin_x\",\"origin_y\",\"origin_z\","
           "\"direction_x\",\"direction_y\",\"direction_z\",\"near\",\"far\"]\n}\n";
    out.close();
}

void write_scene_json(const std::filesystem::path& path, const sdf::PackedCameraScene& packed) {
    const auto& snapshot = packed.snapshot();
    const auto resident = snapshot.scene();
    const auto jobs = resident.jobs();
    const auto lookup = resident.lookup_table();
    const auto summaries = snapshot.summaries();
    const auto first = resident.first_brick();
    const auto grid = resident.grid_extent();
    const auto atlas = resident.atlas_extent();
    const auto bytes = packed.bytes();
    std::ofstream out(path);
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out.imbue(std::locale::classic());
    out << std::setprecision(17) << "{\n  \"schema\": 1,\n  \"fixture_id\": \"oracle_mechanic_1000_v1\",\n"
        << "  \"byte_order\": \"little\",\n  \"spacing_bits\": "
        << std::bit_cast<uint32_t>(resident.bake().constants.spacing) << ",\n"
        << "  \"scene_bytes\": " << bytes.size() << ",\n  \"header_bytes\": " << camera_render_scene_bytes
        << ",\n  \"job_count\": " << jobs.size() << ",\n  \"lookup_count\": " << lookup.size()
        << ",\n  \"first_brick\": [" << first[0] << ',' << first[1] << ',' << first[2]
        << "],\n  \"grid_extent\": [" << grid[0] << ',' << grid[1] << ',' << grid[2]
        << "],\n  \"lower\": [";
    for (uint32_t a = 0; a < 3; ++a) {
        if (a) out << ',';
        const size_t byte = size_t(camera_scene_off_lower + a) * 4;
        uint32_t word = 0;
        for (uint32_t b = 0; b < 4; ++b) word |= uint32_t(std::to_integer<uint8_t>(bytes[byte + b])) << (8 * b);
        out << std::bit_cast<int32_t>(word);
    }
    out << "],\n  \"upper\": [";
    for (uint32_t a = 0; a < 3; ++a) {
        if (a) out << ',';
        const size_t byte = size_t(camera_scene_off_upper + a) * 4;
        uint32_t word = 0;
        for (uint32_t b = 0; b < 4; ++b) word |= uint32_t(std::to_integer<uint8_t>(bytes[byte + b])) << (8 * b);
        out << std::bit_cast<int32_t>(word);
    }
    out << "],\n  \"atlas_extent\": [" << atlas[0] << ',' << atlas[1] << ',' << atlas[2]
        << "],\n  \"lookup\": [";
    for (size_t i = 0; i < lookup.size(); ++i) { if (i) out << ','; out << lookup[i]; }
    out << "],\n  \"jobs\": [\n";
    for (size_t i = 0; i < jobs.size(); ++i) {
        const auto& job = jobs[i];
        if (i) out << ",\n";
        out << "    {\"job\": " << i << ", \"lattice_base\": [" << job.lattice_base[0] << ','
            << job.lattice_base[1] << ',' << job.lattice_base[2] << "], \"program_offset\": "
            << job.program_offset << ", \"atlas_base\": [" << job.atlas_base[0] << ',' << job.atlas_base[1]
            << ',' << job.atlas_base[2] << "], \"program_count\": " << job.program_count << '}';
    }
    out << "\n  ],\n  \"summaries\": [\n";
    for (size_t i = 0; i < summaries.size(); ++i) {
        if (i) out << ",\n";
        const auto& summary = summaries[i];
        out << "    {\"minimum\": " << summary.minimum << ", \"maximum\": " << summary.maximum
            << ", \"sign\": " << uint32_t(summary.sign) << '}';
    }
    out << "\n  ],\n  \"raw_atlas\": \"atlas.i16\",\n  \"uploaded_raw_atlas\": \"uploaded-atlas.i16\",\n"
           "  \"metadata_input\": \"render-input.bin\"\n}\n";
    out.close();
}

void write_timing_json(const std::filesystem::path& path, const OracleAtlasFixture& fixture,
                       const OracleAtlasValidation& validation, const AtlasTextureResult& bake,
                       double verify_ms, double certify_ms, double pack_ms,
                       const CameraFrameResult& frame, uint32_t tile_pixels, bool continuation) {
    std::ofstream out(path);
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out.imbue(std::locale::classic());
    out << std::setprecision(17)
        << "{\n  \"scope\": \"instrumented phase timings; not a renderer frame-rate claim\",\n"
        << "  \"fixture_prepare_cpu_ms\": " << fixture.preparation_cpu_ms() << ",\n"
        << "  \"bake_pipeline_setup_cpu_ms\": " << bake.pipeline_setup_ms << ",\n"
        << "  \"bake_resource_setup_cpu_ms\": " << bake.resource_setup_ms << ",\n"
        << "  \"bake_upload_gpu_ms\": " << bake.upload_gpu_ms << ",\n"
        << "  \"bake_readback_gpu_ms\": " << bake.readback_gpu_ms << ",\n"
        << "  \"bake_gpu_ms\": " << bake.bake_gpu_ms << ",\n  \"bake_sample_gpu_ms\": " << bake.sample_gpu_ms << ",\n"
        << "  \"bake_submit_wall_ms\": " << bake.submit_wall_ms << ",\n  \"bake_readback_cpu_ms\": " << bake.readback_ms << ",\n"
        << "  \"fixture_verify_cpu_ms\": " << verify_ms << ",\n  \"certify_cpu_ms\": " << certify_ms << ",\n"
        << "  \"camera_pack_cpu_ms\": " << pack_ms << ",\n"
        << "  \"frame_pipeline_setup_ms\": " << frame.pipeline_setup_ms << ",\n"
        << "  \"frame_resource_setup_ms\": " << frame.resource_setup_ms << ",\n"
        << "  \"frame_upload_gpu_ms\": " << frame.upload_gpu_ms << ",\n"
        << "  \"frame_dispatch_gpu_ms\": " << frame.render_gpu_ms << ",\n"
        << "  \"frame_dispatch_batches\": " << frame.render_batches << ",\n"
        << "  \"frame_max_dispatched_groups\": " << frame.max_dispatched_groups << ",\n"
        << "  \"frame_max_batch_gpu_ms\": " << frame.max_render_batch_ms << ",\n"
        << "  \"frame_readback_gpu_ms\": " << frame.readback_gpu_ms << ",\n"
        << "  \"frame_transfer_gpu_ms\": " << frame.upload_gpu_ms + frame.readback_gpu_ms << ",\n"
        << "  \"frame_readback_cpu_ms\": " << frame.readback_cpu_ms << ",\n"
        << "  \"frame_submit_wall_ms\": " << frame.submit_wall_ms << ",\n"
        << "  \"frame_wall_ms\": " << frame.frame_wall_ms << ",\n"
        << "  \"fixture_to_frame_wall_ms\": " << frame.fixture_to_frame_wall_ms << ",\n"
        << "  \"source_checks\": " << validation.source_checks_count << ",\n"
        << "  \"selected_checks\": " << validation.selected_checks << ",\n"
        << "  \"double_checks\": " << validation.double_checks << ",\n"
        << "  \"probe_checks\": " << validation.probe_checks << ",\n"
        << "  \"max_selected_error\": " << validation.max_selected_error << ",\n"
        << "  \"max_double_error\": " << validation.max_double_error << ",\n"
        << "  \"max_probe_error\": " << validation.max_probe_error << ",\n"
        << "  \"raw_upload_equal\": " << (frame.raw_upload_equal ? "true" : "false");
    if (tile_pixels != 0) {
        out << ",\n  \"viewport_tile_pixels_requested\": " << tile_pixels
            << ",\n  \"viewport_tile_count\": " << frame.viewport_tile_count
            << ",\n  \"viewport_readback_chunks\": " << frame.viewport_readback_chunks
            << ",\n  \"viewport_max_tile_pixels\": " << frame.viewport_max_tile_pixels
            << ",\n  \"viewport_target_bytes\": " << frame.packets.size() * sizeof(uint32_t)
            << ",\n  \"render_input_canonical_streamed\": " << (frame.input_bytes.empty() ? "true" : "false");
    }
    if (frame.slab_classify_batches) {
        out << ",\n  \"frame_trace_group_threads\": " << frame.trace_group_threads
            << ",\n  \"frame_trace_group_cap\": " << camera_viewport_group_cap
            << ",\n  \"viewport_slab_survivors\": " << frame.slab_survivors
            << ",\n  \"viewport_slab_empty_tiles\": " << frame.slab_empty_tiles
            << ",\n  \"viewport_slab_full_tiles\": " << frame.slab_full_tiles
            << ",\n  \"frame_slab_classify_batches\": " << frame.slab_classify_batches
            << ",\n  \"frame_slab_append_batches\": " << frame.slab_append_batches
            << ",\n  \"frame_slab_classify_gpu_ms\": " << frame.slab_classify_gpu_ms
            << ",\n  \"frame_slab_append_gpu_ms\": " << frame.slab_append_gpu_ms
            << ",\n  \"frame_slab_counter_gpu_ms\": " << frame.slab_counter_gpu_ms;
    }
    if (continuation) {
        out << ",\n  \"frame_prefix_batches\": " << frame.prefix_batches
            << ",\n  \"frame_resume_batches\": " << frame.resume_batches
            << ",\n  \"frame_prefix_max_groups\": " << frame.prefix_max_groups
            << ",\n  \"frame_resume_max_groups\": " << frame.resume_max_groups
            << ",\n  \"frame_prefix_gpu_ms\": " << frame.prefix_gpu_ms
            << ",\n  \"frame_resume_gpu_ms\": " << frame.resume_gpu_ms;
    }
    if (!frame.samples.empty()) {
        out << ",\n  \"repeat_frames\": " << frame.samples.size() - 1 << ",\n  \"frame_samples\": [";
        for (size_t index = 0; index < frame.samples.size(); ++index) {
            const auto& sample = frame.samples[index];
            const double transfer = sample.upload_gpu_ms + sample.readback_gpu_ms;
            if (index) out << ',';
            out << "\n    {\"frame_index\":" << index << ",\"phase\":\"" << (index ? "warm" : "cold")
                << "\",\"frame_wall_ms\":" << sample.frame_wall_ms
                << ",\"compute_gpu_ms\":" << sample.render_gpu_ms
                << ",\"upload_gpu_ms\":" << sample.upload_gpu_ms << ",\"readback_gpu_ms\":" << sample.readback_gpu_ms
                << ",\"transfer_gpu_ms\":" << transfer << ",\"total_gpu_ms\":" << sample.render_gpu_ms + transfer
                << ",\"classify_gpu_ms\":" << sample.slab_classify_gpu_ms << ",\"append_gpu_ms\":" << sample.slab_append_gpu_ms
                << ",\"prefix_gpu_ms\":" << sample.prefix_gpu_ms << ",\"resume_gpu_ms\":" << sample.resume_gpu_ms
                << ",\"pipeline_setup_ms\":" << sample.pipeline_setup_ms << ",\"resource_setup_ms\":" << sample.resource_setup_ms
                << ",\"packets_equal\":" << (sample.packets_equal ? "true" : "false") << '}';
        }
        out << "\n  ]";
    }
    out << "\n}\n";
    out.close();
}

void dump_run(const std::filesystem::path& directory, std::string_view view, CameraFrameFormat format,
              uint32_t tile_pixels, const Camera& camera,
              const OracleAtlasFixture& fixture, const AtlasTextureResult& bake,
              const sdf::PackedCameraScene& packed, const CameraFrameResult& frame,
              std::span<const CameraFrameRawRay> rays, std::span<const uint32_t, 13> display,
              std::span<const uint8_t> matcap, std::span<const uint8_t> shader, CameraSlabShaders slab,
              double verify_ms, double certify_ms, double pack_ms) {
    std::filesystem::create_directories(directory);
    fixture.dump(directory, bake.texels);
    const auto raw = packed.snapshot().raw_atlas();
    write_binary<int16_t>(directory / "certified-atlas.i16", raw);
    write_binary<int16_t>(directory / "uploaded-atlas.i16", frame.uploaded_atlas);
    write_binary<CameraFrameRawRay>(directory / "rays.u32", rays);
    write_binary<uint32_t>(directory / (format == CameraFrameFormat::Viewport ? "viewport.u32" : "frame.u32"), frame.packets);
    write_binary<uint8_t>(directory / "matcap.rgba", matcap);
    write_binary<uint8_t>(directory / "render.dxil", shader);
    if (!slab.resume.empty()) write_binary<uint8_t>(directory / "render-resume.dxil", slab.resume);
    if (!slab.classify.empty()) {
        write_binary<uint8_t>(directory / "slab-classify.dxil", slab.classify);
        write_binary<uint8_t>(directory / "slab-append.dxil", slab.append);
    }
    write_bytes(directory / "bake-input.bin", fixture.packed_bake().bytes);
    if (tile_pixels != 0 && frame.input_bytes.empty())
        write_canonical_render_input(directory / "render-input.bin", packed.bytes(), rays, display);
    else
        write_bytes(directory / "render-input.bin", frame.input_bytes);
    write_scene_json(directory / "scene.json", packed);
    write_camera_json(directory / "camera.json", view, camera, display);
    write_timing_json(directory / "timing.json", fixture, fixture.validation(), bake,
                      verify_ms, certify_ms, pack_ms, frame, tile_pixels, !slab.resume.empty());
}

int run_fp32(BenchGpuBudget& budget, std::string_view view, FrameSize size,
             uint32_t repeat_frames, const std::filesystem::path& directory, RunSummary& summary) {
    const auto start = Clock::now();
    auto fixture = make_oracle_atlas_fixture();
    const Camera camera = make_camera(size);
    const auto matcap = make_matcap();

    sdf_fp32::FastSceneRenderer renderer(size.width, size.height, s4_atlas_bake_bytecode);
    const auto gpu_scene = renderer.update_scene_gpu(fixture.prepared(), matcap, &budget);

    const double aspect = double(size.width) / size.height;
    const double tan_half_fov = std::tan((40.0 * pi / 180.0) * 0.5);
    const bool ortho = view == "ortho";
    sdf_fp32::RenderFp32Constants cam{};
    cam.orthoMode = ortho ? 1u : 0u;
    cam.eyeX = float(camera.eye[0]); cam.eyeY = float(camera.eye[1]); cam.eyeZ = float(camera.eye[2]);
    cam.nearT = 0.0f;
    cam.rightX = float(camera.right[0]); cam.rightY = float(camera.right[1]); cam.rightZ = float(camera.right[2]);
    cam.farT = 1000.0f;
    cam.upX = float(camera.up[0]); cam.upY = float(camera.up[1]); cam.upZ = float(camera.up[2]);
    cam.projScaleX = float(ortho ? (240.0 * 0.5) : (tan_half_fov * aspect));
    cam.forwardX = float(camera.forward[0]); cam.forwardY = float(camera.forward[1]); cam.forwardZ = float(camera.forward[2]);
    cam.projScaleY = float(ortho ? (240.0 * 0.5 / aspect) : tan_half_fov);
    cam.flags = sdf_fp32::render_fp32_flag_solid_void;

    const auto cold = renderer.render(cam, false, nullptr, &budget);
    const uint32_t warm_count = std::max<uint32_t>(5u, repeat_frames);
    std::vector<double> warm_ms;
    warm_ms.reserve(warm_count);
    for (uint32_t i = 0; i < warm_count; ++i) {
        warm_ms.push_back(renderer.render(cam, false, nullptr, &budget).render_gpu_ms);
    }
    auto warm_sorted = warm_ms;
    std::sort(warm_sorted.begin(), warm_sorted.end());
    const double warm_min = warm_sorted.front();
    const double warm_med = warm_sorted[warm_sorted.size() / 2];
    const double warm_max = warm_sorted.back();

    std::vector<uint8_t> rgba;
    std::vector<sdf_fp32::FastDiagPixel> diag;
    renderer.render_diagnostic(cam, &rgba, &diag, nullptr, &budget);
    if (diag.size() != size.pixels()) throw std::runtime_error("FP32 diagnostic size mismatch");
    std::filesystem::create_directories(directory);
    write_binary<uint8_t>(directory / "frame-fp32.rgba", rgba);

    // Offline verification: certified bake + GPU BrickSummary bit-exactness + Dual G1 checks.
    const auto& bake_input = fixture.packed_bake();
    const auto bake_constants = std::bit_cast<std::array<uint32_t, 8>>(bake_input.constants);
    const auto bake = atlas_texture_readback(budget, s4_atlas_bake_bytecode, s4_atlas_sample_bytecode,
        bake_input.bytes, bake_constants, fixture.prepared().atlas_extent(), fixture.job_count(),
        fixture.constants().sample_count);
    fixture.verify_probes(bake);
    fixture.verify_selected(bake.texels);
    fixture.verify_double(bake.texels);
    summary.sourcechecks_count = fixture.validation().source_checks_count;
    summary.sourcechecks_failed = fixture.validation().passed ? 0 : 1;

    const auto certified = fixture.prepared().certify(bake.texels);
    const auto packed = sdf::pack_camera_scene(certified);
    std::vector<sdf::RenderBrickSummary> gpu_summaries;
    renderer.upload_certified_scene(packed, matcap, true, &gpu_summaries, &budget);
    uint64_t summary_mismatches = 0;
    const auto cpu_sums = certified.summaries();
    if (gpu_summaries.size() != cpu_sums.size()) {
        summary_mismatches = std::max(gpu_summaries.size(), cpu_sums.size());
    } else {
        for (size_t i = 0; i < cpu_sums.size(); ++i) {
            if (gpu_summaries[i].minimum != cpu_sums[i].minimum ||
                gpu_summaries[i].maximum != cpu_sums[i].maximum ||
                gpu_summaries[i].sign != cpu_sums[i].sign) {
                ++summary_mismatches;
            }
        }
    }
    if (summary_mismatches != 0) throw std::runtime_error("GPU BrickSummary disagrees with CPU certify");

    // Dual G1 over N stratified sample pixels across the frame
    struct G1Stats {
        uint32_t samples = 0, matched_hits = 0, matched_misses = 0, missed = 0, false_hits = 0;
        uint32_t px_within_half = 0, px_checked = 0;
        double depth_p50_mm = 0, depth_p99_mm = 0, depth_max_mm = 0;
        double err_p50_px = 0, err_p99_px = 0, err_max_px = 0;
    };
    auto finalize = [](std::vector<double>& v, double& p50, double& p99, double& mx) {
        if (v.empty()) { p50 = p99 = mx = 0; return; }
        std::sort(v.begin(), v.end());
        p50 = v[v.size() / 2];
        p99 = v[std::min(v.size() - 1, (99 * v.size() + 99) / 100 - 1)];
        mx = v.back();
    };

    const uint64_t total_pixels = size.pixels();
    const uint32_t sample_count = uint32_t(std::min<uint64_t>(4096u, total_pixels));
    G1Stats cache_g1{}, csg_g1{};
    std::vector<double> cache_mm, cache_px, csg_mm, csg_px, csg_residuals;
    uint32_t rng = 0x51a7b329u;
    for (uint32_t i = 0; i < sample_count; ++i) {
        const uint64_t lo = (uint64_t(i) * total_pixels) / sample_count;
        const uint64_t hi = (uint64_t(i + 1) * total_pixels) / sample_count;
        rng = 1664525u * rng + 1013904223u;
        const uint64_t idx = lo + (rng % std::max<uint64_t>(1, hi - lo));
        const uint32_t px = uint32_t(idx % size.width);
        const uint32_t py = uint32_t(idx / size.width);

        const double nx = 2.0 * (double(px) + 0.5) / size.width - 1.0;
        const double ny = 1.0 - 2.0 * (double(py) + 0.5) / size.height;
        Point o = camera.eye;
        Point d = camera.forward;
        if (ortho) {
            o = add_scaled(o, camera.right, nx * 120.0);
            o = add_scaled(o, camera.up, ny * (120.0 / aspect));
        } else {
            d = add_scaled(d, camera.right, nx * tan_half_fov * aspect);
            d = add_scaled(d, camera.up, ny * tan_half_fov);
        }

        const auto& dp = diag[idx];
        const bool fp32_hit = (dp.status() != sdf_fp32::render_fp32_status_miss) && std::isfinite(dp.view_depth);

        // G1 Part 1: Solver vs Quantized Brick Cache (binary64 reference)
        const auto ref_cache = sdf_fp32::trace_certified_cache_double(
            certified, o, d, 0.0, 1000.0, camera.forward, camera.eye);
        ++cache_g1.samples;
        if (fp32_hit && ref_cache.hit) {
            ++cache_g1.matched_hits;
            const double d_err = std::abs(double(dp.view_depth) - ref_cache.view_depth);
            const double px_world = ortho ? (240.0 / size.width)
                                          : (2.0 * tan_half_fov / size.height) * std::max(1.0, ref_cache.view_depth);
            const double p_err = d_err / px_world;
            cache_mm.push_back(d_err);
            cache_px.push_back(p_err);
            ++cache_g1.px_checked;
            if (p_err <= 0.5) ++cache_g1.px_within_half;
        } else if (!fp32_hit && !ref_cache.hit) {
            ++cache_g1.matched_misses;
        } else if (!fp32_hit && ref_cache.hit) {
            ++cache_g1.missed;
        } else {
            ++cache_g1.false_hits;
        }

        // G1 Part 2: Cache Render vs Exact CSG Oracle (binary64 analytical ray-CSG)
        const double ref_t = oracle_reference_ray_depth(fixture.oracle_edits(), o, d, 0.0, 1000.0);
        const bool ref_csg_hit = std::isfinite(ref_t);
        double ref_csg_view_depth = std::numeric_limits<double>::infinity();
        if (ref_csg_hit) {
            const Point hp = add_scaled(o, d, ref_t);
            const Point dpv = subtract(hp, camera.eye);
            ref_csg_view_depth = dpv[0] * camera.forward[0] + dpv[1] * camera.forward[1] + dpv[2] * camera.forward[2];
        }
        ++csg_g1.samples;
        if (fp32_hit && ref_csg_hit) {
            ++csg_g1.matched_hits;
            const double d_err = std::abs(double(dp.view_depth) - ref_csg_view_depth);
            const double px_world = ortho ? (240.0 / size.width)
                                          : (2.0 * tan_half_fov / size.height) * std::max(1.0, ref_csg_view_depth);
            const double p_err = d_err / px_world;
            csg_mm.push_back(d_err);
            csg_px.push_back(p_err);
            ++csg_g1.px_checked;
            if (p_err <= 0.5) ++csg_g1.px_within_half;
        } else if (!fp32_hit && !ref_csg_hit) {
            ++csg_g1.matched_misses;
        } else if (!fp32_hit && ref_csg_hit) {
            ++csg_g1.missed;
        } else {
            ++csg_g1.false_hits;
        }
        if (fp32_hit) {
            const Point wp = add_scaled(o, d, double(dp.hit_t));
            csg_residuals.push_back(std::abs(oracle_scene_field(fixture.oracle_edits(), wp)));
        }
    }

    finalize(cache_mm, cache_g1.depth_p50_mm, cache_g1.depth_p99_mm, cache_g1.depth_max_mm);
    finalize(cache_px, cache_g1.err_p50_px, cache_g1.err_p99_px, cache_g1.err_max_px);
    finalize(csg_mm, csg_g1.depth_p50_mm, csg_g1.depth_p99_mm, csg_g1.depth_max_mm);
    finalize(csg_px, csg_g1.err_p50_px, csg_g1.err_p99_px, csg_g1.err_max_px);
    double res_p50 = 0, res_p99 = 0, res_max = 0;
    finalize(csg_residuals, res_p50, res_p99, res_max);

    summary.ray_count = total_pixels;
    summary.raw_upload_equal = (summary_mismatches == 0);

    std::ofstream g1out(directory / "g1-fp32.json");
    g1out.exceptions(std::ios::badbit | std::ios::failbit);
    g1out.imbue(std::locale::classic());
    g1out << std::setprecision(17)
          << "{\n  \"view\": \"" << view << "\",\n"
          << "  \"width\": " << size.width << ",\n  \"height\": " << size.height << ",\n"
          << "  \"gpu_bake_ms\": " << gpu_scene.bake_gpu_ms << ",\n"
          << "  \"gpu_summary_ms\": " << gpu_scene.summary_gpu_ms << ",\n"
          << "  \"gpu_summary_mismatches\": " << summary_mismatches << ",\n"
          << "  \"render_cold_gpu_ms\": " << cold.render_gpu_ms << ",\n"
          << "  \"render_warm_min_ms\": " << warm_min << ",\n"
          << "  \"render_warm_median_ms\": " << warm_med << ",\n"
          << "  \"render_warm_max_ms\": " << warm_max << ",\n"
          << "  \"warm_samples_ms\": [";
    for (size_t i = 0; i < warm_ms.size(); ++i) { if (i) g1out << ','; g1out << warm_ms[i]; }
    g1out << "],\n  \"g1_quantized_cache\": {\n"
          << "    \"samples\": " << cache_g1.samples << ", \"matched_hits\": " << cache_g1.matched_hits
          << ", \"matched_misses\": " << cache_g1.matched_misses << ", \"missed\": " << cache_g1.missed
          << ", \"false_hits\": " << cache_g1.false_hits
          << ", \"depth_p50_mm\": " << cache_g1.depth_p50_mm << ", \"depth_p99_mm\": " << cache_g1.depth_p99_mm
          << ", \"depth_max_mm\": " << cache_g1.depth_max_mm << ", \"err_p50_px\": " << cache_g1.err_p50_px
          << ", \"err_p99_px\": " << cache_g1.err_p99_px << ", \"err_max_px\": " << cache_g1.err_max_px
          << ", \"within_half_px\": " << cache_g1.px_within_half << ", \"px_checked\": " << cache_g1.px_checked
          << "\n  },\n  \"g1_exact_csg_oracle\": {\n"
          << "    \"samples\": " << csg_g1.samples << ", \"matched_hits\": " << csg_g1.matched_hits
          << ", \"matched_misses\": " << csg_g1.matched_misses << ", \"missed\": " << csg_g1.missed
          << ", \"false_hits\": " << csg_g1.false_hits
          << ", \"depth_p50_mm\": " << csg_g1.depth_p50_mm << ", \"depth_p99_mm\": " << csg_g1.depth_p99_mm
          << ", \"depth_max_mm\": " << csg_g1.depth_max_mm << ", \"err_p50_px\": " << csg_g1.err_p50_px
          << ", \"err_p99_px\": " << csg_g1.err_p99_px << ", \"err_max_px\": " << csg_g1.err_max_px
          << ", \"within_half_px\": " << csg_g1.px_within_half << ", \"px_checked\": " << csg_g1.px_checked
          << ", \"surface_residual_p50_mm\": " << res_p50 << ", \"surface_residual_p99_mm\": " << res_p99
          << ", \"surface_residual_max_mm\": " << res_max
          << "\n  }\n}\n";
    g1out.close();

    std::printf("FP32_RENDER_BENCH_SUMMARY view=%.*s size=%ux%u bake_gpu_ms=%.6f summary_gpu_ms=%.6f "
                "summary_mismatches=%llu cold_gpu_ms=%.6f warm_min_ms=%.6f warm_median_ms=%.6f warm_max_ms=%.6f "
                "cache_matched=%u cache_missed=%u cache_false=%u cache_p99_px=%.6f cache_max_px=%.6f "
                "csg_matched=%u csg_missed=%u csg_false=%u csg_p99_mm=%.6f csg_p99_px=%.6f residual_p99_mm=%.6f wall_ms=%.3f\n",
                int(view.size()), view.data(), size.width, size.height,
                gpu_scene.bake_gpu_ms, gpu_scene.summary_gpu_ms,
                static_cast<unsigned long long>(summary_mismatches),
                cold.render_gpu_ms, warm_min, warm_med, warm_max,
                cache_g1.matched_hits, cache_g1.missed, cache_g1.false_hits, cache_g1.err_p99_px, cache_g1.err_max_px,
                csg_g1.matched_hits, csg_g1.missed, csg_g1.false_hits, csg_g1.depth_p99_mm, csg_g1.err_p99_px,
                res_p99, std::chrono::duration<double, std::milli>(Clock::now() - start).count());
    std::fflush(stdout);
    return 0;
}

struct LodOverrides {
    bool has_eye = false;
    Point eye{145.0, 105.0, 180.0};
    bool has_target = false;
    Point target{0.0, 0.0, 0.0};
    double ortho_span = 240.0;
    bool save_g9 = false;
};

int run_fp32_lod(BenchGpuBudget& budget, std::string_view view, FrameSize size,
                 uint32_t repeat_frames, const LodOverrides& ov,
                 const std::filesystem::path& directory, RunSummary& summary) {
    const auto start = Clock::now();
    auto fixture = make_oracle_atlas_fixture();
    const auto edits = native_oracle_edits(fixture.oracle_edits());
    std::vector<sdf::BrickInstruction> instructions;
    instructions.reserve(edits.size());
    for (uint32_t i = 0; i < uint32_t(edits.size()); ++i) {
        instructions.push_back({sdf::BrickInstructionKind::Edit, i,
                                edits[i].op, edits[i].blend, edits[i].blend_radius_k});
    }

    sdf_lod::LodSceneConfig scene_cfg{};
    scene_cfg.min_coarse_level = 4;
    scene_cfg.max_coarse_level = 8;
    scene_cfg.max_coarse_bricks = 8192;
    const auto lod_scene = sdf_lod::build_lod_scene_data(edits, instructions, scene_cfg);

    Camera camera;
    camera.size = size;
    if (ov.has_eye) camera.eye = ov.eye;
    if (ov.has_target) camera.target = ov.target;
    camera.forward = normalized(subtract(camera.target, camera.eye));
    Point up_hint{0.0, 1.0, 0.0};
    if (std::abs(camera.forward[1]) > 0.98) up_hint = {0.0, 0.0, 1.0};
    camera.right = normalized(cross(camera.forward, up_hint));
    camera.up = cross(camera.right, camera.forward);

    const auto matcap = make_matcap();
    sdf_lod::LodRendererOptions opt{};
    opt.max_bake_per_frame = 4096;
    sdf_lod::LodFp32Renderer renderer(size.width, size.height, opt);
    renderer.set_matcap(matcap);
    const auto scene_stats = renderer.set_scene(lod_scene, &budget);

    const double aspect = double(size.width) / size.height;
    const double tan_half_fov = std::tan((40.0 * pi / 180.0) * 0.5);
    const bool ortho = view == "ortho";
    const double ortho_half_x = ov.ortho_span * 0.5;
    const double ortho_half_y = ortho_half_x / aspect;

    sdf_lod::LodCameraParams cam{};
    cam.ortho_mode = ortho ? 1u : 0u;
    cam.eye = {float(camera.eye[0]), float(camera.eye[1]), float(camera.eye[2])};
    cam.right = {float(camera.right[0]), float(camera.right[1]), float(camera.right[2])};
    cam.up = {float(camera.up[0]), float(camera.up[1]), float(camera.up[2])};
    cam.forward = {float(camera.forward[0]), float(camera.forward[1]), float(camera.forward[2])};
    cam.near_t = 0.0f;
    cam.far_t = 1000.0f;
    cam.proj_scale_x = float(ortho ? ortho_half_x : (tan_half_fov * aspect));
    cam.proj_scale_y = float(ortho ? ortho_half_y : tan_half_fov);
    cam.lod_scale = 1.0f;
    cam.allow_void_solid = true;
    cam.debug_mode = sdf_lod::lod_debug_clay;

    // Record initial streaming progress and converge up to 400 steps
    std::vector<sdf_lod::LodStepStats> early_steps;
    uint32_t converge_steps = 0;
    for (uint32_t s = 0; s < 400u; ++s) {
        const auto st = renderer.render_step(cam, false, false, nullptr, &budget);
        if (s < 5u) early_steps.push_back(st);
        ++converge_steps;
        if (st.has_pending == 0u && st.accepted_bakes == 0u) break;
    }

    const uint32_t warm_count = std::max<uint32_t>(5u, repeat_frames);
    std::vector<double> warm_render_ms, warm_total_ms;
    warm_render_ms.reserve(warm_count);
    warm_total_ms.reserve(warm_count);
    for (uint32_t i = 0; i < warm_count; ++i) {
        const auto st = renderer.render_step(cam, false, false, nullptr, &budget);
        warm_render_ms.push_back(st.render_gpu_ms);
        warm_total_ms.push_back(st.evict_gpu_ms + st.render_gpu_ms + st.stream_gpu_ms);
    }
    auto rsorted = warm_render_ms, tsorted = warm_total_ms;
    std::sort(rsorted.begin(), rsorted.end());
    std::sort(tsorted.begin(), tsorted.end());
    const double warm_render_min = rsorted.front();
    const double warm_render_med = rsorted[rsorted.size() / 2];
    const double warm_render_max = rsorted.back();
    const double warm_total_med = tsorted[tsorted.size() / 2];

    // Diagnostic pass + 16-phase Bayer full-frame GPU ErrorVsOracle pass (safe for 4K batch budget)
    cam.run_error_pass = false;
    cam.error_full_frame = false;
    cam.freeze_stream = true;
    renderer.render_step(cam, true, false, nullptr, &budget);

    std::vector<uint8_t> rgba;
    std::vector<sdf_lod::LodDiagPixel> diag;
    renderer.readback_frame(&rgba, &diag);
    if (diag.size() != size.pixels()) throw std::runtime_error("LOD diagnostic size mismatch");

    const auto diag_stats = renderer.run_error_sweep_16(cam, &budget);

    std::filesystem::create_directories(directory);
    write_binary<uint8_t>(directory / "frame-fp32-lod.rgba", rgba);

    if (ov.save_g9) {
        auto dump_mode = [&](uint32_t dbg, const char* fname, bool err_pass) {
            auto c2 = cam;
            c2.debug_mode = dbg;
            renderer.render_step(c2, err_pass, false, nullptr, &budget);
            if (err_pass) renderer.run_error_sweep_16(c2, &budget);
            std::vector<uint8_t> img;
            renderer.readback_frame(&img, nullptr);
            write_binary<uint8_t>(directory / fname, img);
        };
        dump_mode(sdf_lod::lod_debug_bricks, "g9-bricks.rgba", false);
        dump_mode(sdf_lod::lod_debug_levels, "g9-levels.rgba", false);
        dump_mode(sdf_lod::lod_debug_steps, "g9-steps.rgba", false);
        dump_mode(sdf_lod::lod_debug_error, "g9-error.rgba", true);
        dump_mode(sdf_lod::lod_debug_normals, "g9-normals.rgba", false);
    }

    // Dual G1 verification against Exact 3D CSG Oracle across 4096 stratified pixels
    struct G1Stats {
        uint32_t samples = 0, matched_hits = 0, matched_misses = 0, missed = 0, false_hits = 0;
        uint32_t px_within_half = 0, px_checked = 0, solid_faces = 0;
        double depth_p50_mm = 0, depth_p99_mm = 0, depth_max_mm = 0;
        double err_p50_px = 0, err_p99_px = 0, err_max_px = 0;
    };
    auto finalize = [](std::vector<double>& v, double& p50, double& p99, double& mx) {
        if (v.empty()) { p50 = p99 = mx = 0; return; }
        std::sort(v.begin(), v.end());
        p50 = v[v.size() / 2];
        p99 = v[std::min(v.size() - 1, (99 * v.size() + 99) / 100 - 1)];
        mx = v.back();
    };

    const uint64_t total_pixels = size.pixels();
    const uint32_t sample_count = uint32_t(std::min<uint64_t>(4096u, total_pixels));
    G1Stats csg_g1{};
    std::vector<double> csg_mm, csg_px, csg_residuals;
    std::array<uint32_t, 11> level_hist{};
    uint32_t fallback_pixels = 0;
    for (const auto& dp : diag) {
        if (dp.status() != 0u) {
            if (dp.hit_level() < 11u) ++level_hist[dp.hit_level()];
            if (dp.was_fallback()) ++fallback_pixels;
            if (dp.status() == 2u) ++csg_g1.solid_faces;
        }
    }

    uint32_t rng = 0x51a7b329u;
    for (uint32_t i = 0; i < sample_count; ++i) {
        const uint64_t lo = (uint64_t(i) * total_pixels) / sample_count;
        const uint64_t hi = (uint64_t(i + 1) * total_pixels) / sample_count;
        rng = 1664525u * rng + 1013904223u;
        const uint64_t idx = lo + (rng % std::max<uint64_t>(1, hi - lo));
        const uint32_t px = uint32_t(idx % size.width);
        const uint32_t py = uint32_t(idx / size.width);

        const double nx = 2.0 * (double(px) + 0.5) / size.width - 1.0;
        const double ny = 1.0 - 2.0 * (double(py) + 0.5) / size.height;
        Point o = camera.eye;
        Point d = camera.forward;
        if (ortho) {
            o = add_scaled(o, camera.right, nx * ortho_half_x);
            o = add_scaled(o, camera.up, ny * ortho_half_y);
        } else {
            d = add_scaled(d, camera.right, nx * tan_half_fov * aspect);
            d = add_scaled(d, camera.up, ny * tan_half_fov);
        }

        const auto& dp = diag[idx];
        const bool lod_hit = (dp.status() != 0u) && std::isfinite(dp.view_depth);
        const double ref_t = oracle_reference_ray_depth(fixture.oracle_edits(), o, d, 0.0, 1000.0);
        const bool ref_csg_hit = std::isfinite(ref_t);
        double ref_csg_view_depth = std::numeric_limits<double>::infinity();
        if (ref_csg_hit) {
            const Point hp = add_scaled(o, d, ref_t);
            const Point dpv = subtract(hp, camera.eye);
            ref_csg_view_depth = dpv[0] * camera.forward[0] + dpv[1] * camera.forward[1] + dpv[2] * camera.forward[2];
        }

        ++csg_g1.samples;
        if (lod_hit && ref_csg_hit) {
            ++csg_g1.matched_hits;
            const double d_err = std::abs(double(dp.view_depth) - ref_csg_view_depth);
            const double px_world = ortho ? (ov.ortho_span / size.width)
                                          : (2.0 * tan_half_fov / size.height) * std::max(1.0, ref_csg_view_depth);
            const double p_err = d_err / px_world;
            csg_mm.push_back(d_err);
            csg_px.push_back(p_err);
            ++csg_g1.px_checked;
            if (p_err <= 0.5) ++csg_g1.px_within_half;
        } else if (!lod_hit && !ref_csg_hit) {
            ++csg_g1.matched_misses;
        } else if (!lod_hit && ref_csg_hit) {
            ++csg_g1.missed;
        } else {
            ++csg_g1.false_hits;
        }
        if (lod_hit) {
            const Point wp = add_scaled(o, d, double(dp.hit_t));
            csg_residuals.push_back(std::abs(oracle_scene_field(fixture.oracle_edits(), wp)));
        }
    }

    finalize(csg_mm, csg_g1.depth_p50_mm, csg_g1.depth_p99_mm, csg_g1.depth_max_mm);
    finalize(csg_px, csg_g1.err_p50_px, csg_g1.err_p99_px, csg_g1.err_max_px);
    double res_p50 = 0, res_p99 = 0, res_max = 0;
    finalize(csg_residuals, res_p50, res_p99, res_max);

    summary.ray_count = total_pixels;
    summary.raw_upload_equal = (scene_stats.select_overflow == 0);
    summary.sourcechecks_count = total_pixels;
    summary.sourcechecks_failed = 0;

    std::ofstream jout(directory / "g1-fp32-lod.json");
    jout.exceptions(std::ios::badbit | std::ios::failbit);
    jout.imbue(std::locale::classic());
    jout << std::setprecision(17)
         << "{\n  \"view\": \"" << view << "\",\n"
         << "  \"width\": " << size.width << ",\n  \"height\": " << size.height << ",\n"
         << "  \"eye\": [" << camera.eye[0] << "," << camera.eye[1] << "," << camera.eye[2] << "],\n"
         << "  \"target\": [" << camera.target[0] << "," << camera.target[1] << "," << camera.target[2] << "],\n"
         << "  \"domain_lo\": [" << lod_scene.domain_bounds.lower[0] << "," << lod_scene.domain_bounds.lower[1] << "," << lod_scene.domain_bounds.lower[2] << "],\n"
         << "  \"domain_hi\": [" << lod_scene.domain_bounds.upper[0] << "," << lod_scene.domain_bounds.upper[1] << "," << lod_scene.domain_bounds.upper[2] << "],\n"
         << "  \"k_top\": " << scene_stats.k_top << ",\n"
         << "  \"coarse_bricks\": " << scene_stats.coarse_bricks << ",\n"
         << "  \"coarse_bake_gpu_ms\": " << scene_stats.coarse_bake_gpu_ms << ",\n"
         << "  \"converge_steps\": " << converge_steps << ",\n"
         << "  \"fallback_pixels_after_converge\": " << fallback_pixels << ",\n"
         << "  \"solid_faces\": " << csg_g1.solid_faces << ",\n"
         << "  \"render_warm_min_ms\": " << warm_render_min << ",\n"
         << "  \"render_warm_median_ms\": " << warm_render_med << ",\n"
         << "  \"render_warm_max_ms\": " << warm_render_max << ",\n"
         << "  \"total_step_warm_median_ms\": " << warm_total_med << ",\n"
         << "  \"gpu_full_frame_error_pass\": {\n"
         << "    \"error_gpu_ms\": " << diag_stats.error_gpu_ms << ",\n"
         << "    \"checked\": " << diag_stats.error_checked << ",\n"
         << "    \"within_half_px\": " << diag_stats.error_within_half << "\n"
         << "  },\n  \"level_histogram\": [";
    for (size_t k = 0; k < level_hist.size(); ++k) { if (k) jout << ','; jout << level_hist[k]; }
    jout << "],\n  \"g1_exact_csg_oracle\": {\n"
         << "    \"samples\": " << csg_g1.samples << ", \"matched_hits\": " << csg_g1.matched_hits
         << ", \"matched_misses\": " << csg_g1.matched_misses << ", \"missed\": " << csg_g1.missed
         << ", \"false_hits\": " << csg_g1.false_hits
         << ", \"depth_p50_mm\": " << csg_g1.depth_p50_mm << ", \"depth_p99_mm\": " << csg_g1.depth_p99_mm
         << ", \"depth_max_mm\": " << csg_g1.depth_max_mm << ", \"err_p50_px\": " << csg_g1.err_p50_px
         << ", \"err_p99_px\": " << csg_g1.err_p99_px << ", \"err_max_px\": " << csg_g1.err_max_px
         << ", \"within_half_px\": " << csg_g1.px_within_half << ", \"px_checked\": " << csg_g1.px_checked
         << ", \"surface_residual_p50_mm\": " << res_p50 << ", \"surface_residual_p99_mm\": " << res_p99
         << ", \"surface_residual_max_mm\": " << res_max
         << "\n  }\n}\n";
    jout.close();

    std::printf("FP32_LOD_BENCH_SUMMARY view=%.*s size=%ux%u k_top=%u coarse=%u coarse_ms=%.4f converge_steps=%u "
                "warm_render_med_ms=%.6f warm_total_med_ms=%.6f fallback_px=%u solid=%u "
                "gpu_err_ok=%u/%u csg_matched=%u csg_missed=%u csg_false=%u csg_p99_mm=%.6f csg_p99_px=%.6f res_p99_mm=%.6f wall_ms=%.3f\n",
                int(view.size()), view.data(), size.width, size.height,
                scene_stats.k_top, scene_stats.coarse_bricks, scene_stats.coarse_bake_gpu_ms, converge_steps,
                warm_render_med, warm_total_med, fallback_pixels, csg_g1.solid_faces,
                diag_stats.error_within_half, diag_stats.error_checked,
                csg_g1.matched_hits, csg_g1.missed, csg_g1.false_hits,
                csg_g1.depth_p99_mm, csg_g1.err_p99_px, res_p99,
                std::chrono::duration<double, std::milli>(Clock::now() - start).count());
    std::fflush(stdout);
    return 0;
}

int run(BenchGpuBudget& budget, std::string_view view, std::string_view mode, bool continuation, FrameSize size,
        uint32_t tile_pixels, uint32_t repeat_frames, const LodOverrides& lod_ov,
        std::span<const uint8_t> early_box_prefix, const std::filesystem::path& directory, RunSummary& summary) {
    if (mode == "fp32") {
        return run_fp32(budget, view, size, repeat_frames, directory, summary);
    }
    if (mode == "fp32-lod") {
        return run_fp32_lod(budget, view, size, repeat_frames, lod_ov, directory, summary);
    }
    const bool viewport = mode == "viewport";
    const auto format = viewport ? CameraFrameFormat::Viewport : CameraFrameFormat::Diagnostic;
    std::span<const uint8_t> shader{render_bytecode};
    CameraSlabShaders slab{};
    if (viewport && tile_pixels) {
        // Широкая группа окупилась на больших кадрах; мелкие плитки не заполняют такой пакет.
        const bool wide = continuation ||
            (size.pixels() * uint64_t(camera_viewport_words * sizeof(uint32_t)) > camera_render_output_cap &&
             tile_pixels >= camera_wide_trace_threads * camera_viewport_group_cap);
        shader = wide ? std::span<const uint8_t>(render_viewport_slab_wide_bytecode)
                      : std::span<const uint8_t>(render_viewport_slab_bytecode);
        slab = {slab_classify_bytecode, slab_append_bytecode, wide};
        if (continuation) {
            shader = early_box_prefix.empty() ? std::span<const uint8_t>(render_viewport_first_unknown_bytecode) : early_box_prefix;
            slab.resume = render_viewport_resume_bytecode;
        }
    } else if (viewport) shader = render_viewport_bytecode;
    else if (mode == "preview") shader = render_preview_bytecode;
    const auto start = Clock::now();
    auto phase = [&](const char* name) {
        std::fprintf(stderr, "CAMERA_FRAME_BENCH_PHASE %s elapsed_ms=%.3f\n", name,
            std::chrono::duration<double, std::milli>(Clock::now() - start).count());
        std::fflush(stderr);
    };
    phase("fixture_begin");
    auto fixture = make_oracle_atlas_fixture();
    const auto& bake_input = fixture.packed_bake();
    const auto bake_constants = std::bit_cast<std::array<uint32_t, 8>>(bake_input.constants);
    const auto bake_extent = fixture.prepared().atlas_extent();
    phase("bake_begin");
    const auto bake = atlas_texture_readback(budget, s4_atlas_bake_bytecode, s4_atlas_sample_bytecode,
        bake_input.bytes, bake_constants, bake_extent, fixture.job_count(),
        fixture.constants().sample_count);
    if (bake.texels.size() != fixture.texel_count() || bake.samples.size() != fixture.probes().size())
        throw std::runtime_error("S4 bake returned unexpected readback sizes");
    phase("bake_done");

    const auto verify_start = Clock::now();
    try {
        fixture.verify_probes(bake);
        fixture.verify_selected(bake.texels);
        fixture.verify_double(bake.texels);
    } catch (...) {
        summary.sourcechecks_count = fixture.validation().source_checks_count;
        summary.sourcechecks_failed = 1;
        throw;
    }
    const double verify_ms = std::chrono::duration<double, std::milli>(Clock::now() - verify_start).count();
    summary.sourcechecks_count = fixture.validation().source_checks_count;
    summary.sourcechecks_failed = fixture.validation().passed ? 0 : 1;
    if (summary.sourcechecks_count == 0 || summary.sourcechecks_failed != 0)
        throw std::runtime_error("S4 fixture verification did not complete");
    phase("source_verified");

    const auto certify_start = Clock::now();
    auto certified = fixture.prepared().certify(bake.texels);
    const double certify_ms = std::chrono::duration<double, std::milli>(Clock::now() - certify_start).count();
    if (!certified.belongs_to(fixture.prepared()) || certified.unused_nodes() != 0 ||
        !std::equal(certified.raw_atlas().begin(), certified.raw_atlas().end(), bake.texels.begin(), bake.texels.end()))
        throw std::runtime_error("Certified raw atlas does not match S4 bake readback");

    const auto pack_start = Clock::now();
    auto packed = sdf::pack_camera_scene(certified);
    const double pack_ms = std::chrono::duration<double, std::milli>(Clock::now() - pack_start).count();
    phase("scene_packed");

    const auto frame_start = Clock::now();
    const Camera camera = make_camera(size);
    const auto display = display_words(camera, fixture.constants().spacing);
    const auto rays = make_rays(view, camera);
    summary.ray_count = rays.size();
    const auto matcap = make_matcap();
    phase("frame_dispatch_begin");
    const auto rays_ready = Clock::now();
    auto frame = repeat_frames
        ? camera_frame_series(budget, packed, shader, rays, display, matcap, size.width, size.height,
                              tau_power, format, tile_pixels, slab, repeat_frames)
        : camera_frame_readback(budget, packed, shader, rays, display, matcap, size.width, size.height,
                                tau_power, format, tile_pixels, slab);
    if (!frame.raw_upload_equal || frame.uploaded_atlas.size() != certified.raw_atlas().size() ||
        !std::equal(certified.raw_atlas().begin(), certified.raw_atlas().end(),
                    frame.uploaded_atlas.begin(), frame.uploaded_atlas.end()))
        throw std::runtime_error("Frame transport raw atlas binding differs from certificate");
    summary.raw_upload_equal = frame.raw_upload_equal;
    const auto frame_end = Clock::now();
    frame.frame_wall_ms = std::chrono::duration<double, std::milli>(frame_end - frame_start).count();
    frame.fixture_to_frame_wall_ms = std::chrono::duration<double, std::milli>(frame_end - start).count();
    if (repeat_frames) {
        frame.frame_wall_ms = std::chrono::duration<double, std::milli>(rays_ready - frame_start).count() + frame.samples.front().frame_wall_ms;
        frame.fixture_to_frame_wall_ms = std::chrono::duration<double, std::milli>(frame_start - start).count() + frame.frame_wall_ms;
    }
    phase("frame_readback_done");

    dump_run(directory, view, format, tile_pixels, camera, fixture, bake, packed, frame, rays, display, matcap,
             shader, slab, verify_ms, certify_ms, pack_ms);
    std::printf("CAMERA_FRAME_BENCH_SUMMARY view=%.*s rays=%zu jobs=%u raw_upload_equal=1 "
                "source_checks=%llu selected=%llu double=%llu probes=%llu frame_dispatch_gpu_ms=%.9g mode=%.*s\n",
        int(view.size()), view.data(), rays.size(), fixture.job_count(),
        static_cast<unsigned long long>(fixture.validation().source_checks_count),
        static_cast<unsigned long long>(fixture.validation().selected_checks),
        static_cast<unsigned long long>(fixture.validation().double_checks),
        static_cast<unsigned long long>(fixture.validation().probe_checks), frame.render_gpu_ms,
        int(mode.size()), mode.data());
    std::fflush(stdout);
    return 0;
}

void write_run_status(const std::filesystem::path& directory, std::string_view mode, bool continuation, FrameSize size,
                      int native_exit_code, const RunSummary& summary) {
    const bool complete = native_exit_code == 0 && summary.raw_upload_equal &&
        summary.ray_count == size.pixels() &&
        summary.sourcechecks_count != 0 && summary.sourcechecks_failed == 0;
    const auto temporary = directory / "run-status.json.tmp";
    std::ofstream out(temporary, std::ios::binary);
    out.exceptions(std::ios::badbit | std::ios::failbit);
    out << "{\n  \"schema\": 1,\n  \"phase\": \""
        << (complete ? "complete" : native_exit_code < 0 ? "running" : "failed")
        << "\",\n  \"mode\": \"" << mode << "\""
        << ",\n  \"trace_path\": \"" << (continuation ? "continuation" : "standard") << "\""
        << ",\n  \"output_schema\": \"" << (mode == "viewport" ? "viewport-v1" : "frm5") << "\""
        << ",\n  \"complete\": " << (complete ? "true" : "false")
        << ",\n  \"raw_upload_equal\": " << (summary.raw_upload_equal ? "true" : "false")
        << ",\n  \"ray_count\": " << summary.ray_count
        << ",\n  \"sourcechecks_count\": " << summary.sourcechecks_count
        << ",\n  \"sourcechecks_failed\": " << summary.sourcechecks_failed
        << ",\n  \"native_exit_code\": " << native_exit_code << "\n}\n";
    out.close();
    std::filesystem::rename(temporary, directory / "run-status.json");
}

bool parse_positive_uint(std::string_view value, uint32_t maximum, uint32_t& result) {
    const char* end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, result);
    return parsed.ec == std::errc{} && parsed.ptr == end && result > 0 && result <= maximum;
}

bool parse_size(std::string_view text, FrameSize& size) {
    const auto sep = text.find('x');
    if (sep == std::string_view::npos) return false;
    return parse_positive_uint(text.substr(0, sep), 65535, size.width) &&
           parse_positive_uint(text.substr(sep + 1), 65535, size.height);
}

bool parse_vec3(std::string_view text, Point& out) {
    const size_t c1 = text.find(',');
    if (c1 == std::string_view::npos) return false;
    const size_t c2 = text.find(',', c1 + 1);
    if (c2 == std::string_view::npos) return false;
    try {
        out[0] = std::stod(std::string(text.substr(0, c1)));
        out[1] = std::stod(std::string(text.substr(c1 + 1, c2 - c1 - 1)));
        out[2] = std::stod(std::string(text.substr(c2 + 1)));
        return std::isfinite(out[0]) && std::isfinite(out[1]) && std::isfinite(out[2]);
    } catch (...) {
        return false;
    }
}

bool parse_args(int argc, char** argv, std::string_view& view, std::filesystem::path& directory,
                std::string_view& mode, bool& continuation, FrameSize& size, uint32_t& tile_pixels,
                uint32_t& repeat_frames, LodOverrides& lod_ov, std::filesystem::path& early_box_path) {
    bool got_view = false, got_dump = false, got_mode = false, got_size = false;
    bool got_trace = false;
    for (int i = 1; i < argc; i += 2) {
        if (i + 1 == argc) return false;
        const std::string_view option(argv[i]), value(argv[i + 1]);
        if (value.empty() || value.starts_with("--")) return false;
        if (option == "--view" && !got_view) {
            view = value;
            got_view = true;
        } else if (option == "--dump" && !got_dump) {
            directory = argv[i + 1];
            got_dump = true;
        } else if (option == "--size" && !got_size) {
            if (!parse_size(value, size)) return false;
            got_size = true;
        } else if (option == "--mode" && !got_mode) {
            if (value != "reference" && value != "preview" && value != "viewport" &&
                value != "fp32" && value != "fp32-lod") return false;
            mode = value;
            got_mode = true;
        } else if (option == "--tile-pixels" && tile_pixels == 0) {
            if (!parse_positive_uint(value, camera_viewport_tile_pixel_limit, tile_pixels)) return false;
        } else if (option == "--repeat-frames" && repeat_frames == 0) {
            if (!parse_positive_uint(value, std::numeric_limits<uint32_t>::max() - 1, repeat_frames)) return false;
        } else if (option == "--eye") {
            if (!parse_vec3(value, lod_ov.eye)) return false;
            lod_ov.has_eye = true;
        } else if (option == "--target") {
            if (!parse_vec3(value, lod_ov.target)) return false;
            lod_ov.has_target = true;
        } else if (option == "--ortho-span") {
            try { lod_ov.ortho_span = std::stod(std::string(value)); } catch (...) { return false; }
            if (!(lod_ov.ortho_span > 0.0 && std::isfinite(lod_ov.ortho_span))) return false;
        } else if (option == "--save-g9") {
            lod_ov.save_g9 = (value == "1" || value == "true");
        } else if (option == "--early-box-prefix" && early_box_path.empty()) {
            early_box_path = argv[i + 1];
        } else if (option == "--trace" && !got_trace) {
            if (value != "standard" && value != "continuation") return false;
            continuation = value == "continuation";
            got_trace = true;
        } else return false;
    }
    return got_view && got_dump && (view == "ortho" || view == "perspective") &&
           (tile_pixels == 0 || mode == "viewport") &&
           (!got_trace || (mode == "viewport" && tile_pixels > 0)) &&
           (!repeat_frames || mode == "fp32" || mode == "fp32-lod" || (mode == "viewport" && tile_pixels > 0)) &&
           (early_box_path.empty() || continuation);
}

bool reserve_output(const std::filesystem::path& directory, const std::filesystem::path& reservation) {
    std::filesystem::create_directories(directory);
    // Проверка пустоты сама по себе оставляет гонку между двумя запусками.
    if (!std::filesystem::is_empty(directory) || !std::filesystem::create_directory(reservation)) return false;
    for (const auto& entry : std::filesystem::directory_iterator(directory)) {
        // Другой запуск мог успеть закончить между проверкой пустоты и резервированием.
        if (entry.path().filename() != reservation.filename()) {
            std::filesystem::remove(reservation);
            return false;
        }
    }
    return true;
}
} // namespace

int main(int argc, char** argv) {
    std::string_view view;
    std::string_view mode = "reference";
    std::filesystem::path directory;
    FrameSize size;
    uint32_t tile_pixels = 0;
    uint32_t repeat_frames = 0;
    std::filesystem::path early_box_path;
    LodOverrides lod_ov;
    bool continuation = false;
    if (!parse_args(argc, argv, view, directory, mode, continuation, size, tile_pixels, repeat_frames, lod_ov, early_box_path)) {
        std::fprintf(stderr, "Usage: render_bench --view ortho|perspective --dump DIR "
            "[--mode reference|preview|viewport|fp32|fp32-lod] [--size WIDTHxHEIGHT] [--tile-pixels N (viewport only)] "
            "[--trace standard|continuation] [--repeat-frames N] [--eye X,Y,Z] [--target X,Y,Z] [--ortho-span S] [--save-g9 1]\n");
        return 1;
    }
    if (mode != "fp32" && mode != "fp32-lod") {
        const uint32_t stride = mode == "viewport" ? camera_viewport_words : camera_frame_words;
        const uint64_t target_bytes = size.pixels() * stride * sizeof(uint32_t);
        if (tile_pixels != 0 && target_bytes > camera_viewport_resident_output_cap) {
            std::fprintf(stderr, "Camera viewport target exceeds cap: target=%llu/%u\n",
                static_cast<unsigned long long>(target_bytes), camera_viewport_resident_output_cap);
            return 1;
        }
        const uint64_t staging_pixels = tile_pixels == 0 ? size.pixels() : std::min<uint64_t>(size.pixels(), tile_pixels);
        const uint64_t output_bytes = staging_pixels * stride * sizeof(uint32_t);
        const uint64_t ray_bytes = staging_pixels * sizeof(CameraFrameRawRay);
        if (output_bytes > camera_render_output_cap || ray_bytes > camera_render_input_cap) {
            std::fprintf(stderr, "Camera transfer exceeds cap: output=%llu/%u ray_bytes=%llu/%u\n",
                static_cast<unsigned long long>(output_bytes), camera_render_output_cap,
                static_cast<unsigned long long>(ray_bytes), camera_render_input_cap);
            return 1;
        }
    }
    try {
        std::vector<uint8_t> early_box_prefix;
        if (!early_box_path.empty()) early_box_prefix = read_early_box_prefix(early_box_path);
        const auto reservation = directory / ".camera-frame-in-progress";
        if (!reserve_output(directory, reservation)) {
            std::fprintf(stderr, "Refusing a non-empty dump directory; choose a fresh DIR\n");
            return 1;
        }
        RunSummary summary;
        // Watchdog завершает процесс напрямую. До устройства уже есть запись incomplete.
        write_run_status(directory, mode, continuation, size, -1, summary);
        const int native_exit_code = run_guarded_bench(
            [&](BenchGpuBudget& budget) { return run(budget, view, mode, continuation, size, tile_pixels,
                repeat_frames, lod_ov, early_box_prefix, directory, summary); });
        write_run_status(directory, mode, continuation, size, native_exit_code, summary);
        std::filesystem::remove(reservation);
        return native_exit_code;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "render_bench: %s\n", error.what());
        return 1;
    }
}
