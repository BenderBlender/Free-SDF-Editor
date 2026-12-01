#include "oracle_scene.h"

#include <stdexcept>

namespace {

OracleEdit box(float x, float y, float z,
               float hx, float hy, float hz, OracleOp op) {
    return {{x, y, z}, OracleShape::Box, {hx, hy, hz}, op};
}

OracleEdit sphere(float x, float y, float z, float radius, OracleOp op) {
    return {{x, y, z}, OracleShape::Sphere,
            {radius, radius, radius}, op};
}

OracleEdit cylinder_z(float x, float y, float z,
                      float radius, float half_length, OracleOp op) {
    return {{x, y, z}, OracleShape::CylinderZ,
            {radius, half_length, radius}, op};
}

void add_panel_layout(std::vector<OracleEdit>& edits) {
    // Плита XY; лицевая база — плоскость со стороны -Z.
    edits.push_back(box(0.0f, 0.0f, 0.0f, 88.0f, 48.0f, 4.0f,
                        OracleOp::Union));

    // Рёбра лицевой панели и нижнее ребро жёсткости выступают над плоскостью.
    edits.push_back(box(0.0f, 43.0f, -4.15f, 76.0f, 1.5f, 0.9f,
                        OracleOp::Union));
    edits.push_back(box(0.0f, -43.0f, -4.15f, 76.0f, 1.5f, 0.9f,
                        OracleOp::Union));
    edits.push_back(box(-80.0f, 0.0f, -4.15f, 1.5f, 36.0f, 0.9f,
                        OracleOp::Union));
    edits.push_back(box(80.0f, 0.0f, -4.15f, 1.5f, 36.0f, 0.9f,
                        OracleOp::Union));
    edits.push_back(box(0.0f, -20.0f, -4.2f, 67.0f, 1.2f, 0.8f,
                        OracleOp::Union));

    // Приподнятая прямоугольная площадка, купол и круглые контактные площадки.
    edits.push_back(box(-39.0f, 12.0f, -4.55f, 25.0f, 19.0f, 1.2f,
                        OracleOp::Union));
    edits.push_back(box(-39.0f, 12.0f, -5.7f, 17.0f, 11.0f, 0.18f,
                        OracleOp::Difference));
    edits.push_back(sphere(-39.0f, 12.0f, -5.7f, 5.0f,
                           OracleOp::Union));
    edits.push_back(cylinder_z(39.0f, 16.0f, -4.2f, 15.0f, 1.3f,
                               OracleOp::Union));
    edits.push_back(cylinder_z(39.0f, 16.0f, -4.5f, 8.0f, 1.6f,
                               OracleOp::Difference));
    edits.push_back(cylinder_z(39.0f, -20.0f, -4.2f, 11.0f, 1.3f,
                               OracleOp::Union));
    edits.push_back(cylinder_z(39.0f, -20.0f, 0.0f, 3.0f, 5.2f,
                               OracleOp::Difference));

    // Глухие сферические выборки и сквозные отверстия в нижнем окне.
    edits.push_back(sphere(-48.0f, -29.0f, -5.2f, 4.2f,
                           OracleOp::Difference));
    edits.push_back(sphere(-32.0f, -29.0f, -5.2f, 4.2f,
                           OracleOp::Difference));
    edits.push_back(cylinder_z(-10.0f, 30.0f, -2.2f, 3.2f, 2.0f,
                               OracleOp::Difference));
    edits.push_back(cylinder_z(8.0f, 30.0f, 0.0f, 2.6f, 5.2f,
                               OracleOp::Difference));
    edits.push_back(cylinder_z(26.0f, 30.0f, 0.0f, 2.6f, 5.2f,
                               OracleOp::Difference));

    // Два сферических выступа и дополнительное сквозное крепёжное отверстие.
    edits.push_back(sphere(-63.0f, 30.0f, -4.5f, 4.0f,
                           OracleOp::Union));
    edits.push_back(sphere(63.0f, 30.0f, -4.5f, 4.0f,
                           OracleOp::Union));
    edits.push_back(cylinder_z(63.0f, 30.0f, 0.0f, 1.5f, 5.2f,
                               OracleOp::Difference));
}

void add_repeated_features(std::vector<OracleEdit>& edits, unsigned count) {
    const unsigned repeated = count - static_cast<unsigned>(edits.size());
    const unsigned columns = count == 1000u ? 35u : 100u;
    const unsigned rows = count == 1000u ? 28u : 100u;
    const float step_x = 160.0f / static_cast<float>(columns - 1u);
    const float step_y = 80.0f / static_cast<float>(rows - 1u);

    for (unsigned i = 0; i < repeated; ++i) {
        // Равномерная сетка покрывает всю лицевую сторону. Чередуются
        // сквозные отверстия, глухие лунки и две формы головок крепежа.
        const unsigned cell = i % (columns * rows);
        const unsigned col = cell % columns;
        const unsigned row = cell / columns;
        const float x = -80.0f + static_cast<float>(col) * step_x;
        const float y = -40.0f + static_cast<float>(row) * step_y;

        switch (i % 4u) {
        case 0:
            edits.push_back(cylinder_z(x, y, 0.0f, 0.17f, 5.0f,
                                       OracleOp::Difference));
            break;
        case 1:
            edits.push_back(cylinder_z(x, y, -4.45f, 0.22f, 0.65f,
                                       OracleOp::Union));
            break;
        case 2:
            edits.push_back(cylinder_z(x, y, -2.7f, 0.16f, 1.5f,
                                       OracleOp::Difference));
            break;
        default:
            edits.push_back(sphere(x, y, -4.45f, 0.24f,
                                   OracleOp::Union));
            break;
        }
    }
}

} // namespace

std::vector<OracleEdit> make_oracle_scene(unsigned count) {
    if (count != 1000u && count != 10000u) {
        throw std::invalid_argument("oracle scene count must be 1000 or 10000");
    }

    std::vector<OracleEdit> edits;
    edits.reserve(count);
    add_panel_layout(edits);
    add_repeated_features(edits, count);
    return edits;
}
