#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <span>
#include <stdexcept>

namespace edit_demo {

struct Capture {
    uint32_t width{}, height{}, revision{};
    float operation_x{}, yaw{}, pitch{};
    bool selected{};
    double scene_update_ms{}, render_gpu_ms{}, frame_wall_ms{}, edit_to_ready_ms{-1}, input_to_ready_ms{-1};
    int hole_pixel_x{}, hole_pixel_y{}, target_pixel_x{}, target_pixel_y{};
    int viewport_left{}, viewport_top{}, viewport_width{}, viewport_height{};
    float operation_y{};
    double viewport_pipeline_ms{}, viewport_resource_ms{}, upload_gpu_ms{}, readback_gpu_ms{}, present_copy_gpu_ms{};
    float old_probe_depth{}, target_probe_depth{};
    uint32_t old_probe_status{}, target_probe_status{};
};

inline void write_capture(const std::filesystem::path& dir, unsigned index, const Capture& c,
                          std::span<const uint8_t> pixels) {
    if (!c.width || !c.height || pixels.size() != uint64_t(c.width) * c.height * 4)
        throw std::runtime_error("Incomplete demo viewport capture");
    std::ostringstream stem;
    stem << "frame-" << std::setfill('0') << std::setw(4) << index;
    const auto raw = dir / (stem.str() + ".rgba"), json = dir / (stem.str() + ".json");
    const auto temp = dir / (stem.str() + ".part");
    if (std::filesystem::exists(raw) || std::filesystem::exists(json))
        throw std::runtime_error("Demo capture already exists");
    std::ofstream data(raw, std::ios::binary);
    data.exceptions(std::ios::failbit | std::ios::badbit);
    data.write(reinterpret_cast<const char*>(pixels.data()), std::streamsize(pixels.size()));
    data.close();
    // Публикуем метаданные только для полностью записанного readback.
    std::ofstream out(temp, std::ios::binary);
    out.exceptions(std::ios::failbit | std::ios::badbit);
    out << std::setprecision(17) << std::boolalpha
        << "{\"width\":" << c.width << ",\"height\":" << c.height
        << ",\"revision\":" << c.revision << ",\"operation_x\":" << c.operation_x
        << ",\"operation_y\":" << c.operation_y
        << ",\"yaw\":" << c.yaw << ",\"pitch\":" << c.pitch << ",\"selected\":" << c.selected
        << ",\"scene_update_ms\":" << c.scene_update_ms << ",\"render_gpu_ms\":" << c.render_gpu_ms
        << ",\"frame_wall_ms\":" << c.frame_wall_ms << ",\"edit_to_ready_ms\":" << c.edit_to_ready_ms
        << ",\"input_to_ready_ms\":" << c.input_to_ready_ms
        << ",\"viewport_pipeline_ms\":" << c.viewport_pipeline_ms
        << ",\"viewport_resource_ms\":" << c.viewport_resource_ms
        << ",\"upload_gpu_ms\":" << c.upload_gpu_ms << ",\"readback_gpu_ms\":" << c.readback_gpu_ms
        << ",\"present_copy_gpu_ms\":" << c.present_copy_gpu_ms
        << ",\"old_probe_depth\":" << c.old_probe_depth << ",\"target_probe_depth\":" << c.target_probe_depth
        << ",\"old_probe_status\":" << c.old_probe_status << ",\"target_probe_status\":" << c.target_probe_status
        << ",\"hole_pixel_x\":" << c.hole_pixel_x << ",\"hole_pixel_y\":" << c.hole_pixel_y
        << ",\"target_pixel_x\":" << c.target_pixel_x << ",\"target_pixel_y\":" << c.target_pixel_y
        << ",\"viewport_left\":" << c.viewport_left << ",\"viewport_top\":" << c.viewport_top
        << ",\"viewport_width\":" << c.viewport_width << ",\"viewport_height\":" << c.viewport_height << "}\n";
    out.close();
    std::filesystem::rename(temp, json);
}
}
