#pragma once

#include "oracle_scene.h"

#include <array>
#include <span>

// Возвращает первую глубину пересечения луча, идущего по +Z из z=-160.
double oracle_reference_depth(std::span<const OracleEdit> edits, double x, double y);

// Возвращает наименьший параметр t в [near_t, far_t] первого пересечения произвольного 3D-луча
// со стеком CSG-эталона (double precision) или +infinity при промахе.
double oracle_reference_ray_depth(std::span<const OracleEdit> edits,
                                  std::array<double, 3> origin,
                                  std::array<double, 3> direction,
                                  double near_t,
                                  double far_t);

// Точное значение CSG SDF (double precision, без ограничения полосой кэша) в мировой точке.
double oracle_scene_field(std::span<const OracleEdit> edits, std::array<double, 3> point);
