#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace sdf_studio::input {

struct SpaceNavConfig {
    bool enabled = true;
    float deadzone = 0.06f;
    float expo = 1.6f;
    float trans_speed = 0.9f;
    float rot_speed = 1.8f;
    float zoom_speed = 1.4f;
    float raw_full_scale = 350.0f;
    float stale_timeout_sec = 0.35f;
    bool dominant_axis_only = false;
    std::array<bool, 6> invert_axes{}; // tx, ty, tz, rx, ry, rz
};

struct SpaceNavMotion {
    float tx = 0.0f;
    float ty = 0.0f;
    float tz = 0.0f;
    float rx = 0.0f;
    float ry = 0.0f;
    float rz = 0.0f;
    bool btn_left = false;
    bool btn_right = false;
    bool edge_left = false;
    bool edge_right = false;
    bool active = false;
};

struct SpaceNavDecodeResult {
    bool valid = false;
    bool has_translation = false;
    bool has_rotation = false;
    bool has_buttons = false;
    float tx = 0.0f;
    float ty = 0.0f;
    float tz = 0.0f;
    float rx = 0.0f;
    float ry = 0.0f;
    float rz = 0.0f;
    bool btn_left = false;
    bool btn_right = false;
};

// Детерминированный декодер HID-пакетов 3Dconnexion / Multi-Axis Controller:
// - has_report_id = true: Win32 HID Report ID 1 (T 6B или T+R 12B int16), ID 2 (R 6B int16), ID 3 (Buttons).
// - has_report_id = false: компактный 6/7-байтовый signed8 (/100.0) фрейм (совместим с voxel-clay/spacemouse.js).
SpaceNavDecodeResult decode_spacenav_hid_packet(std::span<const uint8_t> report,
                                                bool has_report_id = true,
                                                float raw_full_scale = 350.0f);

float shape_spacenav_axis(float raw_norm, float deadzone, float expo, bool invert) noexcept;

class SpaceNavHid {
public:
    static bool is_supported_usage(uint16_t usage_page, uint16_t usage) noexcept;
    static bool is_known_vid_pid(uint16_t vendor_id, uint16_t product_id) noexcept;

    bool register_raw_input(void* hwnd);
    bool process_wm_input(uintptr_t hrawinput, uint64_t qpc_now);
    bool feed_hid_report(std::span<const uint8_t> report, bool has_report_id, uint64_t qpc_now);

    void clear_state() noexcept;
    SpaceNavMotion update(float dt_sec, uint64_t qpc_now, uint64_t qpc_freq, bool window_focused);

    SpaceNavConfig& config() noexcept { return cfg_; }
    const SpaceNavConfig& config() const noexcept { return cfg_; }
    bool registered() const noexcept { return registered_; }
    uint64_t packets_received() const noexcept { return packets_received_; }

private:
    SpaceNavConfig cfg_{};
    std::array<float, 6> raw_axes_{};
    bool cur_btn_left_ = false;
    bool cur_btn_right_ = false;
    bool prev_btn_left_ = false;
    bool prev_btn_right_ = false;
    uint64_t last_packet_qpc_ = 0;
    uint64_t packets_received_ = 0;
    bool registered_ = false;
};

} // namespace sdf_studio::input
