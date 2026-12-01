#include "edit_demo_scene.h"
#include "camera_frame_matcap.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <stdexcept>

namespace {
using V = std::array<double, 3>;
constexpr double distance = 65.0, face_z = 3.2;
constexpr float cut_radius = 4.5f;
constexpr double tick = 0.004;
constexpr size_t cut = 1;

struct Camera { V eye, right, up, forward; };
Camera camera(float yaw, float pitch) {
    const double sy = std::sin(yaw), cy = std::cos(yaw);
    const double sp = std::sin(pitch), cp = std::cos(pitch);
    const V back{sy * cp, sp, cy * cp};
    return {{distance * back[0], distance * back[1], distance * back[2]},
            {cy, 0.0, -sy}, {-sy * sp, cp, -cy * sp}, {-back[0], -back[1], -back[2]}};
}

double units_per_pixel(unsigned width, unsigned height) {
    if (!width || !height) throw std::invalid_argument("Empty edit viewport");
    return std::max(39.0 / height, 56.0 / width);
}

double dot(V a, V b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
V ray_origin(const Camera& c, double horizontal, double vertical) {
    V point = c.eye;
    for (size_t i = 0; i < 3; ++i) point[i] += c.right[i] * horizontal + c.up[i] * vertical;
    return point;
}
uint32_t word(double value) { return std::bit_cast<uint32_t>(static_cast<float>(value)); }

sdf_engine::Edit bore(float x, float y, float radius) {
    sdf_engine::Edit edit{};
    edit.type = sdf_engine::PrimitiveType::Cylinder;
    edit.op = sdf_engine::Operation::Difference;
    edit.blend = sdf_engine::BlendMode::None;
    edit.params[0] = radius;
    edit.params[1] = 12.0f;
    auto& t = edit.transform;
    t.position[0] = x;
    t.position[1] = y;
    // Cylinder primitives use local Y as their axis, the flange is drilled along world Z.
    t.to_local[1][1] = 0;
    t.to_local[1][2] = 1;
    t.to_local[2][1] = -1;
    t.to_local[2][2] = 0;
    return edit;
}
}

EditDemoScene::EditDemoScene() {
    sdf_engine::Edit plate{};
    plate.type = sdf_engine::PrimitiveType::RoundedBox;
    plate.op = sdf_engine::Operation::Union;
    plate.blend = sdf_engine::BlendMode::None;
    plate.params[0] = 48;
    plate.params[1] = 28;
    plate.params[2] = static_cast<float>(2 * face_z);
    plate.params[3] = 2.0f;
    edits_.push_back(plate);
    edits_.push_back(bore(-8, 0, cut_radius));
    for (float y : {-9.0f, 9.0f})
        for (float x : {-18.0f, 18.0f}) edits_.push_back(bore(x, y, 2.0f));
}

float EditDemoScene::yaw() const { return static_cast<float>(yaw_ticks_ * tick); }
float EditDemoScene::pitch() const { return static_cast<float>(pitch_ticks_ * tick); }
void EditDemoScene::orbit(int dx, int dy) {
    if (drag_) return;
    yaw_ticks_ = static_cast<int>((static_cast<int64_t>(yaw_ticks_) + dx) % 1571);
    pitch_ticks_ = static_cast<int>(std::clamp<int64_t>(static_cast<int64_t>(pitch_ticks_) + dy, -386, 386));
}

std::array<float, 2> EditDemoScene::cut_position() const {
    const auto& p = edits_[cut].transform.position;
    return {p[0], p[1]};
}

void EditDemoScene::set_cut(std::array<float, 2> p) {
    edits_[cut].transform.position[0] = p[0];
    edits_[cut].transform.position[1] = p[1];
}

std::array<float, 2> EditDemoScene::project_on_face(float x, float y, unsigned width, unsigned height) const {
    const auto c = camera(yaw(), pitch());
    const V p{double(x), double(y), std::copysign(face_z, c.eye[2])};
    const double pixel = units_per_pixel(width, height);
    return {static_cast<float>(0.5 * width - 0.5 + dot(p, c.right) / pixel),
            static_cast<float>(0.5 * height - 0.5 - dot(p, c.up) / pixel)};
}

std::optional<std::array<float, 2>> EditDemoScene::pointer_on_face(
    float x, float y, unsigned width, unsigned height) const {
    if (!width || !height || !std::isfinite(x) || !std::isfinite(y)) return {};
    const auto c = camera(yaw(), pitch());
    if (std::abs(c.forward[2]) < 0.10) return {};
    const double pixel = units_per_pixel(width, height);
    const auto origin = ray_origin(c, (x + 0.5 - 0.5 * width) * pixel,
                                      (0.5 * height - y - 0.5) * pixel);
    const double t = (std::copysign(face_z, c.eye[2]) - origin[2]) / c.forward[2];
    return std::array<float, 2>{static_cast<float>(origin[0] + t * c.forward[0]),
                                static_cast<float>(origin[1] + t * c.forward[1])};
}

bool EditDemoScene::begin_drag(float x, float y, unsigned width, unsigned height) {
    end_drag();
    const auto p = pointer_on_face(x, y, width, height);
    const auto center = cut_position();
    selected_ = p && std::hypot((*p)[0] - center[0], (*p)[1] - center[1]) <= edits_[cut].params[0];
    if (selected_) drag_ = Drag{center, *p};
    return selected_;
}

bool EditDemoScene::drag_to(float x, float y, unsigned width, unsigned height) {
    if (!drag_) return false;
    const auto p = pointer_on_face(x, y, width, height);
    if (!p) return false;
    const std::array<float, 2> center{
        std::clamp(drag_->start[0] + ((*p)[0] - drag_->anchor[0]), -11.0f, 11.0f),
        std::clamp(drag_->start[1] + ((*p)[1] - drag_->anchor[1]), -6.0f, 6.0f)};
    if (center == cut_position()) return false;
    set_cut(center);
    return true;
}

void EditDemoScene::end_drag() {
    if (drag_ && cut_position() != drag_->start) history_.push_back(drag_->start);
    drag_.reset();
}

bool EditDemoScene::undo() {
    end_drag();
    if (history_.empty()) return false;
    set_cut(history_.back());
    history_.pop_back();
    return true;
}

bool EditDemoScene::chamfer() const {
    return edits_[cut].blend == sdf_engine::BlendMode::Chamfer;
}

void EditDemoScene::set_chamfer(bool enabled) {
    if (enabled) {
        edits_[cut].blend = sdf_engine::BlendMode::Chamfer;
        edits_[cut].blend_radius_k = 0.65f;
    } else {
        edits_[cut].blend = sdf_engine::BlendMode::None;
        edits_[cut].blend_radius_k = 0.0f;
    }
}

bool EditDemoScene::toggle_chamfer() {
    set_chamfer(!chamfer());
    return chamfer();
}

EditDemoScene::CameraBasis EditDemoScene::camera_basis(unsigned width, unsigned height) const {
    const double pixel = units_per_pixel(width, height);
    const auto c = camera(yaw(), pitch());
    CameraBasis b{};
    for (size_t i = 0; i < 3; ++i) {
        b.eye[i] = static_cast<float>(c.eye[i]);
        b.right[i] = static_cast<float>(c.right[i]);
        b.up[i] = static_cast<float>(c.up[i]);
        b.forward[i] = static_cast<float>(c.forward[i]);
    }
    b.proj_scale_x = static_cast<float>(0.5 * width * pixel);
    b.proj_scale_y = static_cast<float>(0.5 * height * pixel);
    return b;
}

std::vector<std::array<uint32_t, 8>> EditDemoScene::rays(unsigned width, unsigned height) const {
    const double pixel = units_per_pixel(width, height);
    const auto c = camera(yaw(), pitch());
    std::vector<std::array<uint32_t, 8>> result(size_t(width) * height);
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x) {
            const auto o = ray_origin(c, (x + 0.5 - 0.5 * width) * pixel, (0.5 * height - y - 0.5) * pixel);
            result[size_t(y) * width + x] = {word(o[0]), word(o[1]), word(o[2]),
                word(c.forward[0]), word(c.forward[1]), word(c.forward[2]), word(0), word(128)};
        }
    }
    return result;
}

std::array<uint32_t, 13> EditDemoScene::display() const {
    const auto c = camera(yaw(), pitch());
    std::array<uint32_t, 13> values{word(1)};
    size_t i = 1;
    for (auto axis : {c.eye, c.right, c.up, c.forward})
        for (double component : axis) values[i++] = word(component);
    return values;
}

std::vector<uint8_t> EditDemoScene::matcap() { return make_matcap(); }
