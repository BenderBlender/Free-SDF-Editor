#pragma once

#include "render.h"
#include "sdf_bounds.h"

#include <cstdint>
#include <optional>
#include <vector>

namespace sdf {

// Вычисляет консервативную область влияния одной правки с запасом на её собственный k (W = 0).
// Возвращает std::nullopt, если геометрия или ортонормированный масштаб не позволяют ограниченную рамку.
std::optional<Bounds3> edit_influence_bounds0(const sdf_engine::Edit& edit);

// Коалесцирующий трекер грязных ограничивающих объёмов сцены (DirtyBounds, S6.2).
// При добавлении пересекающихся/близких боксов объединяет их, а при потере границ
// (например, бесконечная/вырожденная правка или Intersect на неограниченной группе) переходит в full_dirty.
class DirtyRegion {
public:
    static constexpr size_t max_coalesced_boxes = 64;

    void clear() noexcept;
    void mark_full_dirty() noexcept;
    void add_box(const Bounds3& box);

    // Регистрирует изменение правки: добавляет старую и новую консервативные рамки влияния,
    // а для Intersect или вырожденных/бесконечных границ расширяет область до родительской группы или всей сцены.
    void add_edit_change(const std::optional<Bounds3>& old_bounds,
                         const std::optional<Bounds3>& new_bounds,
                         bool involves_intersect = false,
                         const std::optional<Bounds3>& parent_group_bounds = std::nullopt);

    bool empty() const noexcept { return !full_dirty_ && boxes_.empty(); }
    bool full_dirty() const noexcept { return full_dirty_; }
    const std::vector<Bounds3>& boxes() const noexcept { return boxes_; }

    // Доля объёма domain_bounds, покрытая грязными боксами (сжата к [0, 1]).
    // Если область пуста или не имеет положительного объёма, возвращает 1.0f при !empty().
    float dirty_volume_ratio(const Bounds3& domain_bounds) const noexcept;

private:
    bool full_dirty_ = false;
    std::vector<Bounds3> boxes_;
};

} // namespace sdf
