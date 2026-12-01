#include "brick_program.h"

#include <array>
#include <cmath>
#include <cstdio>

int main() {
    using namespace sdf_engine;
    Edit x_slab{};
    x_slab.type = PrimitiveType::Box;
    x_slab.params[0] = 7;
    x_slab.params[1] = 40;
    x_slab.params[2] = 40;
    Edit z_slab{};
    z_slab.type = PrimitiveType::Box;
    z_slab.op = Operation::Intersect;
    z_slab.blend = BlendMode::Chamfer;
    z_slab.blend_radius_k = 0.875f;
    z_slab.params[0] = 40;
    z_slab.params[1] = 40;
    z_slab.params[2] = 5;
    const std::array edits{x_slab, z_slab};
    using Kind = sdf::BrickInstructionKind;
    const std::array program{
        sdf::BrickInstruction{Kind::Begin},
        sdf::BrickInstruction{Kind::Edit, 0},
        sdf::BrickInstruction{Kind::Edit, 1},
        sdf::BrickInstruction{Kind::End},
    };
    // В центре передней плоскости расстояния до двух тел равны -3.5 и 0.
    // Их разность больше ширины фаски: аналитически эта плоскость остаётся на z=-2.5.
    // Сравнение CPU/GPU между собой не ловит одинаковую ошибку обоих вычислителей.
    const sdf::Vec3 point{0, 0, -2.5f};
    int failures = 0;
    for (float spacing : {1.f, 0.5f, 0.25f}) {
        const float band = 0.8660254037844386f * spacing;
        const sdf::BrickProgram evaluator(edits, program, band);
        const float actual = evaluator.eval_full(point);
        const bool pass = std::isfinite(actual) && std::abs(actual) <= 1e-6f;
        failures += !pass;
        std::printf("CHAMFER_BAND_%s spacing_mm=%.9g band_mm=%.9g expected_mm=0 actual_mm=%.9g\n",
                    pass ? "PASS" : "FAIL", spacing, band, actual);
    }
    return failures ? 1 : 0;
}
