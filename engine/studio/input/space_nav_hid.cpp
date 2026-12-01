#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "space_nav_hid.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace sdf_studio::input {

namespace {

int16_t read_le_i16(const uint8_t* p) noexcept {
    const uint16_t u = static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
    return static_cast<int16_t>(u);
}

float norm_i16(int16_t v, float scale) noexcept {
    if (scale <= 1e-6f) scale = 350.0f;
    return std::clamp(static_cast<float>(v) / scale, -1.0f, 1.0f);
}

} // namespace

float shape_spacenav_axis(float raw_norm, float deadzone, float expo, bool invert) noexcept {
    const float v = std::clamp(raw_norm, -1.0f, 1.0f);
    const float dz = std::clamp(deadzone, 0.0f, 0.9f);
    const float a = std::abs(v);
    if (a <= dz) return 0.0f;
    const float rem = (a - dz) / (1.0f - dz);
    const float shaped = std::pow(std::clamp(rem, 0.0f, 1.0f), std::max(0.1f, expo));
    float out = (v >= 0.0f) ? shaped : -shaped;
    return invert ? -out : out;
}

SpaceNavDecodeResult decode_spacenav_hid_packet(std::span<const uint8_t> report,
                                                bool has_report_id,
                                                float raw_full_scale) {
    SpaceNavDecodeResult res{};
    if (!has_report_id) {
        if (report.size() < 6u) return res;
        res.valid = true;
        res.has_translation = true;
        res.has_rotation = true;
        res.tx = std::clamp(static_cast<float>(static_cast<int8_t>(report[0])) / 100.0f, -1.0f, 1.0f);
        res.ty = std::clamp(static_cast<float>(static_cast<int8_t>(report[1])) / 100.0f, -1.0f, 1.0f);
        res.tz = std::clamp(static_cast<float>(static_cast<int8_t>(report[2])) / 100.0f, -1.0f, 1.0f);
        res.rx = std::clamp(static_cast<float>(static_cast<int8_t>(report[3])) / 100.0f, -1.0f, 1.0f);
        res.ry = std::clamp(static_cast<float>(static_cast<int8_t>(report[4])) / 100.0f, -1.0f, 1.0f);
        res.rz = std::clamp(static_cast<float>(static_cast<int8_t>(report[5])) / 100.0f, -1.0f, 1.0f);
        return res;
    }

    if (report.empty()) return res;
    const uint8_t rid = report[0];
    if (rid == 1u && report.size() >= 7u) {
        res.valid = true;
        res.has_translation = true;
        res.tx = norm_i16(read_le_i16(&report[1]), raw_full_scale);
        res.ty = norm_i16(read_le_i16(&report[3]), raw_full_scale);
        res.tz = norm_i16(read_le_i16(&report[5]), raw_full_scale);
        if (report.size() >= 13u) {
            res.has_rotation = true;
            res.rx = norm_i16(read_le_i16(&report[7]), raw_full_scale);
            res.ry = norm_i16(read_le_i16(&report[9]), raw_full_scale);
            res.rz = norm_i16(read_le_i16(&report[11]), raw_full_scale);
        }
        return res;
    }
    if (rid == 2u && report.size() >= 7u) {
        res.valid = true;
        res.has_rotation = true;
        res.rx = norm_i16(read_le_i16(&report[1]), raw_full_scale);
        res.ry = norm_i16(read_le_i16(&report[3]), raw_full_scale);
        res.rz = norm_i16(read_le_i16(&report[5]), raw_full_scale);
        return res;
    }
    if (rid == 3u && report.size() >= 2u) {
        res.valid = true;
        res.has_buttons = true;
        uint32_t mask = 0u;
        const size_t nbytes = std::min<size_t>(4u, report.size() - 1u);
        for (size_t i = 0; i < nbytes; ++i) {
            mask |= (static_cast<uint32_t>(report[1u + i]) << (8u * i));
        }
        res.btn_left = (mask & 0x1u) != 0u;
        res.btn_right = (mask & 0x2u) != 0u;
        return res;
    }
    return res;
}

bool SpaceNavHid::is_supported_usage(uint16_t usage_page, uint16_t usage) noexcept {
    // HID Generic Desktop (0x01) Multi-axis Controller (0x08) or 3D Game Controller / Digitizer Joystick
    return usage_page == 0x0001u && (usage == 0x0008u || usage == 0x0004u);
}

bool SpaceNavHid::is_known_vid_pid(uint16_t vendor_id, uint16_t product_id) noexcept {
    if (vendor_id != 0x046Du && vendor_id != 0x256Fu) return false;
    switch (product_id) {
    case 0xC626u:
    case 0xC62Eu:
    case 0xC62Fu:
    case 0xC631u:
    case 0xC632u:
    case 0xC633u:
    case 0xC635u:
    case 0xC638u:
    case 0xC652u:
        return true;
    default:
        return vendor_id == 0x256Fu;
    }
}

bool SpaceNavHid::register_raw_input(void* hwnd) {
    if (!hwnd) return false;
    RAWINPUTDEVICE dev{};
    dev.usUsagePage = 0x01; // Generic Desktop Controls
    dev.usUsage = 0x08;     // Multi-axis Controller (3Dconnexion SpaceNavigator / SpaceMouse)
    dev.dwFlags = 0u;       // Foreground only when window has focus
    dev.hwndTarget = static_cast<HWND>(hwnd);
    registered_ = (RegisterRawInputDevices(&dev, 1u, sizeof(dev)) == TRUE);
    return registered_;
}

bool SpaceNavHid::process_wm_input(uintptr_t hrawinput, uint64_t qpc_now) {
    HRAWINPUT hri = reinterpret_cast<HRAWINPUT>(hrawinput);
    UINT sz = 0u;
    if (GetRawInputData(hri, RID_INPUT, nullptr, &sz, sizeof(RAWINPUTHEADER)) != 0u || sz < sizeof(RAWINPUTHEADER)) {
        return false;
    }
    std::vector<uint8_t> buf(sz);
    if (GetRawInputData(hri, RID_INPUT, buf.data(), &sz, sizeof(RAWINPUTHEADER)) != sz) {
        return false;
    }
    const auto* ri = reinterpret_cast<const RAWINPUT*>(buf.data());
    if (ri->header.dwType != RIM_TYPEHID || ri->data.hid.dwSizeHid == 0u || ri->data.hid.dwCount == 0u) {
        return false;
    }

    RID_DEVICE_INFO info{};
    info.cbSize = sizeof(info);
    UINT info_sz = sizeof(info);
    if (GetRawInputDeviceInfoW(ri->header.hDevice, RIDI_DEVICEINFO, &info, &info_sz) == UINT(-1)) {
        return false;
    }
    if (info.dwType != RIM_TYPEHID ||
        !is_supported_usage(info.hid.usUsagePage, info.hid.usUsage)) {
        return false;
    }

    const uint8_t* raw = ri->data.hid.bRawData;
    const uint32_t stride = ri->data.hid.dwSizeHid;
    const uint32_t count = ri->data.hid.dwCount;
    bool any = false;
    for (uint32_t i = 0; i < count; ++i) {
        const std::span<const uint8_t> report(raw + size_t(i) * stride, stride);
        if (feed_hid_report(report, true, qpc_now)) {
            any = true;
        }
    }
    return any;
}

bool SpaceNavHid::feed_hid_report(std::span<const uint8_t> report, bool has_report_id, uint64_t qpc_now) {
    const auto dec = decode_spacenav_hid_packet(report, has_report_id, cfg_.raw_full_scale);
    if (!dec.valid) return false;
    if (dec.has_translation) {
        raw_axes_[0] = dec.tx;
        raw_axes_[1] = dec.ty;
        raw_axes_[2] = dec.tz;
    }
    if (dec.has_rotation) {
        raw_axes_[3] = dec.rx;
        raw_axes_[4] = dec.ry;
        raw_axes_[5] = dec.rz;
    }
    if (dec.has_buttons) {
        cur_btn_left_ = dec.btn_left;
        cur_btn_right_ = dec.btn_right;
    }
    last_packet_qpc_ = qpc_now;
    ++packets_received_;
    return true;
}

void SpaceNavHid::clear_state() noexcept {
    raw_axes_.fill(0.0f);
    cur_btn_left_ = false;
    cur_btn_right_ = false;
    prev_btn_left_ = false;
    prev_btn_right_ = false;
}

SpaceNavMotion SpaceNavHid::update(float dt_sec, uint64_t qpc_now, uint64_t qpc_freq, bool window_focused) {
    SpaceNavMotion m{};
    if (!cfg_.enabled || !window_focused) {
        clear_state();
        return m;
    }
    if (last_packet_qpc_ > 0 && qpc_freq > 0 && qpc_now >= last_packet_qpc_) {
        const double age = static_cast<double>(qpc_now - last_packet_qpc_) / static_cast<double>(qpc_freq);
        if (age > static_cast<double>(cfg_.stale_timeout_sec)) {
            raw_axes_.fill(0.0f);
        }
    }

    std::array<float, 6> s{};
    for (size_t i = 0; i < 6; ++i) {
        s[i] = shape_spacenav_axis(raw_axes_[i], cfg_.deadzone, cfg_.expo, cfg_.invert_axes[i]);
    }
    if (cfg_.dominant_axis_only) {
        size_t dom = 0;
        float best = std::abs(s[0]);
        for (size_t i = 1; i < 6; ++i) {
            if (std::abs(s[i]) > best) {
                best = std::abs(s[i]);
                dom = i;
            }
        }
        for (size_t i = 0; i < 6; ++i) {
            if (i != dom) s[i] = 0.0f;
        }
    }

    (void)dt_sec;
    m.tx = s[0] * cfg_.trans_speed;
    m.ty = s[1] * cfg_.zoom_speed;
    m.tz = s[2] * cfg_.trans_speed;
    m.rx = s[3] * cfg_.rot_speed;
    m.ry = s[4] * cfg_.rot_speed;
    m.rz = s[5] * cfg_.rot_speed;
    m.btn_left = cur_btn_left_;
    m.btn_right = cur_btn_right_;
    m.edge_left = cur_btn_left_ && !prev_btn_left_;
    m.edge_right = cur_btn_right_ && !prev_btn_right_;
    prev_btn_left_ = cur_btn_left_;
    prev_btn_right_ = cur_btn_right_;

    m.active = (std::abs(m.tx) > 1e-5f || std::abs(m.ty) > 1e-5f || std::abs(m.tz) > 1e-5f ||
                std::abs(m.rx) > 1e-5f || std::abs(m.ry) > 1e-5f || std::abs(m.rz) > 1e-5f ||
                m.edge_left || m.edge_right);
    return m;
}

} // namespace sdf_studio::input
