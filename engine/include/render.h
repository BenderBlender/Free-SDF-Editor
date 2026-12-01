#pragma once

#include "brick_atlas_layout.h"
#include <cstddef>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace sdf {

inline constexpr uint32_t render_missing_job = UINT32_MAX;
enum class RenderBrickSign : uint32_t { MayContainRoot, StrictPositive, StrictNegative };

struct RenderBrickSummary {
    int16_t minimum;
    int16_t maximum;
    RenderBrickSign sign;
};

class CertifiedRenderScene;

// Подготовка одного resident-уровня. Здесь ещё нет камеры или кадрового renderer.
// Собственные bytes сохраняют ABI печи; Missing не означает пустое пространство.
class ResidentRenderScene {
public:
    static ResidentRenderScene prepare(const BrickProgram& program, float spacing,
        std::span<const AtlasBrickPlacement> placements, std::array<uint32_t, 3> extent,
        std::span<const AtlasSample> samples = {});

    const PackedAtlasBake& bake() const;
    std::span<const AtlasBakeJob> jobs() const;
    std::span<const uint32_t> lookup_table() const;
    std::array<int32_t, 3> first_brick() const;
    std::array<uint32_t, 3> grid_extent() const;
    std::array<uint32_t, 3> atlas_extent() const;
    std::array<float, 3> world_lower() const;
    std::array<float, 3> world_upper() const;
    uint64_t atlas_texel_count() const;
    uint32_t lookup(std::array<int32_t, 3> brick) const;
    size_t physical_offset(uint32_t job, std::array<uint32_t, 3> local) const;

    // Вызывающий обязан связать readback с BAKE именно этого объекта. Проверка
    // layout/raw не доказывает происхождение данных или их ошибку против SDF.
    // Коды копируются: последующая запись в буфер readback не меняет сертификат.
    CertifiedRenderScene certify(std::span<const int16_t> raw_atlas) const;

private:
    struct Data;
    explicit ResidentRenderScene(std::shared_ptr<const Data> data) : data_(std::move(data)) {}
    const Data& data() const;
    std::shared_ptr<const Data> data_;
    friend class CertifiedRenderScene;
};

// Сертификат конкретного неизменяемого снимка кэша. До certify у prepared scene
// вообще нет sign summaries: CPU предположение не разрешает пропуск кирпича.
class CertifiedRenderScene {
public:
    std::span<const int16_t> raw_atlas() const { return raw_; }
    std::span<const RenderBrickSummary> summaries() const { return summaries_; }
    bool belongs_to(const ResidentRenderScene& scene) const;
    ResidentRenderScene scene() const;
    uint64_t shared_node_pairs() const { return shared_pairs_; }
    uint64_t unused_nodes() const { return unused_nodes_; }

private:
    CertifiedRenderScene(std::shared_ptr<const ResidentRenderScene::Data> data,
        std::vector<int16_t> raw, std::vector<RenderBrickSummary> summaries,
        uint64_t shared_pairs, uint64_t unused_nodes)
        : data_(std::move(data)), raw_(std::move(raw)), summaries_(std::move(summaries)),
          shared_pairs_(shared_pairs), unused_nodes_(unused_nodes) {}
    std::shared_ptr<const ResidentRenderScene::Data> data_;
    std::vector<int16_t> raw_;
    std::vector<RenderBrickSummary> summaries_;
    uint64_t shared_pairs_;
    uint64_t unused_nodes_;
    friend class ResidentRenderScene;
};

// Неизменяемый metadata prefix привязан к собственной копии сертификата:
// передача pack не позволяет случайно спарить чужие bytes с другим atlas.
class PackedCameraScene {
public:
    const CertifiedRenderScene& snapshot() const noexcept { return snapshot_; }
    std::span<const std::byte> bytes() const noexcept { return bytes_; }

private:
    PackedCameraScene(CertifiedRenderScene snapshot, std::vector<std::byte> bytes)
        : snapshot_(std::move(snapshot)), bytes_(std::move(bytes)) {}

    CertifiedRenderScene snapshot_;
    std::vector<std::byte> bytes_;

    friend PackedCameraScene pack_camera_scene(const CertifiedRenderScene& scene);
};

PackedCameraScene pack_camera_scene(const CertifiedRenderScene& scene);

}
