#pragma once

#include "engine.h"

#include <array>

namespace sdf_studio {

class StudioCamera {
public:
    StudioCamera();

    void reset();
    void focus_bounds(const std::array<float, 3>& min_mm, const std::array<float, 3>& max_mm);

    void orbit(float delta_x_px, float delta_y_px);
    void orbit_around_point(const std::array<float, 3>& pivot_world, float delta_x_px, float delta_y_px);
    std::array<float, 3> eye_world() const;
    void pan(float delta_x_px, float delta_y_px, float viewport_height_px);
    void zoom(float wheel_steps);
    void fly(float forward_dir, float right_dir, float up_dir, float dt_sec, bool fast = false);
    bool apply_spacenav(float tx, float ty, float tz, float rx, float ry, float rz, float dt_sec);

    void set_ortho(bool enabled) noexcept { ortho_ = enabled; }
    bool is_ortho() const noexcept { return ortho_; }
    void toggle_ortho() noexcept { ortho_ = !ortho_; }

    float yaw_rad() const noexcept { return yaw_rad_; }
    float pitch_rad() const noexcept { return pitch_rad_; }
    float distance_mm() const noexcept { return distance_mm_; }
    float fov_y_deg() const noexcept { return fov_y_deg_; }
    void set_fov_deg(float deg) noexcept { fov_y_deg_ = (deg < 12.0f) ? 12.0f : (deg > 110.0f ? 110.0f : deg); }
    float lod_scale() const noexcept { return lod_scale_; }
    void set_lod_scale(float s) noexcept { lod_scale_ = (s < 0.25f) ? 0.25f : (s > 4.0f ? 4.0f : s); }

    const std::array<float, 3>& target() const noexcept { return target_; }
    void set_pose(const std::array<float, 3>& target, float yaw_rad, float pitch_rad, float distance_mm);

    sdf_engine::CameraView to_camera_view(uint32_t viewport_width, uint32_t viewport_height) const;

private:
    std::array<float, 3> target_{0.0f, 0.0f, 0.0f};
    float yaw_rad_ = 0.68f;
    float pitch_rad_ = 0.42f;
    float distance_mm_ = 120.0f;
    float fov_y_deg_ = 40.0f;
    float lod_scale_ = 1.0f;
    bool ortho_ = false;
};

} // namespace sdf_studio
