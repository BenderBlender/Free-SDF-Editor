// sdf_cpu_api.h — Clean CPU API wrapping hlsl++ types
#pragma once

#include <hlsl++.h>
#include <span>
#include "sdf_primitive_type.h"
#include "sdf_operation_type.h"
#include "sdf_transform.h"

namespace sdf_engine {
struct ContourSegGPU;
}

namespace sdf {

// Thread-local scoped contour table for CPU SDF evaluation (`PrimitiveType::Contour2D`).
class ScopedContourTable {
public:
    explicit ScopedContourTable(std::span<const sdf_engine::ContourSegGPU> segs) noexcept;
    ~ScopedContourTable();
    ScopedContourTable(const ScopedContourTable&) = delete;
    ScopedContourTable& operator=(const ScopedContourTable&) = delete;
private:
    const sdf_engine::ContourSegGPU* prev_data_ = nullptr;
    uint32_t prev_count_ = 0u;
};

using Vec3 = hlslpp::float3;

// Параметры в мм по таблице S1. Неизвестный тип возвращает максимальное конечное float.
float eval_primitive(sdf_engine::PrimitiveType type, Vec3 p, const float params[8]);

// При изменении позы исходный кватернион (x, y, z, w) нормализуется один раз.
// Масштаб и его обратная величина должны быть положительными нормальными float.
sdf_engine::Transform make_transform(Vec3 position, hlslpp::float4 rotation_xyzw, float uniform_scale);
// Строит Transform по 3 мировым осям [X0..X2, Y0..Y2, Z0..Z2] (column-major базис R_cols).
// Ортонормализует оси (допускает отражения det = ±1).
sdf_engine::Transform make_transform_from_basis(Vec3 position, const float basis_xyz_9[9], float uniform_scale);
Vec3 apply_transform(Vec3 world, const sdf_engine::Transform& pose);
float eval_primitive_world(sdf_engine::PrimitiveType type, Vec3 world, const sdf_engine::Transform& pose,
                           const float params[8]);
float eval_primitive_world_edit(sdf_engine::PrimitiveType type, Vec3 world, const sdf_engine::Transform& pose,
                                const float params[8], uint32_t pad2);

// Primitives
float sphere(Vec3 p, float r);
float box(Vec3 p, Vec3 b);
float rounded_box(Vec3 p, Vec3 half_extents, float rounding);
float cylinder(Vec3 p, float r, float h);
float rounded_cylinder(Vec3 p, float radius, float half_height, float rounding);
float round_cone(Vec3 p, Vec3 a, Vec3 b, float radius_a, float radius_b);
float torus(Vec3 p, Vec3 t); // t.x = major radius, t.y = minor radius
// Звено лежит в XY, прямые участки параллельны Y. Все размеры неотрицательны.
float link(Vec3 p, float half_straight, float bend_radius, float tube_radius);
// Апофема — расстояние от оси Z до боковой грани. Верхняя сторона сечения лежит на y = apothem.
float hex_prism_z(Vec3 p, float apothem, float half_height);
// Внешний радиус и половина толщины монеты. Радиус скругления равен меньшему габариту.
float coin_z(Vec3 p, float outer_radius, float half_height);
// Сечение XY вытянуто вдоль X. Если полудлина меньше радиуса, сечение круглое.
float stretched_cylinder_z(Vec3 p, float half_length, float radius, float half_height);
// Радиусы исходных торцов при z = ±half_height. Скругление вписано в профиль.
float rounded_frustum_z(Vec3 p, float half_height, float radius_bottom, float radius_top, float rounding);
// Центры сфер находятся в z = 0 и z = span. Размеры и расстояние между центрами неотрицательны.
float bicapsule_z(Vec3 p, float radius_a, float radius_b, float span);
// Полуоси эллипсоида в локальной системе координат (половины полных размеров).
float ellipsoid(Vec3 p, Vec3 radii);
// Эллиптический цилиндр вдоль оси Z: полуоси сечения XY, половина высоты и внешнее/вписанное скругление.
float elliptic_cylinder_z(Vec3 p, float rx, float ry, float half_height, float rounding);
// Выпуклая трапецеидальная/треугольная призма по оси Z: нижнее полуоснование bx, верхняя полуширина tw, сдвиг верха tx,
// полувысота трапеции hy, половина глубины по Z hz и внешний радиус скругления rounding.
float tri_quad_prism_z(Vec3 p, float bx, float tw, float tx, float hy, float hz, float rounding);
// Симметричный ромб/дельтоид (kite) по оси Z с полуосями rx, hy, hz, смещением пояса y_mid и вписанным скруглением.
float rhombus_z(Vec3 p, float rx, float hy, float hz, float y_mid, float rounding);
// Прямой/конический/гофрированный сегмент трубки вдоль Z [-half_len, +half_len].
float tube_seg(Vec3 p, float half_len, float r0, float r1, float aspect,
               float rib_period, float rib_amp, float s_start, float packed_flags);
// Тороидальная G1-дуга трубки в XZ (bend_radius, half_angle_rad, r0, r1, aspect, rib_period, rib_amp, flags_phase).
float tube_arc(Vec3 p, float bend_radius, float half_angle_rad, float r0, float r1, float aspect,
               float rib_period, float rib_amp, float flags_phase);

// Operations
float apply_operation(sdf_engine::Operation op, sdf_engine::BlendMode blend, float accumulated,
                      float operand, float strength_mm);
float union_smooth(float d1, float d2, float k);
float intersect_smooth(float d1, float d2, float k);
float subtract_smooth(float d1, float d2, float k);

} // namespace sdf
