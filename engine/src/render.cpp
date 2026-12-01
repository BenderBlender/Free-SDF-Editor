#include "render.h"
#include "../shaders/camera_render_layout.hlsli"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <set>
#include <stdexcept>

namespace sdf {
namespace {
using Index = std::array<uint32_t, 3>;
using Brick = std::array<int32_t, 3>;
constexpr int16_t sentinel = std::numeric_limits<int16_t>::min();

static_assert(sizeof(uint32_t) == 4);
static_assert(camera_render_scene_words * sizeof(uint32_t) == camera_render_scene_bytes);
static_assert(sizeof(AtlasBakeJob) == camera_render_job_bytes);
static_assert(offsetof(AtlasBakeJob, program_offset) == 12 &&
              offsetof(AtlasBakeJob, atlas_base) == 16 && offsetof(AtlasBakeJob, program_count) == 28);

size_t checked_add(size_t a, size_t b, const char* message) {
    if (b > std::numeric_limits<size_t>::max() - a) throw std::length_error(message);
    return a + b;
}

size_t checked_multiply(size_t a, size_t b, const char* message) {
    if (a != 0 && b > std::numeric_limits<size_t>::max() / a) throw std::length_error(message);
    return a * b;
}

void store_u32_le(std::vector<std::byte>& bytes, size_t offset, uint32_t value) {
    if (offset > bytes.size() || bytes.size() - offset < sizeof(value))
        throw std::logic_error("Packed camera scene write exceeds metadata prefix");
    for (size_t i = 0; i < sizeof(value); ++i)
        bytes[offset + i] = std::byte((value >> (8 * i)) & 0xffu);
}

void store_i32_le(std::vector<std::byte>& bytes, size_t offset, int32_t value) {
    // Unsigned conversion is modulo 2^32, yielding the wire two's-complement word.
    store_u32_le(bytes, offset, static_cast<uint32_t>(value));
}

void store_header_word(std::vector<std::byte>& bytes, uint32_t word, uint32_t value) {
    store_u32_le(bytes, size_t(word) * sizeof(uint32_t), value);
}

void store_header_i32(std::vector<std::byte>& bytes, uint32_t word, int32_t value) {
    store_i32_le(bytes, size_t(word) * sizeof(uint32_t), value);
}

uint64_t product(Index dimensions, uint64_t limit) {
    uint64_t result = 1;
    for (uint32_t n : dimensions) {
        if (n == 0) return 0;
        if (result > limit / n) throw std::length_error("Render scene dimensions exceed address range");
        result *= n;
    }
    return result;
}

size_t linear(Index p, Index extent) {
    return (size_t(p[2]) * extent[1] + p[1]) * extent[0] + p[0];
}

Index xyz(size_t offset, Index extent) {
    return {uint32_t(offset % extent[0]), uint32_t(offset / extent[0] % extent[1]),
            uint32_t(offset / (size_t(extent[0]) * extent[1]))};
}

size_t node_offset(const AtlasBakeJob& job, Index p, Index extent) {
    for (size_t axis = 0; axis < 3; ++axis) p[axis] += job.atlas_base[axis];
    return linear(p, extent);
}
}

struct ResidentRenderScene::Data {
    PackedAtlasBake bake;
    std::vector<AtlasBakeJob> jobs;
    std::vector<uint32_t> lookup;
    std::vector<uint32_t> slot_owner;
    Brick first{};
    Index grid{}, extent{}, slot_grid{};
    std::array<float, 3> lower{}, upper{};
    uint64_t texels = 0;
};

const ResidentRenderScene::Data& ResidentRenderScene::data() const {
    if (!data_) throw std::logic_error("Moved-from render scene");
    return *data_;
}

ResidentRenderScene ResidentRenderScene::prepare(const BrickProgram& program, float spacing,
    std::span<const AtlasBrickPlacement> placements, Index extent, std::span<const AtlasSample> samples) {
    if (placements.size() > UINT32_MAX / sizeof(AtlasBakeJob))
        throw std::length_error("Render job table exceeds shader address range");
    auto out = std::make_shared<Data>();
    // Большой разреженный bounding grid отклоняется до выделения dense lookup.
    // Это предел 32-bit ByteAddress view, а не доказательство пустоты пропусков.
    std::set<Brick> logical;
    Brick last{};
    if (!placements.empty()) out->first = last = placements.front().brick;
    for (const auto& p : placements) {
        if (!logical.insert(p.brick).second) throw std::invalid_argument("Duplicate logical render brick");
        for (size_t axis = 0; axis < 3; ++axis) {
            out->first[axis] = std::min(out->first[axis], p.brick[axis]);
            last[axis] = std::max(last[axis], p.brick[axis]);
        }
    }
    if (!placements.empty()) {
        for (size_t axis = 0; axis < 3; ++axis) {
            const uint64_t n = uint64_t(int64_t(last[axis]) - out->first[axis]) + 1;
            if (n > UINT32_MAX) throw std::length_error("Render brick axis exceeds address range");
            out->grid[axis] = uint32_t(n);
        }
    }
    const size_t lookup_count = size_t(product(out->grid, UINT32_MAX / sizeof(uint32_t)));
    // Существующий pack проверяет physical slots, lattice, finite world samples
    // и все BAKE размеры. Metadata добавляется отдельно, bytes не дополняются.
    out->bake = pack_atlas_bake(program, spacing, placements, extent, samples);
    out->extent = extent;
    out->texels = product(extent, std::numeric_limits<size_t>::max() / sizeof(int16_t));
    for (size_t axis = 0; axis < 3; ++axis) out->slot_grid[axis] = extent[axis] / 8;
    out->slot_owner.assign(size_t(product(out->slot_grid, std::numeric_limits<size_t>::max() / sizeof(uint32_t))),
                           render_missing_job);
    out->lookup.assign(lookup_count, render_missing_job);
    out->jobs.resize(placements.size());
    const size_t offset = out->bake.constants.job_offset;
    const size_t bytes = out->jobs.size() * sizeof(AtlasBakeJob);
    if (offset > out->bake.bytes.size() || bytes > out->bake.bytes.size() - offset)
        throw std::logic_error("Packed BAKE job range is inconsistent");
    if (bytes) std::memcpy(out->jobs.data(), out->bake.bytes.data() + offset, bytes);
    for (size_t job = 0; job < placements.size(); ++job) {
        Index p{};
        for (size_t axis = 0; axis < 3; ++axis)
            p[axis] = uint32_t(int64_t(placements[job].brick[axis]) - out->first[axis]);
        out->lookup[linear(p, out->grid)] = uint32_t(job);
        out->slot_owner[linear(placements[job].slot, out->slot_grid)] = uint32_t(job);
    }
    if (!placements.empty()) {
        for (size_t axis = 0; axis < 3; ++axis) {
            // Точно тот же порядок float conversion и multiplication, что S4.
            out->lower[axis] = float(int64_t(out->first[axis]) * 7) * spacing;
            out->upper[axis] = float(int64_t(last[axis]) * 7 + 7) * spacing;
        }
    }
    return ResidentRenderScene(std::move(out));
}

const PackedAtlasBake& ResidentRenderScene::bake() const { return data().bake; }
std::span<const AtlasBakeJob> ResidentRenderScene::jobs() const { return data().jobs; }
std::span<const uint32_t> ResidentRenderScene::lookup_table() const { return data().lookup; }
Brick ResidentRenderScene::first_brick() const { return data().first; }
Index ResidentRenderScene::grid_extent() const { return data().grid; }
Index ResidentRenderScene::atlas_extent() const { return data().extent; }
std::array<float, 3> ResidentRenderScene::world_lower() const { return data().lower; }
std::array<float, 3> ResidentRenderScene::world_upper() const { return data().upper; }
uint64_t ResidentRenderScene::atlas_texel_count() const { return data().texels; }

uint32_t ResidentRenderScene::lookup(Brick brick) const {
    const auto& d = data();
    Index p{};
    for (size_t axis = 0; axis < 3; ++axis) {
        const int64_t relative = int64_t(brick[axis]) - d.first[axis];
        if (relative < 0 || uint64_t(relative) >= d.grid[axis]) return render_missing_job;
        p[axis] = uint32_t(relative);
    }
    return d.lookup[linear(p, d.grid)];
}

size_t ResidentRenderScene::physical_offset(uint32_t job, Index local) const {
    const auto& d = data();
    if (job >= d.jobs.size()) throw std::out_of_range("Unknown render job");
    for (uint32_t p : local) if (p >= 8) throw std::out_of_range("Render node outside brick");
    return node_offset(d.jobs[job], local, d.extent);
}

CertifiedRenderScene ResidentRenderScene::certify(std::span<const int16_t> raw_atlas) const {
    const auto& d = data();
    if (raw_atlas.size() != d.texels) throw std::invalid_argument("Render raw atlas size mismatch");
    // Копия предшествует проверке: сертификат относится к этим собственным
    // данным, а не к буферу, который вызывающий сможет позднее перезаписать.
    std::vector<int16_t> raw(raw_atlas.begin(), raw_atlas.end());
    std::vector<RenderBrickSummary> summaries;
    summaries.reserve(d.jobs.size());
    for (const auto& job : d.jobs) {
        int16_t minimum = 32767, maximum = -32767;
        for (uint32_t z = 0; z < 8; ++z)
            for (uint32_t y = 0; y < 8; ++y)
                for (uint32_t x = 0; x < 8; ++x) {
                    const int16_t code = raw[node_offset(job, {x, y, z}, d.extent)];
                    if (code == sentinel) throw std::invalid_argument("Unwritten occupied render node");
                    minimum = std::min(minimum, code);
                    maximum = std::max(maximum, code);
                }
        const auto sign = minimum > 0 ? RenderBrickSign::StrictPositive :
            maximum < 0 ? RenderBrickSign::StrictNegative : RenderBrickSign::MayContainRoot;
        summaries.push_back({minimum, maximum, sign});
    }
    uint64_t unused = 0;
    for (size_t slot = 0; slot < d.slot_owner.size(); ++slot) {
        if (d.slot_owner[slot] != render_missing_job) continue;
        AtlasBakeJob empty{};
        const auto p = xyz(slot, d.slot_grid);
        for (size_t axis = 0; axis < 3; ++axis) empty.atlas_base[axis] = 8 * p[axis];
        for (uint32_t z = 0; z < 8; ++z)
            for (uint32_t y = 0; y < 8; ++y)
                for (uint32_t x = 0; x < 8; ++x) {
                    if (raw[node_offset(empty, {x, y, z}, d.extent)] != sentinel)
                        throw std::invalid_argument("Written unused render atlas node");
                    ++unused;
                }
    }
    uint64_t pairs = 0;
    for (const auto& job : d.jobs) {
        const Brick brick{job.lattice_base[0] / 7, job.lattice_base[1] / 7, job.lattice_base[2] / 7};
        // Только face-соседей недостаточно: при sparse hole могут существовать
        // лишь два кирпича с общей кромкой/вершиной. Проверяем все 13 парных направлений.
        for (int dz = -1; dz <= 1; ++dz)
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    if (!(dz > 0 || (dz == 0 && dy > 0) || (dz == 0 && dy == 0 && dx > 0))) continue;
                    const std::array<int, 3> delta{dx, dy, dz};
                    Brick neighbor{};
                    for (size_t axis = 0; axis < 3; ++axis) neighbor[axis] = brick[axis] + delta[axis];
                    const uint32_t other = lookup(neighbor);
                    if (other == render_missing_job) continue;
                    Index first{}, end{};
                    for (size_t axis = 0; axis < 3; ++axis) {
                        first[axis] = delta[axis] > 0 ? 7 : 0;
                        end[axis] = delta[axis] < 0 ? 1 : 8;
                    }
                    for (uint32_t z = first[2]; z < end[2]; ++z)
                        for (uint32_t y = first[1]; y < end[1]; ++y)
                            for (uint32_t x = first[0]; x < end[0]; ++x) {
                                Index p{x, y, z}, q{};
                                for (size_t axis = 0; axis < 3; ++axis)
                                    q[axis] = uint32_t(int(p[axis]) - 7 * delta[axis]);
                                if (raw[node_offset(job, p, d.extent)] != raw[node_offset(d.jobs[other], q, d.extent)])
                                    throw std::invalid_argument("Inconsistent shared render node");
                                ++pairs;
                            }
                }
    }
    return CertifiedRenderScene(data_, std::move(raw), std::move(summaries), pairs, unused);
}

PackedCameraScene pack_camera_scene(const CertifiedRenderScene& source) {
    // Байты и raw snapshot строятся из одного локального сертификата: замена
    // исходного объекта после упаковки не должна перепривязать metadata к иному atlas.
    CertifiedRenderScene snapshot = source;
    const ResidentRenderScene resident = snapshot.scene();
    const auto jobs = resident.jobs();
    const auto lookup = resident.lookup_table();
    const auto summaries = snapshot.summaries();
    const auto first = resident.first_brick();
    const auto grid = resident.grid_extent();
    const auto atlas = resident.atlas_extent();

    if (jobs.size() != summaries.size())
        throw std::logic_error("Certified render jobs and summaries differ in count");
    if (jobs.size() > UINT32_MAX || lookup.size() > UINT32_MAX)
        throw std::length_error("Packed camera scene count exceeds uint32");
    if (!jobs.empty() && (grid[0] == 0 || grid[1] == 0 || grid[2] == 0))
        throw std::logic_error("Non-empty camera scene has an empty logical grid");
    const uint64_t expected_lookup = product(grid, UINT32_MAX);
    if (expected_lookup != lookup.size())
        throw std::logic_error("Certified render lookup count does not match brick grid");
    const uint64_t atlas_texels = product(atlas, std::numeric_limits<size_t>::max() / sizeof(int16_t));
    if (atlas_texels != snapshot.raw_atlas().size())
        throw std::logic_error("Certified raw atlas length does not match physical extent");
    for (uint32_t job : lookup)
        if (job != render_missing_job && job >= jobs.size())
            throw std::logic_error("Certified render lookup references an unknown job");

    // Таблицы следуют за 128-byte header без межтабличных padding областей.
    const size_t jobs_offset = camera_render_scene_bytes;
    const size_t jobs_bytes = checked_multiply(jobs.size(), camera_render_job_bytes,
                                                "Camera scene job table size overflow");
    const size_t lookup_offset = checked_add(jobs_offset, jobs_bytes,
                                              "Camera scene lookup offset overflow");
    const size_t lookup_bytes = checked_multiply(lookup.size(), sizeof(uint32_t),
                                                  "Camera scene lookup table size overflow");
    const size_t summaries_offset = checked_add(lookup_offset, lookup_bytes,
                                                 "Camera scene summary offset overflow");
    const size_t summaries_bytes = checked_multiply(summaries.size(), camera_render_summary_bytes,
                                                     "Camera scene summary table size overflow");
    const size_t scene_bytes = checked_add(summaries_offset, summaries_bytes,
                                            "Camera scene metadata size overflow");
    if (scene_bytes > camera_render_input_cap || scene_bytes > UINT32_MAX)
        throw std::length_error("Camera scene metadata exceeds the 4 MiB input cap");

    std::array<int32_t, 3> lattice_lower{}, lattice_upper{};
    if (!jobs.empty()) {
        for (size_t axis = 0; axis < 3; ++axis) {
            const int64_t first_brick = first[axis];
            const int64_t end_brick = first_brick + int64_t(grid[axis]);
            const int64_t lower = first_brick * 7;
            const int64_t upper = end_brick * 7;
            if (lower < INT32_MIN || lower > INT32_MAX || upper < INT32_MIN || upper > INT32_MAX)
                throw std::length_error("Camera scene lattice bounds exceed int32");
            lattice_lower[axis] = int32_t(lower);
            lattice_upper[axis] = int32_t(upper);
        }
    }

    // Нулевой буфер фиксирует reserved words и не раскрывает padding нативных структур.
    std::vector<std::byte> bytes(scene_bytes, std::byte{0});
    store_header_word(bytes, camera_scene_off_magic, camera_render_scene_magic);
    store_header_word(bytes, camera_scene_off_version, camera_render_scene_version);
    store_header_word(bytes, camera_scene_off_bytes, uint32_t(scene_bytes));
    store_header_word(bytes, camera_scene_off_job_count, uint32_t(jobs.size()));
    store_header_word(bytes, camera_scene_off_lookup_count, uint32_t(lookup.size()));
    store_header_word(bytes, camera_scene_off_jobs, uint32_t(jobs_offset));
    store_header_word(bytes, camera_scene_off_lookup, uint32_t(lookup_offset));
    store_header_word(bytes, camera_scene_off_summaries, uint32_t(summaries_offset));
    for (size_t axis = 0; axis < 3; ++axis) {
        store_header_i32(bytes, camera_scene_off_first_brick + uint32_t(axis), first[axis]);
        store_header_word(bytes, camera_scene_off_grid_extent + uint32_t(axis), grid[axis]);
        store_header_i32(bytes, camera_scene_off_lower + uint32_t(axis), lattice_lower[axis]);
        store_header_i32(bytes, camera_scene_off_upper + uint32_t(axis), lattice_upper[axis]);
        store_header_word(bytes, camera_scene_off_atlas_extent + uint32_t(axis), atlas[axis]);
    }

    for (size_t i = 0; i < jobs.size(); ++i) {
        const auto& job = jobs[i];
        const size_t offset = jobs_offset + i * camera_render_job_bytes;
        // Именованный wire-порядок совпадает с 32-byte AtlasBakeJob ABI без struct copy.
        for (size_t axis = 0; axis < 3; ++axis)
            store_i32_le(bytes, offset + axis * sizeof(uint32_t), job.lattice_base[axis]);
        store_u32_le(bytes, offset + 3 * sizeof(uint32_t), job.program_offset);
        for (size_t axis = 0; axis < 3; ++axis)
            store_u32_le(bytes, offset + (4 + axis) * sizeof(uint32_t), job.atlas_base[axis]);
        store_u32_le(bytes, offset + 7 * sizeof(uint32_t), job.program_count);

        const auto& summary = summaries[i];
        if (summary.minimum > summary.maximum || summary.minimum == sentinel || summary.maximum == sentinel)
            throw std::logic_error("Certified render summary has invalid raw range");
        const RenderBrickSign expected_sign = summary.minimum > 0 ? RenderBrickSign::StrictPositive :
            summary.maximum < 0 ? RenderBrickSign::StrictNegative : RenderBrickSign::MayContainRoot;
        if (summary.sign != expected_sign)
            throw std::logic_error("Certified render summary sign does not match raw bounds");
        const size_t summary_offset = summaries_offset + i * camera_render_summary_bytes;
        store_i32_le(bytes, summary_offset, int32_t(summary.minimum));
        store_i32_le(bytes, summary_offset + sizeof(uint32_t), int32_t(summary.maximum));
        store_u32_le(bytes, summary_offset + 2 * sizeof(uint32_t), uint32_t(summary.sign));
    }
    for (size_t i = 0; i < lookup.size(); ++i)
        store_u32_le(bytes, lookup_offset + i * sizeof(uint32_t), lookup[i]);

    return PackedCameraScene(std::move(snapshot), std::move(bytes));
}

bool CertifiedRenderScene::belongs_to(const ResidentRenderScene& scene) const {
    return data_ && data_ == scene.data_;
}

ResidentRenderScene CertifiedRenderScene::scene() const {
    if (!data_) throw std::logic_error("Moved-from certified render scene");
    return ResidentRenderScene(data_);
}
}
