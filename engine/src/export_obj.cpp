#include "export_obj.h"

#include "sdf_bounds.h"
#include "sdf_cpu_api.h"

#include <Eigen/Dense>
#include <Eigen/SVD>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <thread>
#include <unordered_map>
#include <vector>

namespace sdf_engine {
namespace {

using Clock = std::chrono::steady_clock;

double elapsed_ms(Clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

constexpr unsigned kMaxGroupDepth = 8;
constexpr uint32_t kBlockDim = 8u;
constexpr uint32_t kCornerDim = 9u;
constexpr uint32_t kMacroBlocksPerAxis = 4u; // 32x32x32 cells per macro-block
constexpr uint32_t kMacroCellsPerAxis = kBlockDim * kMacroBlocksPerAxis;

float eval_dc_raw(std::span<const Edit> edits,
                  std::span<const sdf::BrickInstruction> instructions,
                  float eval_band,
                  const sdf::Vec3& point) {
    const float seed = std::max(1.0e20f, eval_band);
    std::array<float, kMaxGroupDepth + 1> fields{};
    unsigned depth = 0u;
    fields[0] = seed;

    for (const auto& ins : instructions) {
        switch (ins.kind) {
        case sdf::BrickInstructionKind::Begin:
            if (depth < kMaxGroupDepth) {
                fields[++depth] = seed;
            }
            break;
        case sdf::BrickInstructionKind::Edit: {
            const auto& edit = edits[ins.edit_index];
            const float operand = sdf::eval_primitive_world_edit(edit.type, point, edit.transform, edit.params, edit._pad[2]);
            fields[depth] = sdf::apply_operation(edit.op, edit.blend, fields[depth], operand, edit.blend_radius_k);
            break;
        }
        case sdf::BrickInstructionKind::End: {
            if (depth > 0u) {
                const float operand = fields[depth--];
                fields[depth] = sdf::apply_operation(ins.op, ins.blend, fields[depth], operand, ins.k);
            }
            break;
        }
        case sdf::BrickInstructionKind::ResetToPositiveBand:
            if (depth > 0u) {
                fields[depth] = seed;
            }
            break;
        }
    }
    return fields[0];
}

sdf::Vec3 grid_corner_pos(const std::array<double, 3>& origin, double h, int64_t gx, int64_t gy, int64_t gz) {
    return sdf::Vec3(
        static_cast<float>(origin[0] + static_cast<double>(gx) * h),
        static_cast<float>(origin[1] + static_cast<double>(gy) * h),
        static_cast<float>(origin[2] + static_cast<double>(gz) * h));
}

std::array<float, 3> compute_normal_dc(std::span<const Edit> edits,
                                       std::span<const sdf::BrickInstruction> sel,
                                       float eval_band,
                                       const std::array<float, 3>& p,
                                       float eps) {
    const float fx1 = eval_dc_raw(edits, sel, eval_band, sdf::Vec3(p[0] + eps, p[1], p[2]));
    const float fx0 = eval_dc_raw(edits, sel, eval_band, sdf::Vec3(p[0] - eps, p[1], p[2]));
    const float fy1 = eval_dc_raw(edits, sel, eval_band, sdf::Vec3(p[0], p[1] + eps, p[2]));
    const float fy0 = eval_dc_raw(edits, sel, eval_band, sdf::Vec3(p[0], p[1] - eps, p[2]));
    const float fz1 = eval_dc_raw(edits, sel, eval_band, sdf::Vec3(p[0], p[1], p[2] + eps));
    const float fz0 = eval_dc_raw(edits, sel, eval_band, sdf::Vec3(p[0], p[1], p[2] - eps));
    const float dx = fx1 - fx0;
    const float dy = fy1 - fy0;
    const float dz = fz1 - fz0;
    const float len2 = dx * dx + dy * dy + dz * dz;
    if (len2 > 1e-18f && std::isfinite(len2)) {
        const float inv = 1.0f / std::sqrt(len2);
        return {dx * inv, dy * inv, dz * inv};
    }
    return {0.0f, 0.0f, 0.0f};
}

inline uint64_t pack_block_key(uint32_t bx, uint32_t by, uint32_t bz) noexcept {
    return (static_cast<uint64_t>(bx) << 42) |
           (static_cast<uint64_t>(by) << 21) |
           static_cast<uint64_t>(bz);
}

struct CellRecord {
    uint16_t local_idx = 0; // cx + 8*cy + 64*cz
    uint8_t edge_mask = 0;  // bit0: X-edge, bit1: Y-edge, bit2: Z-edge, bit3..5: +axis normal sign
    std::array<float, 3> pos{};
    std::array<float, 3> norm{};
};

struct ActiveBlock {
    uint32_t bx = 0;
    uint32_t by = 0;
    uint32_t bz = 0;
    uint32_t base_vertex = 1; // 1-based OBJ index
    std::vector<CellRecord> cells;
    std::array<int32_t, 512> cell_vid{};
};

struct BlockCoord {
    uint32_t bx = 0;
    uint32_t by = 0;
    uint32_t bz = 0;
};

void append_float(std::string& out, float v) {
    char buf[32];
    const auto res = std::to_chars(buf, buf + sizeof(buf), v);
    out.append(buf, static_cast<size_t>(res.ptr - buf));
}

void append_uint(std::string& out, uint32_t v) {
    char buf[16];
    const auto res = std::to_chars(buf, buf + sizeof(buf), v);
    out.append(buf, static_cast<size_t>(res.ptr - buf));
}

void append_tri_face(std::string& out, uint32_t a, uint32_t b, uint32_t c, bool with_normals) {
    out.append("f ", 2);
    append_uint(out, a);
    if (with_normals) {
        out.append("//", 2);
        append_uint(out, a);
    }
    out.push_back(' ');
    append_uint(out, b);
    if (with_normals) {
        out.append("//", 2);
        append_uint(out, b);
    }
    out.push_back(' ');
    append_uint(out, c);
    if (with_normals) {
        out.append("//", 2);
        append_uint(out, c);
    }
    out.push_back('\n');
}

float dist2_3f(const std::array<float, 3>& a, const std::array<float, 3>& b) noexcept {
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    const float dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

bool is_cancelled(const ExportObjOptions& options) noexcept {
    return options.cancel != nullptr && options.cancel->load(std::memory_order_relaxed);
}

ExportObjStats make_cancelled_stats(Clock::time_point t_start, uint64_t grid_cells_total = 0u) {
    ExportObjStats st{};
    st.grid_cells_total = grid_cells_total;
    st.total_wall_ms = elapsed_ms(t_start);
    st.cancelled = true;
    return st;
}

void report_progress(const ExportObjOptions& options, float frac, uint64_t verts, uint64_t tris, const char* stage) {
    if (options.progress) {
        options.progress(ExportProgress{std::clamp(frac, 0.0f, 1.0f), verts, tris, stage});
    }
}

struct TmpFileGuard {
    FILE* fp = nullptr;
    std::filesystem::path tmp;
    bool committed = false;

    void close() noexcept {
        if (fp) {
            std::fclose(fp);
            fp = nullptr;
        }
    }

    ~TmpFileGuard() {
        close();
        if (!committed && !tmp.empty()) {
            std::error_code ec;
            std::filesystem::remove(tmp, ec);
        }
    }
};

} // namespace

Result<ExportObjStats> export_program_to_obj(
    std::span<const Edit> edits,
    std::span<const sdf::BrickInstruction> instructions,
    const std::string& path,
    const ExportObjOptions& options,
    std::span<const ContourSegGPU> contours) {
    const auto t_start = Clock::now();
    sdf::ScopedContourTable contour_scope(contours);
    if (path.empty()) {
        return Result<ExportObjStats>::Err("OBJ output path must not be empty");
    }
    if (edits.empty() || instructions.empty()) {
        return Result<ExportObjStats>::Err("Cannot export empty SDF scene");
    }
    if (!std::isfinite(options.spacing_mm) || options.spacing_mm <= 1e-4f || options.spacing_mm > 100.0f) {
        return Result<ExportObjStats>::Err("ExportObjOptions::spacing_mm must be finite in (1e-4, 100] mm");
    }
    if (!std::isfinite(options.qef_lambda) || options.qef_lambda < 0.0f || options.qef_lambda > 10.0f) {
        return Result<ExportObjStats>::Err("ExportObjOptions::qef_lambda must be finite in [0, 10]");
    }
    if (options.max_triangles == 0u) {
        return Result<ExportObjStats>::Err("ExportObjOptions::max_triangles must be > 0");
    }

    // 1. Compute conservative scene domain from finite edit bounds + structural group blend slack
    bool have_domain = false;
    sdf::Bounds3 dom{{0, 0, 0}, {0, 0, 0}};
    for (const auto& e : edits) {
        try {
            const auto b = sdf::conservative_influence_bounds(e, sdf::primitive_bounds(e.type, e.transform, e.params), 0.0f);
            if (!b) continue;
            if (!have_domain) {
                dom = *b;
                have_domain = true;
            } else {
                for (int a = 0; a < 3; ++a) {
                    dom.lower[a] = std::min(dom.lower[a], b->lower[a]);
                    dom.upper[a] = std::max(dom.upper[a], b->upper[a]);
                }
            }
        } catch (const std::invalid_argument&) {
        } catch (const std::overflow_error&) {
        }
    }
    if (!have_domain) {
        return Result<ExportObjStats>::Err("Scene contains no bounded finite primitives to mesh");
    }

    float max_group_chain_k = 0.0f;
    std::vector<float> child_max_k;
    for (const auto& ins : instructions) {
        if (ins.kind == sdf::BrickInstructionKind::Begin) {
            child_max_k.push_back(0.0f);
        } else if (ins.kind == sdf::BrickInstructionKind::End && !child_max_k.empty()) {
            const float sub = child_max_k.back();
            child_max_k.pop_back();
            const float this_k = std::max(0.0f, ins.k) + sub;
            max_group_chain_k = std::max(max_group_chain_k, this_k);
            if (!child_max_k.empty()) {
                child_max_k.back() = std::max(child_max_k.back(), this_k);
            }
        }
    }

    const double h = static_cast<double>(options.spacing_mm);
    const float hf = options.spacing_mm;
    const double pad_mm = static_cast<double>(max_group_chain_k) + 2.5 * h;

    std::array<double, 3> origin{};
    std::array<uint32_t, 3> num_blocks{};
    for (int a = 0; a < 3; ++a) {
        const double lo = std::floor((static_cast<double>(dom.lower[a]) - pad_mm) / h) * h;
        const double hi = std::ceil((static_cast<double>(dom.upper[a]) + pad_mm) / h) * h;
        origin[a] = lo;
        const double cells_raw = std::max(8.0, std::ceil((hi - lo) / h));
        const uint64_t blocks = static_cast<uint64_t>(std::ceil(cells_raw / static_cast<double>(kBlockDim)));
        if (blocks == 0u || blocks > 100000u) {
            return Result<ExportObjStats>::Err("Scene domain exceeds grid indexing limits for chosen spacing");
        }
        num_blocks[a] = static_cast<uint32_t>(blocks);
    }

    const uint64_t grid_cells_total =
        static_cast<uint64_t>(num_blocks[0]) * kBlockDim *
        static_cast<uint64_t>(num_blocks[1]) * kBlockDim *
        static_cast<uint64_t>(num_blocks[2]) * kBlockDim;

    // 2. Initialize thread-safe BrickProgram once with band wide enough for edge root & normal taps
    if (is_cancelled(options)) {
        return Result<ExportObjStats>::Ok(make_cancelled_stats(t_start, grid_cells_total));
    }
    report_progress(options, 0.02f, 0u, 0u, "discovery");
    const float eval_band = std::max(0.05f, 3.0f * hf);
    const sdf::BrickProgram prog(edits, instructions, eval_band, sdf::CullingMode::ConservativeAll);
    if (is_cancelled(options)) {
        return Result<ExportObjStats>::Ok(make_cancelled_stats(t_start, grid_cells_total));
    }

    const uint32_t num_threads = std::min<uint32_t>(
        16u, std::max<uint32_t>(1u, std::thread::hardware_concurrency()));

    // 3. Top-down sparse octree discovery: root super-blocks -> 32^3 macro-blocks -> 8^3 candidate fine blocks
    std::vector<BlockCoord> fine_candidates;
    {
        const uint32_t max_b = std::max({num_blocks[0], num_blocks[1], num_blocks[2]});
        if (max_b <= kMacroBlocksPerAxis * 2u) {
            fine_candidates.reserve(size_t(num_blocks[0]) * num_blocks[1] * num_blocks[2]);
            for (uint32_t bz = 0; bz < num_blocks[2]; ++bz) {
                for (uint32_t by = 0; by < num_blocks[1]; ++by) {
                    for (uint32_t bx = 0; bx < num_blocks[0]; ++bx) {
                        fine_candidates.push_back({bx, by, bz});
                    }
                }
            }
        } else {
            uint32_t step_blocks = kMacroBlocksPerAxis;
            while ((max_b + step_blocks - 1u) / step_blocks > 4u) {
                step_blocks <<= 1u;
            }
            const float box_pad = 0.2f * hf;
            std::vector<BlockCoord> level_nodes;
            {
                const uint32_t rx = (num_blocks[0] + step_blocks - 1u) / step_blocks;
                const uint32_t ry = (num_blocks[1] + step_blocks - 1u) / step_blocks;
                const uint32_t rz = (num_blocks[2] + step_blocks - 1u) / step_blocks;
                level_nodes.reserve(size_t(rx) * ry * rz);
                for (uint32_t nz = 0; nz < rz; ++nz) {
                    for (uint32_t ny = 0; ny < ry; ++ny) {
                        for (uint32_t nx = 0; nx < rx; ++nx) {
                            level_nodes.push_back({nx * step_blocks, ny * step_blocks, nz * step_blocks});
                        }
                    }
                }
            }

            while (!level_nodes.empty()) {
                const uint32_t cur_step = step_blocks;
                const bool is_leaf_macro = (cur_step <= kMacroBlocksPerAxis);
                const size_t n_nodes = level_nodes.size();
                std::atomic<size_t> cursor{0};
                std::vector<std::vector<BlockCoord>> per_thread(num_threads);
                std::vector<std::thread> workers;
                workers.reserve(num_threads);

                for (uint32_t tid = 0; tid < num_threads; ++tid) {
                    workers.emplace_back([&, tid]() {
                        sdf::ScopedContourTable worker_contours(contours);
                        auto& local = per_thread[tid];
                        while (!is_cancelled(options)) {
                            const size_t chunk_begin = cursor.fetch_add(1u, std::memory_order_relaxed);
                            if (chunk_begin >= n_nodes) break;
                            const size_t chunk_end = std::min(chunk_begin + 1u, n_nodes);
                            for (size_t ni = chunk_begin; ni < chunk_end && !is_cancelled(options); ++ni) {
                                const auto& nc = level_nodes[ni];
                                const uint32_t bx1 = std::min(nc.bx + cur_step, num_blocks[0]);
                                const uint32_t by1 = std::min(nc.by + cur_step, num_blocks[1]);
                                const uint32_t bz1 = std::min(nc.bz + cur_step, num_blocks[2]);
                                const int64_t gx0 = static_cast<int64_t>(nc.bx) * kBlockDim;
                                const int64_t gy0 = static_cast<int64_t>(nc.by) * kBlockDim;
                                const int64_t gz0 = static_cast<int64_t>(nc.bz) * kBlockDim;
                                const int64_t gx1 = static_cast<int64_t>(bx1) * kBlockDim;
                                const int64_t gy1 = static_cast<int64_t>(by1) * kBlockDim;
                                const int64_t gz1 = static_cast<int64_t>(bz1) * kBlockDim;

                                const sdf::Vec3 p0 = grid_corner_pos(origin, h, gx0, gy0, gz0);
                                const sdf::Vec3 p1 = grid_corner_pos(origin, h, gx1, gy1, gz1);
                                const sdf::Bounds3 reg{
                                    {float(p0.x) - box_pad, float(p0.y) - box_pad, float(p0.z) - box_pad},
                                    {float(p1.x) + box_pad, float(p1.y) + box_pad, float(p1.z) + box_pad}
                                };
                                const auto sel_m = prog.select_local(reg);
                                if (sel_m.instructions.empty()) continue;

                                if (sel_m.instructions.size() == 1u &&
                                    sel_m.instructions[0].kind == sdf::BrickInstructionKind::Edit) {
                                    const float sx = reg.upper[0] - reg.lower[0];
                                    const float sy = reg.upper[1] - reg.lower[1];
                                    const float sz = reg.upper[2] - reg.lower[2];
                                    const float half_diag = 0.5f * 1.005f * std::sqrt(sx * sx + sy * sy + sz * sz) + 2.0f * hf;
                                    const sdf::Vec3 ctr(
                                        0.5f * (reg.lower[0] + reg.upper[0]),
                                        0.5f * (reg.lower[1] + reg.upper[1]),
                                        0.5f * (reg.lower[2] + reg.upper[2]));
                                    const float fc = eval_dc_raw(edits, sel_m.instructions, sel_m.evaluation_band, ctr);
                                    if (std::abs(fc) > half_diag) continue;
                                }

                                if (is_leaf_macro) {
                                    for (uint32_t bz = nc.bz; bz < bz1; ++bz) {
                                        for (uint32_t by = nc.by; by < by1; ++by) {
                                            for (uint32_t bx = nc.bx; bx < bx1; ++bx) {
                                                local.push_back({bx, by, bz});
                                            }
                                        }
                                    }
                                } else {
                                    const uint32_t child_step = cur_step >> 1u;
                                    for (uint32_t dz = 0u; dz < 2u; ++dz) {
                                        const uint32_t cz = nc.bz + dz * child_step;
                                        if (cz >= bz1) continue;
                                        for (uint32_t dy = 0u; dy < 2u; ++dy) {
                                            const uint32_t cy = nc.by + dy * child_step;
                                            if (cy >= by1) continue;
                                            for (uint32_t dx = 0u; dx < 2u; ++dx) {
                                                const uint32_t cx = nc.bx + dx * child_step;
                                                if (cx >= bx1) continue;
                                                local.push_back({cx, cy, cz});
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    });
                }
                for (auto& w : workers) w.join();
                if (is_cancelled(options)) {
                    return Result<ExportObjStats>::Ok(make_cancelled_stats(t_start, grid_cells_total));
                }

                size_t total_out = 0u;
                for (const auto& v : per_thread) total_out += v.size();
                if (is_leaf_macro) {
                    fine_candidates.reserve(total_out);
                    for (auto& v : per_thread) {
                        fine_candidates.insert(fine_candidates.end(), v.begin(), v.end());
                    }
                    break;
                }
                level_nodes.clear();
                level_nodes.reserve(total_out);
                for (auto& v : per_thread) {
                    level_nodes.insert(level_nodes.end(), v.begin(), v.end());
                }
                step_blocks >>= 1u;
            }
        }
    }

    // 4. Parallel block SDF evaluation + Edge refinement + Eigen Tikhonov QEF solve
    const float block_span = static_cast<float>(kBlockDim) * hf;
    const float block_half_diag = 0.5f * 1.005f * std::sqrt(3.0f) * block_span + 2.0f * hf;
    const float fine_pad = 0.2f * hf;
    const float normal_eps = 0.08f * hf;
    const double sqrt_lambda = std::sqrt(static_cast<double>(options.qef_lambda));

    std::vector<std::vector<ActiveBlock>> thread_blocks(num_threads);
    {
        std::atomic<size_t> cursor{0};
        const size_t n_cands = fine_candidates.size();
        std::vector<std::thread> workers;
        workers.reserve(num_threads);

        static constexpr std::array<std::array<uint8_t, 2>, 12> kCellEdges{{
            // X edges
            {0, 1}, {2, 3}, {4, 5}, {6, 7},
            // Y edges
            {0, 2}, {1, 3}, {4, 6}, {5, 7},
            // Z edges
            {0, 4}, {1, 5}, {2, 6}, {3, 7}
        }};
        static constexpr std::array<std::array<uint8_t, 3>, 8> kCornerDelta{{
            {0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 0},
            {0, 0, 1}, {1, 0, 1}, {0, 1, 1}, {1, 1, 1}
        }};

        for (uint32_t tid = 0; tid < num_threads; ++tid) {
            workers.emplace_back([&, tid]() {
                sdf::ScopedContourTable worker_contours(contours);
                auto& out_blocks = thread_blocks[tid];
                std::array<float, kCornerDim * kCornerDim * kCornerDim> phi{};
                std::array<sdf::Vec3, kCornerDim * kCornerDim * kCornerDim> corner_pts{};

                while (!is_cancelled(options)) {
                    const size_t chunk_begin = cursor.fetch_add(1u, std::memory_order_relaxed);
                    if (chunk_begin >= n_cands) break;
                    const size_t chunk_end = std::min(chunk_begin + 1u, n_cands);

                    for (size_t ci = chunk_begin; ci < chunk_end && !is_cancelled(options); ++ci) {
                        const auto& bc = fine_candidates[ci];
                        const int64_t gx0 = static_cast<int64_t>(bc.bx) * kBlockDim;
                        const int64_t gy0 = static_cast<int64_t>(bc.by) * kBlockDim;
                        const int64_t gz0 = static_cast<int64_t>(bc.bz) * kBlockDim;

                        const sdf::Vec3 p0 = grid_corner_pos(origin, h, gx0, gy0, gz0);
                        const sdf::Vec3 p1 = grid_corner_pos(origin, h, gx0 + kBlockDim, gy0 + kBlockDim, gz0 + kBlockDim);
                        const sdf::Bounds3 reg{
                            {float(p0.x) - fine_pad, float(p0.y) - fine_pad, float(p0.z) - fine_pad},
                            {float(p1.x) + fine_pad, float(p1.y) + fine_pad, float(p1.z) + fine_pad}
                        };
                        const auto sel = prog.select_local(reg);
                        if (sel.instructions.empty()) continue;

                        if (sel.instructions.size() == 1u &&
                            sel.instructions[0].kind == sdf::BrickInstructionKind::Edit) {
                            const sdf::Vec3 ctr(
                                0.5f * (reg.lower[0] + reg.upper[0]),
                                0.5f * (reg.lower[1] + reg.upper[1]),
                                0.5f * (reg.lower[2] + reg.upper[2]));
                            const float fc = eval_dc_raw(edits, sel.instructions, sel.evaluation_band, ctr);
                            if (std::abs(fc) > block_half_diag) continue;
                        }

                        // Sample 9x9x9 block corners cleanly
                        uint32_t neg_cnt = 0u;
                        bool block_aborted = false;
                        for (uint32_t lz = 0; lz < kCornerDim; ++lz) {
                            if (is_cancelled(options)) {
                                block_aborted = true;
                                break;
                            }
                            for (uint32_t ly = 0; ly < kCornerDim; ++ly) {
                                for (uint32_t lx = 0; lx < kCornerDim; ++lx) {
                                    const uint32_t idx = (lz * kCornerDim + ly) * kCornerDim + lx;
                                    const sdf::Vec3 pt = grid_corner_pos(origin, h, gx0 + lx, gy0 + ly, gz0 + lz);
                                    corner_pts[idx] = pt;
                                    const float val = eval_dc_raw(edits, sel.instructions, sel.evaluation_band, pt);
                                    phi[idx] = val;
                                    if (val < 0.0f) ++neg_cnt;
                                }
                            }
                        }
                        if (block_aborted) break;
                        if (neg_cnt == 0u || neg_cnt == kCornerDim * kCornerDim * kCornerDim) {
                            continue;
                        }

                        ActiveBlock blk{};
                        blk.bx = bc.bx;
                        blk.by = bc.by;
                        blk.bz = bc.bz;
                        blk.cell_vid.fill(-1);

                        for (uint32_t cz = 0; cz < kBlockDim; ++cz) {
                            if (is_cancelled(options)) {
                                block_aborted = true;
                                break;
                            }
                            for (uint32_t cy = 0; cy < kBlockDim; ++cy) {
                                for (uint32_t cx = 0; cx < kBlockDim; ++cx) {
                                    std::array<uint32_t, 8> cidx{};
                                    std::array<float, 8> cval{};
                                    bool has_neg = false;
                                    bool has_pos = false;
                                    for (uint32_t c = 0; c < 8u; ++c) {
                                        const uint32_t vx = cx + kCornerDelta[c][0];
                                        const uint32_t vy = cy + kCornerDelta[c][1];
                                        const uint32_t vz = cz + kCornerDelta[c][2];
                                        const uint32_t idx = (vz * kCornerDim + vy) * kCornerDim + vx;
                                        cidx[c] = idx;
                                        cval[c] = phi[idx];
                                        if (cval[c] < 0.0f) has_neg = true;
                                        else has_pos = true;
                                    }
                                    if (!has_neg || !has_pos) continue;

                                    std::array<std::array<float, 3>, 12> ep{};
                                    std::array<std::array<float, 3>, 12> en{};
                                    int m = 0;

                                    for (const auto& ed : kCellEdges) {
                                        const uint8_t u = ed[0];
                                        const uint8_t v = ed[1];
                                        const float vu = cval[u];
                                        const float vv = cval[v];
                                        const bool in_u = (vu < 0.0f);
                                        const bool in_v = (vv < 0.0f);
                                        if (in_u == in_v) continue;

                                        const sdf::Vec3& pu = corner_pts[cidx[u]];
                                        const sdf::Vec3& pv = corner_pts[cidx[v]];
                                        float lo_t = 0.0f;
                                        float hi_t = 1.0f;
                                        // 5-step bracketed bisection keeping exact root on sign crossing edge
                                        for (int bi = 0; bi < 5; ++bi) {
                                            const float mid_t = 0.5f * (lo_t + hi_t);
                                            const sdf::Vec3 pm(
                                                float(pu.x) + mid_t * (float(pv.x) - float(pu.x)),
                                                float(pu.y) + mid_t * (float(pv.y) - float(pu.y)),
                                                float(pu.z) + mid_t * (float(pv.z) - float(pu.z)));
                                            const float fm = eval_dc_raw(edits, sel.instructions, sel.evaluation_band, pm);
                                            if ((fm < 0.0f) == in_u) lo_t = mid_t;
                                            else hi_t = mid_t;
                                        }
                                        const float t_fin = 0.5f * (lo_t + hi_t);
                                        const std::array<float, 3> p_cross{
                                            float(pu.x) + t_fin * (float(pv.x) - float(pu.x)),
                                            float(pu.y) + t_fin * (float(pv.y) - float(pu.y)),
                                            float(pu.z) + t_fin * (float(pv.z) - float(pu.z))
                                        };
                                        ep[m] = p_cross;
                                        en[m] = compute_normal_dc(edits, sel.instructions, sel.evaluation_band, p_cross, normal_eps);
                                        ++m;
                                    }

                                    // Mass point centroid
                                    std::array<double, 3> mass{0.0, 0.0, 0.0};
                                    std::array<float, 3> avg_n{0.0f, 0.0f, 0.0f};
                                    for (int i = 0; i < m; ++i) {
                                        mass[0] += ep[i][0];
                                        mass[1] += ep[i][1];
                                        mass[2] += ep[i][2];
                                        avg_n[0] += en[i][0];
                                        avg_n[1] += en[i][1];
                                        avg_n[2] += en[i][2];
                                    }
                                    const double inv_m = 1.0 / static_cast<double>(std::max(1, m));
                                    mass[0] *= inv_m;
                                    mass[1] *= inv_m;
                                    mass[2] *= inv_m;

                                    // Tikhonov regularized least-squares via Eigen JacobiSVD: min ||A dx - b||^2 + lambda ||dx||^2
                                    Eigen::Matrix<double, Eigen::Dynamic, 3, 0, 15, 3> A_reg(m + 3, 3);
                                    Eigen::Matrix<double, Eigen::Dynamic, 1, 0, 15, 1> b_reg(m + 3);
                                    A_reg.setZero();
                                    b_reg.setZero();
                                    for (int i = 0; i < m; ++i) {
                                        A_reg(i, 0) = en[i][0];
                                        A_reg(i, 1) = en[i][1];
                                        A_reg(i, 2) = en[i][2];
                                        b_reg(i) = en[i][0] * (ep[i][0] - mass[0]) +
                                                   en[i][1] * (ep[i][1] - mass[1]) +
                                                   en[i][2] * (ep[i][2] - mass[2]);
                                    }
                                    A_reg(m + 0, 0) = sqrt_lambda;
                                    A_reg(m + 1, 1) = sqrt_lambda;
                                    A_reg(m + 2, 2) = sqrt_lambda;

                                    const Eigen::Vector3d dx =
                                        A_reg.jacobiSvd(Eigen::ComputeThinU | Eigen::ComputeThinV).solve(b_reg);

                                    const sdf::Vec3& c_min = corner_pts[cidx[0]];
                                    const sdf::Vec3& c_max = corner_pts[cidx[7]];
                                    const std::array<float, 3> vpos{
                                        std::clamp(static_cast<float>(mass[0] + dx(0)), float(c_min.x), float(c_max.x)),
                                        std::clamp(static_cast<float>(mass[1] + dx(1)), float(c_min.y), float(c_max.y)),
                                        std::clamp(static_cast<float>(mass[2] + dx(2)), float(c_min.z), float(c_max.z))
                                    };

                                    std::array<float, 3> vnorm = compute_normal_dc(
                                        edits, sel.instructions, sel.evaluation_band, vpos, normal_eps);
                                    if (vnorm[0] * vnorm[0] + vnorm[1] * vnorm[1] + vnorm[2] * vnorm[2] < 1e-12f) {
                                        const float n2 = avg_n[0] * avg_n[0] + avg_n[1] * avg_n[1] + avg_n[2] * avg_n[2];
                                        if (n2 > 1e-16f) {
                                            const float inv = 1.0f / std::sqrt(n2);
                                            vnorm = {avg_n[0] * inv, avg_n[1] * inv, avg_n[2] * inv};
                                        } else {
                                            vnorm = {0.0f, 0.0f, 1.0f};
                                        }
                                    }

                                    // Canonical positive-corner edges:
                                    // X-edge: (0,1,1)=cidx[6] -> (1,1,1)=cidx[7]
                                    // Y-edge: (1,0,1)=cidx[5] -> (1,1,1)=cidx[7]
                                    // Z-edge: (1,1,0)=cidx[3] -> (1,1,1)=cidx[7]
                                    uint8_t edge_mask = 0u;
                                    const bool in_111 = (cval[7] < 0.0f);
                                    const bool in_011 = (cval[6] < 0.0f);
                                    const bool in_101 = (cval[5] < 0.0f);
                                    const bool in_110 = (cval[3] < 0.0f);
                                    if (in_011 != in_111) {
                                        edge_mask |= 1u;
                                        if (in_011) edge_mask |= 8u; // +X outward
                                    }
                                    if (in_101 != in_111) {
                                        edge_mask |= 2u;
                                        if (in_101) edge_mask |= 16u; // +Y outward
                                    }
                                    if (in_110 != in_111) {
                                        edge_mask |= 4u;
                                        if (in_110) edge_mask |= 32u; // +Z outward
                                    }

                                    const uint16_t local_idx = static_cast<uint16_t>(cx | (cy << 3) | (cz << 6));
                                    blk.cells.push_back(CellRecord{local_idx, edge_mask, vpos, vnorm});
                                }
                            }
                        }

                        if (!block_aborted && !blk.cells.empty()) {
                            out_blocks.push_back(std::move(blk));
                        }
                    }
                    if (tid == 0u && n_cands > 0u) {
                        const float f = static_cast<float>(std::min(cursor.load(std::memory_order_relaxed), n_cands)) /
                                        static_cast<float>(n_cands);
                        report_progress(options, 0.08f + 0.52f * f, 0u, 0u, "eval");
                    }
                }
            });
        }
        for (auto& w : workers) w.join();
    }
    if (is_cancelled(options)) {
        return Result<ExportObjStats>::Ok(make_cancelled_stats(t_start, grid_cells_total));
    }
    const double eval_ms = elapsed_ms(t_start);
    const auto t_mesh0 = Clock::now();
    report_progress(options, 0.62f, 0u, 0u, "mesh");

    // 5. Merge active blocks, assign dense 1-based vertex IDs, build sparse block hash map
    std::vector<ActiveBlock> active_blocks;
    size_t total_blocks = 0;
    uint64_t total_vertices = 0;
    for (const auto& tb : thread_blocks) total_blocks += tb.size();
    active_blocks.reserve(total_blocks);

    std::unordered_map<uint64_t, uint32_t> block_map;
    block_map.reserve(total_blocks * 2u + 16u);

    uint32_t next_vid = 1u;
    size_t map_step = 0u;
    for (auto& tb : thread_blocks) {
        for (auto& b : tb) {
            if ((map_step++ & 511u) == 0u && is_cancelled(options)) {
                return Result<ExportObjStats>::Ok(make_cancelled_stats(t_start, grid_cells_total));
            }
            b.base_vertex = next_vid;
            for (size_t i = 0; i < b.cells.size(); ++i) {
                b.cell_vid[b.cells[i].local_idx] = static_cast<int32_t>(next_vid + static_cast<uint32_t>(i));
            }
            next_vid += static_cast<uint32_t>(b.cells.size());
            const uint32_t bid = static_cast<uint32_t>(active_blocks.size());
            block_map.emplace(pack_block_key(b.bx, b.by, b.bz), bid);
            active_blocks.push_back(std::move(b));
        }
    }
    total_vertices = static_cast<uint64_t>(next_vid - 1u);

    if (active_blocks.empty() || total_vertices == 0u) {
        return Result<ExportObjStats>::Err("Surface did not intersect any grid cells at requested spacing");
    }

    // Helper returning (1-based vertex id, position ptr) for any global cell (gx, gy, gz)
    auto lookup_cell = [&](uint32_t gx, uint32_t gy, uint32_t gz,
                           std::array<float, 3>& out_pos) -> uint32_t {
        const uint32_t bx = gx >> 3;
        const uint32_t by = gy >> 3;
        const uint32_t bz = gz >> 3;
        const auto it = block_map.find(pack_block_key(bx, by, bz));
        if (it == block_map.end()) return 0u;
        const ActiveBlock& blk = active_blocks[it->second];
        const uint32_t lidx = (gx & 7u) | ((gy & 7u) << 3) | ((gz & 7u) << 6);
        const int32_t vid = blk.cell_vid[lidx];
        if (vid <= 0) return 0u;
        out_pos = blk.cells[static_cast<size_t>(vid - static_cast<int32_t>(blk.base_vertex))].pos;
        return static_cast<uint32_t>(vid);
    };

    // 6. Fast lock-free pre-count of exact triangles (enforces max_triangles before allocating/writing text)
    auto count_cell_vid = [&](uint32_t gx, uint32_t gy, uint32_t gz) -> uint32_t {
        const uint32_t bx = gx >> 3;
        const uint32_t by = gy >> 3;
        const uint32_t bz = gz >> 3;
        const auto it = block_map.find(pack_block_key(bx, by, bz));
        if (it == block_map.end()) return 0u;
        const ActiveBlock& blk = active_blocks[it->second];
        const uint32_t lidx = (gx & 7u) | ((gy & 7u) << 3) | ((gz & 7u) << 6);
        const int32_t vid = blk.cell_vid[lidx];
        return (vid > 0) ? static_cast<uint32_t>(vid) : 0u;
    };

    const size_t n_blocks = active_blocks.size();
    std::atomic<uint64_t> global_tri_count{0};
    {
        const size_t n_count_chunks = std::min<size_t>(num_threads * 4u, std::max<size_t>(1u, n_blocks));
        std::atomic<size_t> cursor{0};
        std::vector<std::thread> workers;
        workers.reserve(num_threads);
        for (uint32_t tid = 0; tid < num_threads; ++tid) {
            workers.emplace_back([&]() {
                uint64_t local_tris = 0;
                while (!is_cancelled(options)) {
                    const size_t cid = cursor.fetch_add(1u, std::memory_order_relaxed);
                    if (cid >= n_count_chunks) break;
                    const size_t b0 = (cid * n_blocks) / n_count_chunks;
                    const size_t b1 = ((cid + 1u) * n_blocks) / n_count_chunks;
                    for (size_t bi = b0; bi < b1; ++bi) {
                        if ((bi & 127u) == 0u && is_cancelled(options)) break;
                        const ActiveBlock& blk = active_blocks[bi];
                        const uint32_t bgx = blk.bx << 3;
                        const uint32_t bgy = blk.by << 3;
                        const uint32_t bgz = blk.bz << 3;
                        for (const auto& cell : blk.cells) {
                            if ((cell.edge_mask & 7u) == 0u) continue;
                            const uint32_t gx = bgx + (cell.local_idx & 7u);
                            const uint32_t gy = bgy + ((cell.local_idx >> 3) & 7u);
                            const uint32_t gz = bgz + (cell.local_idx >> 6);
                            if ((cell.edge_mask & 1u) != 0u &&
                                count_cell_vid(gx, gy + 1u, gz) != 0u &&
                                count_cell_vid(gx, gy + 1u, gz + 1u) != 0u &&
                                count_cell_vid(gx, gy, gz + 1u) != 0u) {
                                local_tris += 2u;
                            }
                            if ((cell.edge_mask & 2u) != 0u &&
                                count_cell_vid(gx, gy, gz + 1u) != 0u &&
                                count_cell_vid(gx + 1u, gy, gz + 1u) != 0u &&
                                count_cell_vid(gx + 1u, gy, gz) != 0u) {
                                local_tris += 2u;
                            }
                            if ((cell.edge_mask & 4u) != 0u &&
                                count_cell_vid(gx + 1u, gy, gz) != 0u &&
                                count_cell_vid(gx + 1u, gy + 1u, gz) != 0u &&
                                count_cell_vid(gx, gy + 1u, gz) != 0u) {
                                local_tris += 2u;
                            }
                        }
                    }
                }
                global_tri_count.fetch_add(local_tris, std::memory_order_relaxed);
            });
        }
        for (auto& w : workers) w.join();
    }
    if (is_cancelled(options)) {
        return Result<ExportObjStats>::Ok(make_cancelled_stats(t_start, grid_cells_total));
    }

    const uint64_t total_triangles = global_tri_count.load(std::memory_order_relaxed);
    if (total_triangles == 0u) {
        return Result<ExportObjStats>::Err("Dual Contouring emitted zero closed surface triangles");
    }
    if (total_triangles > options.max_triangles) {
        return Result<ExportObjStats>::Err(
            "Exported mesh exceeded max_triangles limit (" + std::to_string(total_triangles) +
            " > " + std::to_string(options.max_triangles) + ")");
    }
    const double mesh_ms = elapsed_ms(t_mesh0);
    const auto t_write0 = Clock::now();
    report_progress(options, 0.75f, total_vertices, total_triangles, "write");

    // 7. Streaming parallel batch formatting & atomic .tmp -> rename OBJ write (bounded RAM peak)
    const std::filesystem::path fspath(std::u8string_view(
        reinterpret_cast<const char8_t*>(path.data()), path.size()));
    if (fspath.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(fspath.parent_path(), ec);
    }
    std::filesystem::path tmp_fspath = fspath;
    tmp_fspath += ".tmp";

    std::vector<char> io_buf(4u << 20);
    TmpFileGuard guard{nullptr, tmp_fspath, false};
#ifdef _WIN32
    if (_wfopen_s(&guard.fp, tmp_fspath.c_str(), L"wb") != 0) guard.fp = nullptr;
#else
    guard.fp = std::fopen(tmp_fspath.string().c_str(), "wb");
#endif
    if (!guard.fp) {
        return Result<ExportObjStats>::Err("Failed to open temporary OBJ file for writing: " + path);
    }
    std::setvbuf(guard.fp, io_buf.data(), _IOFBF, io_buf.size());

    std::string header = "# SDF Engine S9 Dual Contouring OBJ\n# vertices: " +
                         std::to_string(total_vertices) + " triangles: " +
                         std::to_string(total_triangles) + "\no sdf_mesh\n";
    bool write_ok = std::fwrite(header.data(), 1, header.size(), guard.fp) == header.size();

    constexpr size_t kBlocksPerBatch = 1024u;
    std::vector<std::string> batch_chunks(num_threads);
    const float write_passes_total = options.write_normals ? 3.0f : 2.0f;
    float write_pass_idx = 0.0f;

    auto run_stream_pass = [&](auto&& emit_block_fn) {
        for (size_t batch0 = 0; batch0 < n_blocks && write_ok && !is_cancelled(options); batch0 += kBlocksPerBatch) {
            const size_t batch1 = std::min(batch0 + kBlocksPerBatch, n_blocks);
            const size_t span = batch1 - batch0;
            const uint32_t active_workers = static_cast<uint32_t>(std::min<size_t>(num_threads, span));
            std::vector<std::thread> workers;
            workers.reserve(active_workers);
            for (uint32_t tid = 0; tid < active_workers; ++tid) {
                workers.emplace_back([&, tid]() {
                    const size_t b0 = batch0 + (size_t(tid) * span) / active_workers;
                    const size_t b1 = batch0 + (size_t(tid + 1u) * span) / active_workers;
                    auto& out = batch_chunks[tid];
                    out.clear();
                    for (size_t bi = b0; bi < b1; ++bi) {
                        if ((bi & 31u) == 0u && is_cancelled(options)) break;
                        emit_block_fn(bi, out);
                    }
                });
            }
            for (auto& w : workers) w.join();
            if (is_cancelled(options)) break;
            for (uint32_t tid = 0; tid < active_workers && write_ok && !is_cancelled(options); ++tid) {
                if (!batch_chunks[tid].empty()) {
                    write_ok = std::fwrite(batch_chunks[tid].data(), 1, batch_chunks[tid].size(), guard.fp) ==
                               batch_chunks[tid].size();
                    batch_chunks[tid].clear();
                }
            }
            if (n_blocks > 0u) {
                const float pass_frac = static_cast<float>(batch1) / static_cast<float>(n_blocks);
                const float total_frac = 0.75f + 0.24f * ((write_pass_idx + pass_frac) / write_passes_total);
                report_progress(options, total_frac, total_vertices, total_triangles, "write");
            }
        }
        write_pass_idx += 1.0f;
    };

    run_stream_pass([&](size_t bi, std::string& vs) {
        for (const auto& cell : active_blocks[bi].cells) {
            vs.append("v ", 2);
            append_float(vs, cell.pos[0]);
            vs.push_back(' ');
            append_float(vs, cell.pos[1]);
            vs.push_back(' ');
            append_float(vs, cell.pos[2]);
            vs.push_back('\n');
        }
    });

    if (options.write_normals) {
        run_stream_pass([&](size_t bi, std::string& vns) {
            for (const auto& cell : active_blocks[bi].cells) {
                vns.append("vn ", 3);
                append_float(vns, cell.norm[0]);
                vns.push_back(' ');
                append_float(vns, cell.norm[1]);
                vns.push_back(' ');
                append_float(vns, cell.norm[2]);
                vns.push_back('\n');
            }
        });
    }

    run_stream_pass([&](size_t bi, std::string& ft) {
        const ActiveBlock& blk = active_blocks[bi];
        const uint32_t bgx = blk.bx << 3;
        const uint32_t bgy = blk.by << 3;
        const uint32_t bgz = blk.bz << 3;
        for (size_t ci = 0; ci < blk.cells.size(); ++ci) {
            const CellRecord& cell = blk.cells[ci];
            if ((cell.edge_mask & 7u) == 0u) continue;
            const uint32_t v0 = blk.base_vertex + static_cast<uint32_t>(ci);
            const uint32_t gx = bgx + (cell.local_idx & 7u);
            const uint32_t gy = bgy + ((cell.local_idx >> 3) & 7u);
            const uint32_t gz = bgz + (cell.local_idx >> 6);
            const auto& p0 = cell.pos;

            auto emit_quad = [&](uint32_t v1, const std::array<float, 3>& p1,
                                 uint32_t v2, const std::array<float, 3>& p2,
                                 uint32_t v3, const std::array<float, 3>& p3,
                                 bool flip) {
                if (v1 == 0u || v2 == 0u || v3 == 0u) return;
                uint32_t q0 = v0, q1 = v1, q2 = v2, q3 = v3;
                const auto* x0 = &p0; const auto* x1 = &p1;
                const auto* x2 = &p2; const auto* x3 = &p3;
                if (flip) {
                    std::swap(q1, q3);
                    std::swap(x1, x3);
                }
                if (dist2_3f(*x0, *x2) <= dist2_3f(*x1, *x3)) {
                    append_tri_face(ft, q0, q1, q2, options.write_normals);
                    append_tri_face(ft, q0, q2, q3, options.write_normals);
                } else {
                    append_tri_face(ft, q1, q2, q3, options.write_normals);
                    append_tri_face(ft, q1, q3, q0, options.write_normals);
                }
            };

            if ((cell.edge_mask & 1u) != 0u) {
                std::array<float, 3> p1{}, p2{}, p3{};
                const uint32_t v1 = lookup_cell(gx, gy + 1u, gz, p1);
                const uint32_t v2 = lookup_cell(gx, gy + 1u, gz + 1u, p2);
                const uint32_t v3 = lookup_cell(gx, gy, gz + 1u, p3);
                emit_quad(v1, p1, v2, p2, v3, p3, (cell.edge_mask & 8u) == 0u);
            }
            if ((cell.edge_mask & 2u) != 0u) {
                std::array<float, 3> p1{}, p2{}, p3{};
                const uint32_t v1 = lookup_cell(gx, gy, gz + 1u, p1);
                const uint32_t v2 = lookup_cell(gx + 1u, gy, gz + 1u, p2);
                const uint32_t v3 = lookup_cell(gx + 1u, gy, gz, p3);
                emit_quad(v1, p1, v2, p2, v3, p3, (cell.edge_mask & 16u) == 0u);
            }
            if ((cell.edge_mask & 4u) != 0u) {
                std::array<float, 3> p1{}, p2{}, p3{};
                const uint32_t v1 = lookup_cell(gx + 1u, gy, gz, p1);
                const uint32_t v2 = lookup_cell(gx + 1u, gy + 1u, gz, p2);
                const uint32_t v3 = lookup_cell(gx, gy + 1u, gz, p3);
                emit_quad(v1, p1, v2, p2, v3, p3, (cell.edge_mask & 32u) == 0u);
            }
        }
    });

    if (is_cancelled(options)) {
        guard.close();
        return Result<ExportObjStats>::Ok(make_cancelled_stats(t_start, grid_cells_total));
    }
    const bool closed_ok = (guard.fp != nullptr) && (std::fclose(guard.fp) == 0);
    guard.fp = nullptr;
    if (!closed_ok || !write_ok) {
        return Result<ExportObjStats>::Err("I/O error while writing OBJ file: " + path);
    }
    std::error_code rec;
    std::filesystem::rename(tmp_fspath, fspath, rec);
    if (rec) {
        return Result<ExportObjStats>::Err("Failed to finalize OBJ file (" + rec.message() + "): " + path);
    }
    guard.committed = true;
    report_progress(options, 1.0f, total_vertices, total_triangles, "done");

    ExportObjStats stats{};
    stats.grid_cells_total = grid_cells_total;
    stats.active_blocks = active_blocks.size();
    stats.active_cells = total_vertices;
    stats.vertex_count = total_vertices;
    stats.triangle_count = total_triangles;
    stats.eval_ms = eval_ms;
    stats.mesh_ms = mesh_ms;
    stats.write_ms = elapsed_ms(t_write0);
    stats.total_wall_ms = elapsed_ms(t_start);
    return Result<ExportObjStats>::Ok(stats);
}

} // namespace sdf_engine
