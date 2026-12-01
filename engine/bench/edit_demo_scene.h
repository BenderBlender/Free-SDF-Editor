#pragma once

#include "render.h"
#include "sdf_types.h"

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

class AtlasTextureContext;
class BenchGpuBudget;
namespace sdf { class PackedCameraScene; }

class EditDemoScene {
public:
    EditDemoScene();
    float yaw() const;
    float pitch() const;
    void orbit(int dx, int dy);
    bool selected() const { return selected_; }
    std::array<float, 2> cut_position() const;
    std::array<float, 2> project_on_face(float x, float y, unsigned width, unsigned height) const;
    bool begin_drag(float x, float y, unsigned width, unsigned height);
    bool drag_to(float x, float y, unsigned width, unsigned height);
    void end_drag();
    bool undo();

    sdf::ResidentRenderScene prepare_resident() const;
    sdf::PackedCameraScene bake(BenchGpuBudget& budget, AtlasTextureContext& context) const;
    struct CameraBasis {
        std::array<float, 3> eye, right, up, forward;
        float proj_scale_x = 1.0f;
        float proj_scale_y = 1.0f;
    };
    bool chamfer() const;
    void set_chamfer(bool enabled);
    bool toggle_chamfer();
    std::span<const sdf_engine::Edit> edits() const { return edits_; }
    CameraBasis camera_basis(unsigned width, unsigned height) const;
    std::vector<std::array<uint32_t, 8>> rays(unsigned width, unsigned height) const;
    std::array<uint32_t, 13> display() const;
    static std::vector<uint8_t> matcap();

private:
    struct Drag { std::array<float, 2> start, anchor; };
    std::vector<sdf_engine::Edit> edits_;
    std::vector<std::array<float, 2>> history_;
    std::optional<Drag> drag_;
    bool selected_ = false;
    int yaw_ticks_ = 30, pitch_ticks_ = 65;

    void set_cut(std::array<float, 2> pos);
    std::optional<std::array<float, 2>> pointer_on_face(float x, float y,
                                                       unsigned width, unsigned height) const;
};
