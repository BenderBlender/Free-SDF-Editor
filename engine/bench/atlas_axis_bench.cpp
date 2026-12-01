#include "atlas_texture_readback.h"
#include "brick_atlas_layout.h"
#include "oracle_validator.h"
#include "s4_atlas_bake_bytecode.h"
#include "s4_atlas_sample_bytecode.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <optional>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
using Index = std::array<uint32_t, 3>;
using Point = std::array<double, 3>;
using Vec = std::array<float, 3>;
using sdf_engine::BlendMode;
using sdf_engine::Edit;
using sdf_engine::Operation;
using sdf_engine::PrimitiveType;

constexpr uint32_t side = 8;
constexpr int pitch = side - 1;
constexpr int ray_side = 128;
constexpr int world_bound = pitch;
constexpr double miss = std::numeric_limits<double>::infinity();
constexpr Vec center{0.3125f, -0.4375f, 0.6875f};

struct Grid {
    explicit Grid(int level)
        : refine(level), spacing(1.f / (1 << level)), band(0.8660254037844386f * spacing),
          edge(2u << level), half_edge(static_cast<int>(edge / 2)), last_node(pitch * half_edge),
          extent{edge * side, edge * side, edge * side}, strides{1, edge, edge * edge},
          bricks(edge * edge * edge) {
        const auto count = static_cast<uint32_t>(bricks.size());
        for (uint32_t job = 0; job < count; ++job) {
            // Исходный прогон сохраняет те же слоты. На плотных сетках нечётный множитель
            // переставляет все слоты без коллизий, поскольку число слотов — степень двойки.
            const uint32_t slot = edge == 2
                ? 6 ^ ((job & 1) ? 3 : 0) ^ ((job & 2) ? 5 : 0) ^ ((job & 4) ? 7 : 0)
                : (37 * job + 17) % count;
            for (size_t axis = 0; axis < 3; ++axis) {
                bricks[job].brick[axis] = static_cast<int>(job / strides[axis] % edge) - half_edge;
                bricks[job].slot[axis] = slot / strides[axis] % edge;
            }
        }
    }

    size_t atlas_offset(uint32_t job, Index local) const {
        for (size_t axis = 0; axis < 3; ++axis) {
            local[axis] += bricks[job].slot[axis] * side;
        }
        return (static_cast<size_t>(local[2]) * extent[1] + local[1]) * extent[0] + local[0];
    }

    bool has_next_brick(uint32_t job, size_t axis) const {
        return bricks[job].brick[axis] + 1 < half_edge;
    }

    double decode(int16_t code) const {
        return std::max(-1.0, static_cast<double>(code) / 32767.0) * band;
    }

    double snorm_tolerance() const { return 0.5 * static_cast<double>(band) / 32767.0 + 2e-6; }
    size_t texel_count() const { return static_cast<size_t>(extent[0]) * extent[1] * extent[2]; }

    int refine;
    float spacing, band;
    uint32_t edge;
    int half_edge, last_node;
    Index extent, strides;
    std::vector<sdf::AtlasBrickPlacement> bricks;
};

Edit sphere() {
    Edit edit{};
    // Совпадающие концы bicapsule с равными радиусами образуют сферу.
    edit.type = PrimitiveType::Bicapsule;
    edit.params[0] = edit.params[1] = 4.3f;
    std::copy(center.begin(), center.end(), edit.transform.position);
    return edit;
}

Edit box(Vec position, Vec half, float rounding = 0, Operation op = Operation::Union) {
    Edit edit{};
    edit.type = rounding > 0 ? PrimitiveType::RoundedBox : PrimitiveType::Box;
    edit.op = op;
    std::copy(position.begin(), position.end(), edit.transform.position);
    for (size_t axis = 0; axis < 3; ++axis) edit.params[axis] = 2 * half[axis];
    edit.params[3] = rounding;
    return edit;
}

enum class Reference { Interval, RoundedBox, Chamfer };

struct Scene {
    const char* name;
    std::vector<Edit> edits;
    Reference reference = Reference::Interval;
};

std::array<Scene, 6> make_scenes() {
    constexpr Vec box_half{3.5f, 3, 2.5f};
    const Edit panel = box({}, {4.3f, 3.7f, 2.5f});
    const auto cutter = [](float width) {
        // Резец выходит за пределы панели по Y и Z, чтобы луч встречал только тело или открытую прорезь.
        return box({0.5f, 0, 0}, {width * 0.5f, 4.5f, 3.5f}, 0, Operation::Difference);
    };
    Edit z_slab = box({}, {20, 3, 2.5f}, 0, Operation::Intersect);
    z_slab.blend = BlendMode::Chamfer;
    z_slab.blend_radius_k = 0.875f;
    return {{
        {"sphere", {sphere()}},
        {"box", {box(center, box_half)}},
        {"rounded_box", {box(center, box_half, 0.875f)}, Reference::RoundedBox},
        {"slit_0_5mm", {panel, cutter(0.5f)}},
        {"slit_2mm", {panel, cutter(2.f)}},
        {"chamfer_box", {box({}, {3.5f, 20, 20}), z_slab}, Reference::Chamfer},
    }};
}

Vec box_half_extents(const Edit& edit) {
    return {edit.params[0] * 0.5f, edit.params[1] * 0.5f, edit.params[2] * 0.5f};
}

std::vector<OracleEdit> make_oracle_edits(std::span<const Edit> edits) {
    std::vector<OracleEdit> result;
    for (const Edit& edit : edits) {
        const auto& p = edit.transform.position;
        const bool is_sphere = edit.type == PrimitiveType::Bicapsule;
        const Vec size = is_sphere ? Vec{edit.params[0], 0, 0} : box_half_extents(edit);
        result.push_back({{p[0], p[1], p[2]}, is_sphere ? OracleShape::Sphere : OracleShape::Box,
                          {size[0], size[1], size[2]},
                          edit.op == Operation::Difference ? OracleOp::Difference : OracleOp::Union});
    }
    return result;
}

double rounded_box_depth(const Edit& edit, double x, double y) {
    const auto& p = edit.transform.position;
    const auto half = box_half_extents(edit);
    const double r = std::clamp(edit.params[3], 0.f, std::min({half[0], half[1], half[2]}));
    // Параметры задают внешний размер. Скругление — сумма внутреннего бокса и шара радиуса r.
    const double dx = std::max(std::abs(x - p[0]) - (half[0] - r), 0.0);
    const double dy = std::max(std::abs(y - p[1]) - (half[1] - r), 0.0);
    const double remaining = r * r - (dx * dx + dy * dy);
    if (remaining < 0) return miss;
    return p[2] - (half[2] - r + std::sqrt(remaining));
}

double chamfer_depth(const Edit& x_slab, const Edit& z_slab, double x, double y) {
    const double a = std::abs(x) - box_half_extents(x_slab)[0];
    const auto half = box_half_extents(z_slab);
    // Внутри обеих плит фаска добавляет плоскости a + b + k <= 0,
    // где b = max(|y| - hy, |z| - hz). Отступ действует и по Y, и по Z.
    const double inset = std::max(0.0, a + z_slab.blend_radius_k);
    if (a > 0 || std::abs(y) > half[1] - inset) return miss;
    return -half[2] + inset;
}

double trilinear(const Grid& grid, std::span<const int16_t> texels, uint32_t job, const Point& local) {
    Index lower{};
    Point fraction{};
    for (size_t axis = 0; axis < 3; ++axis) {
        // На верхней границе ячейка оканчивается последним текселем своего слота.
        lower[axis] = std::min(static_cast<uint32_t>(pitch - 1), static_cast<uint32_t>(local[axis]));
        fraction[axis] = local[axis] - lower[axis];
    }
    double value = 0;
    for (uint32_t z = 0; z < 2; ++z) {
        for (uint32_t y = 0; y < 2; ++y) {
            for (uint32_t x = 0; x < 2; ++x) {
                const double weight = (x ? fraction[0] : 1 - fraction[0]) *
                                      (y ? fraction[1] : 1 - fraction[1]) *
                                      (z ? fraction[2] : 1 - fraction[2]);
                const size_t offset = grid.atlas_offset(job, {lower[0] + x, lower[1] + y, lower[2] + z});
                value += weight * grid.decode(texels[offset]);
            }
        }
    }
    return value;
}

double sample_world(const Grid& grid, std::span<const int16_t> texels, const Point& point) {
    Point local{};
    uint32_t job = 0;
    for (size_t axis = 0; axis < 3; ++axis) {
        const double coordinate = point[axis] / grid.spacing;
        if (!std::isfinite(coordinate) || coordinate < -grid.last_node || coordinate > grid.last_node) {
            throw std::runtime_error("Ray sample outside the atlas fixture");
        }
        // Верхний узел принадлежит последнему брику и имеет локальную координату 7.
        const int brick = std::min(static_cast<int>(std::floor(coordinate / pitch)), grid.half_edge - 1);
        job += static_cast<uint32_t>(brick + grid.half_edge) * grid.strides[axis];
        local[axis] = coordinate - brick * pitch;
    }
    return trilinear(grid, texels, job, local);
}

std::vector<sdf::AtlasSample> make_probes(const Grid& grid) {
    std::vector<sdf::AtlasSample> probes;
    const auto job_count = static_cast<uint32_t>(grid.bricks.size());
    const uint32_t count = std::min(32u, job_count);
    // Три внутренние точки и до трёх пар на брик дают не больше 288 проб.
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t job = i * (job_count - 1) / (count - 1);
        for (const Vec& p : {Vec{2.125f, 2.5f, 2.875f}, Vec{0.5f, 1.5f, 2}, Vec{4.25f, 1.125f, 2.625f}}) {
            sdf::AtlasSample sample{{}, job};
            for (size_t axis = 0; axis < 3; ++axis) {
                sample.local[axis] = grid.bricks[job].brick[axis] >= 0 ? p[axis] : pitch - p[axis];
            }
            probes.push_back(sample);
        }
        // Выборки на общей грани должны дать одно значение с обеих сторон стыка.
        for (size_t axis = 0; axis < 3; ++axis) {
            if (!grid.has_next_brick(job, axis)) continue;
            sdf::AtlasSample sample{{}, job};
            sample.local[(axis + 1) % 3] = 3.25f;
            sample.local[(axis + 2) % 3] = 2.375f;
            sample.local[axis] = pitch;
            probes.push_back(sample);
            sample.local[axis] = 0;
            sample.job_index = job + grid.strides[axis];
            probes.push_back(sample);
        }
    }
    return probes;
}

double verify_texels(const Grid& grid, const char* scene, std::span<const int16_t> texels,
                     const sdf::BrickProgram& program) {
    double maximum = 0;
    for (uint32_t job = 0; job < grid.bricks.size(); ++job) {
        for (uint32_t z = 0; z < side; ++z) {
            for (uint32_t y = 0; y < side; ++y) {
                for (uint32_t x = 0; x < side; ++x) {
                    const Index local{x, y, z};
                    Vec world{};
                    for (size_t axis = 0; axis < 3; ++axis) {
                        const int node = grid.bricks[job].brick[axis] * pitch + static_cast<int>(local[axis]);
                        world[axis] = node * grid.spacing;
                    }
                    const double expected = program.eval_full(sdf::Vec3(world[0], world[1], world[2]));
                    const int16_t code = texels[grid.atlas_offset(job, local)];
                    const double error = std::abs(grid.decode(code) - expected);
                    if (!std::isfinite(expected) || error > grid.snorm_tolerance()) {
                        std::fprintf(stderr, "ATLAS_AXIS_TEXEL_MISMATCH scene=%s job=%u xyz=%u,%u,%u error=%.9g\n",
                                     scene, job, x, y, z, error);
                        throw std::runtime_error("Atlas texel differs from full CPU program");
                    }
                    for (size_t axis = 0; axis < 3; ++axis) {
                        if (local[axis] != pitch || !grid.has_next_brick(job, axis)) continue;
                        Index adjacent = local;
                        adjacent[axis] = 0;
                        if (code != texels[grid.atlas_offset(job + grid.strides[axis], adjacent)]) {
                            throw std::runtime_error("Shared atlas texel differs between bricks");
                        }
                    }
                    maximum = std::max(maximum, error);
                }
            }
        }
    }
    return maximum;
}

double verify_probes(const Grid& grid, const char* scene, const AtlasTextureResult& atlas,
                     std::span<const sdf::AtlasSample> probes) {
    double maximum = 0;
    for (size_t i = 0; i < probes.size(); ++i) {
        const auto& p = probes[i];
        const double expected = trilinear(grid, atlas.texels, p.job_index, {p.local[0], p.local[1], p.local[2]});
        const double actual = atlas.samples[i];
        const double error = std::abs(actual - expected);
        if (!std::isfinite(actual) || error > grid.snorm_tolerance()) {
            std::fprintf(stderr, "ATLAS_AXIS_PROBE_MISMATCH scene=%s probe=%zu job=%u actual=%.9g expected=%.9g\n",
                         scene, i, p.job_index, actual, expected);
            throw std::runtime_error("Hardware probe differs from decoded trilinear field");
        }
        maximum = std::max(maximum, error);
    }
    return maximum;
}

std::optional<double> first_atlas_depth(const Grid& grid, std::span<const int16_t> texels, double x, double y) {
    double previous = sample_world(grid, texels, {x, y, -world_bound});
    if (!std::isfinite(previous) || previous <= 0) {
        throw std::runtime_error("Axis ray must start strictly outside solid with a finite field value");
    }
    std::optional<double> first;
    for (int node = 1 - grid.last_node; node <= grid.last_node; ++node) {
        const double current = sample_world(grid, texels, {x, y, node * grid.spacing});
        if (!std::isfinite(current)) throw std::runtime_error("Non-finite atlas sample on axis ray");
        if (!first && previous > 0 && current <= 0) {
            // При фиксированных X и Y трилинейное поле линейно внутри каждой ячейки по Z.
            first = ((node - 1) + previous / (previous - current)) * grid.spacing;
        }
        previous = current;
    }
    return first;
}

void write_row(std::ostream& csv, const char* scene, double x, double y, double reference,
               std::optional<double> atlas, const char* classification, float spacing) {
    csv << scene << ',' << x << ',' << y << ',';
    if (reference != miss) csv << reference;
    csv << ',';
    if (atlas) csv << *atlas;
    csv << ',' << classification << ',';
    if (reference != miss && atlas) csv << std::abs(*atlas - reference) / spacing;
    csv << ',' << spacing << '\n';
}

bool measure_scene(const Grid& grid, const Scene& scene, BenchGpuBudget& budget,
                   std::span<const sdf::AtlasSample> probes, std::ostream* csv) {
    std::vector<sdf::BrickInstruction> source;
    const bool grouped = scene.reference == Reference::Chamfer;
    if (grouped) source.push_back({sdf::BrickInstructionKind::Begin});
    for (uint32_t i = 0; i < scene.edits.size(); ++i) source.push_back({sdf::BrickInstructionKind::Edit, i});
    if (grouped) source.push_back({sdf::BrickInstructionKind::End});
    const sdf::BrickProgram program(scene.edits, source, grid.band);
    const auto packed = sdf::pack_atlas_bake(program, grid.spacing, grid.bricks, grid.extent, probes);
    const auto constants = std::bit_cast<std::array<uint32_t, 8>>(packed.constants);
    const auto atlas = atlas_texture_readback(budget, s4_atlas_bake_bytecode, s4_atlas_sample_bytecode,
                                              packed.bytes, constants, grid.extent, packed.constants.job_count,
                                              packed.constants.sample_count);
    if (atlas.texels.size() != grid.texel_count() || atlas.samples.size() != probes.size()) {
        throw std::runtime_error("Unexpected axis atlas readback size");
    }
    const double texel_error = verify_texels(grid, scene.name, atlas.texels, program);
    const double probe_error = verify_probes(grid, scene.name, atlas, probes);
    const auto oracle_edits = scene.reference == Reference::Interval ? make_oracle_edits(scene.edits)
                                                                    : std::vector<OracleEdit>{};
    const auto reference_depth = [&](double x, double y) {
        switch (scene.reference) {
        case Reference::RoundedBox:
            return rounded_box_depth(scene.edits.front(), x, y);
        case Reference::Chamfer:
            return chamfer_depth(scene.edits[0], scene.edits[1], x, y);
        case Reference::Interval:
            return oracle_reference_depth(oracle_edits, x, y);
        }
        throw std::logic_error("Unknown axis reference");
    };
    size_t ref_hits = 0, cache_hits = 0, misses = 0, false_hits = 0;
    double max_reference_sdf = 0;
    std::vector<double> errors;
    errors.reserve(ray_side * ray_side);
    for (int row = 0; row < ray_side; ++row) {
        const double y = -6 + (row + 0.5) * 12 / ray_side;
        for (int column = 0; column < ray_side; ++column) {
            const double x = -6 + (column + 0.5) * 12 / ray_side;
            const double reference = reference_depth(x, y);
            const bool ref_hit = reference != miss;
            if (ref_hit && (!std::isfinite(reference) || reference < -world_bound || reference > world_bound)) {
                throw std::runtime_error("Reference hit outside the axis ray fixture");
            }
            if (ref_hit) {
                // Эталон независим, но перевод параметров сцены не должен незаметно
                // сравнивать разные тела: его пересечение обязано лежать на нуле SDF.
                const double distance = program.eval_full(sdf::Vec3(
                    static_cast<float>(x), static_cast<float>(y), static_cast<float>(reference)));
                if (!std::isfinite(distance) || std::abs(distance) > 2e-6) {
                    throw std::runtime_error("Independent reference hit is not on the fixture surface");
                }
                max_reference_sdf = std::max(max_reference_sdf, std::abs(distance));
            }
            const auto cached = first_atlas_depth(grid, atlas.texels, x, y);
            ref_hits += ref_hit;
            cache_hits += cached.has_value();
            const char* classification = "both_miss";
            if (ref_hit && cached) {
                errors.push_back(std::abs(*cached - reference) / grid.spacing);
                classification = "paired_hit";
            } else if (ref_hit) {
                ++misses;
                classification = "miss";
            } else if (cached) {
                ++false_hits;
                classification = "false_hit";
            }
            if (csv) write_row(*csv, scene.name, x, y, reference, cached, classification, grid.spacing);
        }
    }
    if (ref_hits == 0) throw std::runtime_error("Reference does not intersect any ray of the fixture");
    std::sort(errors.begin(), errors.end());
    const size_t paired_hits = errors.size();
    const double p99 = paired_hits ? errors[(99 * paired_hits + 99) / 100 - 1] : 0;
    const double maximum = paired_hits ? errors.back() : 0;
    const bool pass = paired_hits && misses == 0 && false_hits == 0 && p99 <= 0.5 && maximum <= 1;
    std::printf("ATLAS_AXIS scene=%s DEPTH_DIAGNOSTIC_%s rays=%d ref_hits=%zu cache_hits=%zu paired_hits=%zu "
                "misses=%zu false_hits=%zu ",
                scene.name, pass ? "PASS" : "FAIL", ray_side * ray_side, ref_hits, cache_hits, paired_hits,
                misses, false_hits);
    if (paired_hits) std::printf("p99_h=%.9g max_h=%.9g ", p99, maximum);
    else std::printf("p99_h=NA max_h=NA ");
    std::printf("texels=%zu probes=%zu max_texel_error=%.9g max_probe_error=%.9g max_reference_sdf=%.9g "
                "spacing_mm=%.9g bricks=%zu refine=%d\n", grid.texel_count(), probes.size(), texel_error,
                probe_error, max_reference_sdf, grid.spacing, grid.bricks.size(), grid.refine);
    return pass;
}

int run(BenchGpuBudget& budget, bool strict, const char* csv_path, int refine) {
    const Grid grid(refine);
    const auto probes = make_probes(grid);
    std::ofstream csv;
    if (csv_path) {
        csv.exceptions(std::ios::failbit | std::ios::badbit);
        csv.imbue(std::locale::classic());
        csv.open(csv_path);
        csv << std::setprecision(std::numeric_limits<double>::max_digits10)
            << "scene,x,y,reference_z,atlas_z,classification,error_h,spacing_mm\n";
    }
    bool depth_pass = true;
    for (const auto& scene : make_scenes()) {
        if (!measure_scene(grid, scene, budget, probes, csv_path ? &csv : nullptr)) depth_pass = false;
    }
    if (csv_path) csv.close();
    std::printf("ATLAS_AXIS DATA_PASS DEPTH_DIAGNOSTIC_%s\n", depth_pass ? "PASS" : "FAIL");
    return strict && !depth_pass ? 1 : 0;
}
} // namespace

int main(int argc, char** argv) {
    bool strict = false;
    const char* csv_path = nullptr;
    std::optional<int> refine;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--strict" && !strict) {
            strict = true;
        } else if (arg == "--csv" && !csv_path && i + 1 < argc &&
                   !std::string_view(argv[i + 1]).starts_with("--") && *argv[i + 1]) {
            csv_path = argv[++i];
        } else if (arg == "--refine" && !refine && i + 1 < argc &&
                   std::string_view(argv[i + 1]).size() == 1 && argv[i + 1][0] >= '0' && argv[i + 1][0] <= '2') {
            refine = argv[++i][0] - '0';
        } else {
            std::fprintf(stderr, "Usage: atlas_axis_bench [--strict] [--csv path] [--refine 0|1|2]\n");
            return 1;
        }
    }
    return run_guarded_bench([&](BenchGpuBudget& budget) { return run(budget, strict, csv_path, refine.value_or(0)); });
}
