#include "studio_camera.h"

#include <algorithm>
#include <cmath>

namespace sdf_studio {

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kMaxPitch = 1.54f;

std::array<float, 3> norm3(std::array<float, 3> v) {
    const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (len < 1e-8f) {
        return {0.0f, 0.0f, 1.0f};
    }
    return {v[0] / len, v[1] / len, v[2] / len};
}

std::array<float, 3> cross3(const std::array<float, 3>& a, const std::array<float, 3>& b) {
    return {
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0]
    };
}

void compute_basis(float yaw_rad, float pitch_rad,
                   std::array<float, 3>& out_forward,
                   std::array<float, 3>& out_right,
                   std::array<float, 3>& out_up) {
    const float cp = std::cos(pitch_rad);
    const float sp = std::sin(pitch_rad);
    const float cy = std::cos(yaw_rad);
    const float sy = std::sin(yaw_rad);

    // Eye direction relative to target: Y up, right-handed world space.
    const std::array<float, 3> to_eye = norm3({cp * sy, sp, cp * cy});
    out_forward = {-to_eye[0], -to_eye[1], -to_eye[2]};
    out_right = norm3(cross3(out_forward, {0.0f, 1.0f, 0.0f}));
    out_up = norm3(cross3(out_right, out_forward));
}

} // namespace

StudioCamera::StudioCamera() {
    reset();
}

void StudioCamera::reset() {
    target_ = {0.0f, 4.0f, 0.0f};
    yaw_rad_ = 0.65f;
    pitch_rad_ = 0.38f;
    distance_mm_ = 115.0f;
    fov_y_deg_ = 40.0f;
    lod_scale_ = 1.0f;
    ortho_ = false;
}

void StudioCamera::focus_bounds(const std::array<float, 3>& min_mm, const std::array<float, 3>& max_mm) {
    target_ = {
        0.5f * (min_mm[0] + max_mm[0]),
        0.5f * (min_mm[1] + max_mm[1]),
        0.5f * (min_mm[2] + max_mm[2]),
    };
    const float dx = max_mm[0] - min_mm[0];
    const float dy = max_mm[1] - min_mm[1];
    const float dz = max_mm[2] - min_mm[2];
    const float diag = std::sqrt(dx * dx + dy * dy + dz * dz);
    const float half_fov = 0.5f * fov_y_deg_ * (kPi / 180.0f);
    const float tan_half = std::max(0.1f, std::tan(half_fov));
    distance_mm_ = std::clamp((0.6f * std::max(10.0f, diag)) / tan_half, 12.0f, 5000.0f);
}

void StudioCamera::orbit(float delta_x_px, float delta_y_px) {
    constexpr float kOrbitSens = 0.0065f;
    yaw_rad_ -= delta_x_px * kOrbitSens;
    pitch_rad_ = std::clamp(pitch_rad_ + delta_y_px * kOrbitSens, -kMaxPitch, kMaxPitch);
}

std::array<float, 3> StudioCamera::eye_world() const {
    std::array<float, 3> fwd{}, rgt{}, up{};
    compute_basis(yaw_rad_, pitch_rad_, fwd, rgt, up);
    return {
        target_[0] - fwd[0] * distance_mm_,
        target_[1] - fwd[1] * distance_mm_,
        target_[2] - fwd[2] * distance_mm_,
    };
}

void StudioCamera::orbit_around_point(const std::array<float, 3>& pivot_world, float delta_x_px, float delta_y_px) {
    constexpr float kOrbitSens = 0.0065f;
    std::array<float, 3> fwd_old{}, rgt_old{}, up_old{};
    compute_basis(yaw_rad_, pitch_rad_, fwd_old, rgt_old, up_old);
    const std::array<float, 3> v_old{
        (target_[0] - fwd_old[0] * distance_mm_) - pivot_world[0],
        (target_[1] - fwd_old[1] * distance_mm_) - pivot_world[1],
        (target_[2] - fwd_old[2] * distance_mm_) - pivot_world[2],
    };
    const float c_r = v_old[0] * rgt_old[0] + v_old[1] * rgt_old[1] + v_old[2] * rgt_old[2];
    const float c_u = v_old[0] * up_old[0] + v_old[1] * up_old[1] + v_old[2] * up_old[2];
    const float c_f = -(v_old[0] * fwd_old[0] + v_old[1] * fwd_old[1] + v_old[2] * fwd_old[2]);

    yaw_rad_ -= delta_x_px * kOrbitSens;
    pitch_rad_ = std::clamp(pitch_rad_ + delta_y_px * kOrbitSens, -kMaxPitch, kMaxPitch);

    std::array<float, 3> fwd_new{}, rgt_new{}, up_new{};
    compute_basis(yaw_rad_, pitch_rad_, fwd_new, rgt_new, up_new);
    const std::array<float, 3> eye_new{
        pivot_world[0] + c_r * rgt_new[0] + c_u * up_new[0] - c_f * fwd_new[0],
        pivot_world[1] + c_r * rgt_new[1] + c_u * up_new[1] - c_f * fwd_new[1],
        pivot_world[2] + c_r * rgt_new[2] + c_u * up_new[2] - c_f * fwd_new[2],
    };
    target_ = {
        eye_new[0] + fwd_new[0] * distance_mm_,
        eye_new[1] + fwd_new[1] * distance_mm_,
        eye_new[2] + fwd_new[2] * distance_mm_,
    };
}

void StudioCamera::pan(float delta_x_px, float delta_y_px, float viewport_height_px) {
    if (viewport_height_px < 1.0f) return;
    std::array<float, 3> fwd{}, rgt{}, up{};
    compute_basis(yaw_rad_, pitch_rad_, fwd, rgt, up);

    const float half_fov = 0.5f * fov_y_deg_ * (kPi / 180.0f);
    const float world_h = 2.0f * distance_mm_ * std::tan(half_fov);
    const float mm_per_px = world_h / viewport_height_px;

    target_[0] -= rgt[0] * delta_x_px * mm_per_px - up[0] * delta_y_px * mm_per_px;
    target_[1] -= rgt[1] * delta_x_px * mm_per_px - up[1] * delta_y_px * mm_per_px;
    target_[2] -= rgt[2] * delta_x_px * mm_per_px - up[2] * delta_y_px * mm_per_px;
}

void StudioCamera::zoom(float wheel_steps) {
    const float factor = std::pow(0.88f, wheel_steps);
    distance_mm_ = std::clamp(distance_mm_ * factor, 4.0f, 6000.0f);
}

void StudioCamera::fly(float forward_dir, float right_dir, float up_dir, float dt_sec, bool fast) {
    if (dt_sec <= 0.0f) return;
    const float dt = std::min(dt_sec, 0.1f);
    std::array<float, 3> fwd{}, rgt{}, up{};
    compute_basis(yaw_rad_, pitch_rad_, fwd, rgt, up);
    const float speed = std::max(8.0f, distance_mm_ * 0.85f) * (fast ? 2.4f : 1.0f) * dt;
    for (int a = 0; a < 3; ++a) {
        target_[a] += (fwd[a] * forward_dir + rgt[a] * right_dir + up[a] * up_dir) * speed;
    }
}

bool StudioCamera::apply_spacenav(float tx, float ty, float tz, float rx, float /*ry*/, float rz, float dt_sec) {
    if (dt_sec <= 0.0f) return false;
    const float dt = std::min(dt_sec, 0.1f);
    if (std::abs(tx) < 1e-5f && std::abs(ty) < 1e-5f && std::abs(tz) < 1e-5f &&
        std::abs(rx) < 1e-5f && std::abs(rz) < 1e-5f) {
        return false;
    }

    std::array<float, 3> fwd{}, rgt{}, up{};
    compute_basis(yaw_rad_, pitch_rad_, fwd, rgt, up);

    const float pan_mm = distance_mm_ * 0.85f * dt;
    target_[0] += (rgt[0] * tx - up[0] * tz) * pan_mm;
    target_[1] += (rgt[1] * tx - up[1] * tz) * pan_mm;
    target_[2] += (rgt[2] * tx - up[2] * tz) * pan_mm;

    if (std::abs(ty) >= 1e-5f) {
        const float zfactor = std::exp(std::clamp(ty * dt, -1.0f, 1.0f));
        distance_mm_ = std::clamp(distance_mm_ * zfactor, 4.0f, 6000.0f);
    }

    yaw_rad_ -= rz * dt;
    pitch_rad_ = std::clamp(pitch_rad_ + rx * dt, -kMaxPitch, kMaxPitch);
    return true;
}

void StudioCamera::set_pose(const std::array<float, 3>& target, float yaw_rad, float pitch_rad, float distance_mm) {
    target_ = target;
    yaw_rad_ = yaw_rad;
    pitch_rad_ = std::clamp(pitch_rad, -kMaxPitch, kMaxPitch);
    distance_mm_ = std::clamp(distance_mm, 4.0f, 6000.0f);
}

sdf_engine::CameraView StudioCamera::to_camera_view(uint32_t viewport_width, uint32_t viewport_height) const {
    const float aspect = (viewport_height > 0u) ? (float(viewport_width) / float(viewport_height)) : 1.0f;
    std::array<float, 3> fwd{}, rgt{}, up{};
    compute_basis(yaw_rad_, pitch_rad_, fwd, rgt, up);

    const float half_fov = 0.5f * fov_y_deg_ * (kPi / 180.0f);
    const float tan_half = std::tan(half_fov);

    sdf_engine::CameraView cam{};
    cam.ortho = ortho_;
    cam.eye = {
        target_[0] - fwd[0] * distance_mm_,
        target_[1] - fwd[1] * distance_mm_,
        target_[2] - fwd[2] * distance_mm_,
    };
    cam.forward = fwd;
    cam.right = rgt;
    cam.up = up;
    cam.near_t = 0.25f;
    cam.far_t = std::max(10000.0f, distance_mm_ * 4.0f);
    if (ortho_) {
        const float half_h = distance_mm_ * tan_half;
        cam.proj_scale_y = half_h;
        cam.proj_scale_x = half_h * aspect;
    } else {
        cam.proj_scale_y = tan_half;
        cam.proj_scale_x = tan_half * aspect;
    }
    cam.lod_scale = lod_scale_;
    return cam;
}

} // namespace sdf_studio
