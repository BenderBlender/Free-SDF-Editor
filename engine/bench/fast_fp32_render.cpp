#include "fast_fp32_render.h"
#include "bench_d3d12.h"
#include "bench_guard.h"
#include "brick_summary_fp32_bytecode.h"
#include "render_fp32_bytecode.h"
#include "render_fp32_diag_bytecode.h"

#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <thread>

namespace sdf_fp32 {
namespace {

using namespace bench_d3d12;
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

double elapsed_ms(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

uint32_t align_up(uint32_t value, uint32_t alignment) {
    return (value + alignment - 1) / alignment * alignment;
}

size_t align_up_size(size_t value, size_t alignment) {
    return (value + alignment - 1) / alignment * alignment;
}

void check_format_uav_srv(ID3D12Device* device, DXGI_FORMAT format, D3D12_FORMAT_SUPPORT1 dim_flag, const char* name) {
    D3D12_FEATURE_DATA_FORMAT_SUPPORT support{format};
    check(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)), name);
    const uint32_t req1 = dim_flag | D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE | D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW;
    if ((support.Support1 & req1) != req1 || !(support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE)) {
        throw std::runtime_error(std::string("Format lacks typed UAV / SRV support: ") + name);
    }
}

ComPtr<ID3D12RootSignature> create_bake_root(ID3D12Device* device) {
    D3D12_DESCRIPTOR_RANGE uav_range{};
    uav_range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    uav_range.NumDescriptors = 1;
    uav_range.BaseShaderRegister = 0;

    D3D12_ROOT_PARAMETER params[4]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[0].Descriptor.ShaderRegister = 0;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable = {1, &uav_range};
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[2].Descriptor.ShaderRegister = 1;
    params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[3].Constants.Num32BitValues = 8;

    D3D12_ROOT_SIGNATURE_DESC desc{};
    desc.NumParameters = 4;
    desc.pParameters = params;
    return create_root_signature(device, desc);
}

ComPtr<ID3D12RootSignature> create_summary_root(ID3D12Device* device) {
    D3D12_DESCRIPTOR_RANGE atlas_srv{};
    atlas_srv.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    atlas_srv.NumDescriptors = 1;
    atlas_srv.BaseShaderRegister = 1;

    D3D12_ROOT_PARAMETER params[4]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    params[0].Descriptor.ShaderRegister = 0;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    params[1].DescriptorTable = {1, &atlas_srv};
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[2].Descriptor.ShaderRegister = 0;
    params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[3].Constants.Num32BitValues = render_fp32_summary_constants_words;

    D3D12_ROOT_SIGNATURE_DESC desc{};
    desc.NumParameters = 4;
    desc.pParameters = params;
    return create_root_signature(device, desc);
}

ComPtr<ID3D12RootSignature> create_render_root(ID3D12Device* device, bool with_diag) {
    D3D12_DESCRIPTOR_RANGE srv_textures{};
    srv_textures.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    srv_textures.NumDescriptors = 2;
    srv_textures.BaseShaderRegister = 1; // t1 = atlas, t2 = matcap

    D3D12_DESCRIPTOR_RANGE uav_frame{};
    uav_frame.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    uav_frame.NumDescriptors = 1;
    uav_frame.BaseShaderRegister = 0; // u0 = frame RGBA

    D3D12_ROOT_PARAMETER params[6]{};
    params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; // t0 = scene
    params[0].Descriptor.ShaderRegister = 0;
    params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; // t1..t2
    params[1].DescriptorTable = {1, &srv_textures};
    params[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV; // t3 = summaries
    params[2].Descriptor.ShaderRegister = 3;
    params[3].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE; // u0
    params[3].DescriptorTable = {1, &uav_frame};
    params[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS; // b0
    params[4].Constants.ShaderRegister = 0;
    params[4].Constants.Num32BitValues = render_fp32_constants_words;
    UINT count = 5;
    if (with_diag) {
        params[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV; // u1 = diag
        params[5].Descriptor.ShaderRegister = 1;
        count = 6;
    }

    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxAnisotropy = 1;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
    sampler.MinLOD = 0;
    sampler.MaxLOD = 0;

    D3D12_ROOT_SIGNATURE_DESC desc{};
    desc.NumParameters = count;
    desc.pParameters = params;
    desc.NumStaticSamplers = 1;
    desc.pStaticSamplers = &sampler;
    return create_root_signature(device, desc);
}

// ---------- Independent binary64 reference tracer ----------

double eval_trilinear_64(const double k[8], const std::array<double, 3>& p) {
    const double x = p[0], y = p[1], z = p[2];
    return ((k[0] + k[1] * x) + (k[2] + k[4] * x) * y) +
           z * ((k[3] + k[5] * x) + (k[6] + k[7] * x) * y);
}

double eval_cubic_64(double c3, double c2, double c1, double c0, double u) {
    return ((c3 * u + c2) * u + c1) * u + c0;
}

std::array<double, 3> eval_grad_64(const double k[8], const std::array<double, 3>& p) {
    const double x = p[0], y = p[1], z = p[2];
    return {
        k[1] + k[4] * y + k[5] * z + k[7] * y * z,
        k[2] + k[4] * x + k[6] * z + k[7] * x * z,
        k[3] + k[5] * x + k[6] * y + k[7] * x * y,
    };
}

bool solve_cell_64(const double c[8], const std::array<double, 3>& a, const std::array<double, 3>& b,
                   bool from_void, bool& in_air, double& out_u, bool& out_solid_face) {
    double k[8]{};
    k[0] = c[0];
    k[1] = c[1] - c[0];
    k[2] = c[2] - c[0];
    k[3] = c[4] - c[0];
    k[4] = c[3] - c[1] - c[2] + c[0];
    k[5] = c[5] - c[1] - c[4] + c[0];
    k[6] = c[6] - c[2] - c[4] + c[0];
    k[7] = c[7] - c[3] - c[5] - c[6] + c[1] + c[2] + c[4] - c[0];

    const std::array<double, 3> d{b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const double c0 = eval_trilinear_64(k, a);
    const double f_end = eval_trilinear_64(k, b);

    if (c0 <= 0.0) {
        if (from_void) {
            out_u = 0.0;
            out_solid_face = (c0 < -1e-4);
            return true;
        }
        if (in_air && c0 >= -1e-6) {
            out_u = 0.0;
            out_solid_face = false;
            return true;
        }
    } else {
        in_air = true;
    }

    const auto ga = eval_grad_64(k, a);
    const double c1 = d[0] * ga[0] + d[1] * ga[1] + d[2] * ga[2];
    const double c2 = d[0] * d[1] * (k[4] + k[7] * a[2]) +
                      d[0] * d[2] * (k[5] + k[7] * a[1]) +
                      d[1] * d[2] * (k[6] + k[7] * a[0]);
    const double c3 = k[7] * d[0] * d[1] * d[2];

    std::array<double, 4> segs{0.0, 1.0, 1.0, 1.0};
    size_t seg_count = 1;
    if (std::abs(c3) > 1e-14) {
        const double disc = c2 * c2 - 3.0 * c3 * c1;
        if (disc > 0.0) {
            const double s = std::sqrt(disc);
            const double q = -(c2 + (c2 >= 0.0 ? s : -s));
            if (std::abs(q) > 0.0) {
                const double r0 = q / (3.0 * c3);
                const double r1 = c1 / q;
                const double r_lo = std::min(r0, r1);
                const double r_hi = std::max(r0, r1);
                if (r_lo > 0.0 && r_lo < 1.0) segs[seg_count++] = r_lo;
                if (r_hi > 0.0 && r_hi < 1.0 && r_hi > r_lo + 1e-14) segs[seg_count++] = r_hi;
            }
        }
    } else if (std::abs(c2) > 1e-14) {
        const double r = -c1 / (2.0 * c2);
        if (r > 0.0 && r < 1.0) segs[seg_count++] = r;
    }
    segs[seg_count] = 1.0;

    double ua = 0.0;
    double fa = c0;
    for (size_t s = 0; s < seg_count; ++s) {
        const double ub = segs[s + 1];
        const double fb = (s + 1 == seg_count) ? f_end : eval_cubic_64(c3, c2, c1, c0, ub);
        if (!in_air) {
            if (fb > 0.0) in_air = true;
            ua = ub;
            fa = fb;
            continue;
        }
        if (fa > 0.0 && fb <= 0.0) {
            double lo = ua, hi = ub;
            for (int iter = 0; iter < 54; ++iter) {
                const double mid = 0.5 * (lo + hi);
                const double fm = eval_cubic_64(c3, c2, c1, c0, mid);
                if (fm > 0.0) lo = mid;
                else hi = mid;
            }
            out_u = 0.5 * (lo + hi);
            out_solid_face = false;
            return true;
        }
        ua = ub;
        fa = fb;
    }
    return false;
}

} // namespace

CertifiedCacheHit trace_certified_cache_double(const sdf::CertifiedRenderScene& scene,
                                               std::array<double, 3> origin,
                                               std::array<double, 3> direction,
                                               double near_t,
                                               double far_t,
                                               std::array<double, 3> forward,
                                               std::array<double, 3> eye) {
    CertifiedCacheHit result{};
    const auto resident = scene.scene();
    const auto jobs = resident.jobs();
    if (jobs.empty()) return result;

    const double spacing = resident.bake().constants.spacing;
    const double inv_spacing = 1.0 / spacing;
    const auto first_brick = resident.first_brick();
    const auto grid = resident.grid_extent();
    const auto atlas_extent = resident.atlas_extent();
    const auto raw = scene.raw_atlas();
    const auto summaries = scene.summaries();
    const auto lookup = resident.lookup_table();

    std::array<double, 3> ray_o{}, ray_d{}, dom_lo{}, dom_hi{};
    for (size_t a = 0; a < 3; ++a) {
        ray_o[a] = origin[a] * inv_spacing;
        ray_d[a] = direction[a] * inv_spacing;
        dom_lo[a] = double(first_brick[a]) * 7.0;
        dom_hi[a] = double(first_brick[a] + int32_t(grid[a])) * 7.0;
    }

    double t_min[3]{-1e300, -1e300, -1e300};
    double t_max[3]{1e300, 1e300, 1e300};
    for (size_t a = 0; a < 3; ++a) {
        if (ray_d[a] == 0.0) {
            if (ray_o[a] < dom_lo[a] || ray_o[a] > dom_hi[a]) return result;
        } else {
            const double inv = 1.0 / ray_d[a];
            const double t0 = (dom_lo[a] - ray_o[a]) * inv;
            const double t1 = (dom_hi[a] - ray_o[a]) * inv;
            t_min[a] = std::min(t0, t1);
            t_max[a] = std::max(t0, t1);
        }
    }
    const double t_enter = std::max({near_t, t_min[0], t_min[1], t_min[2]});
    const double t_exit = std::min({far_t, t_max[0], t_max[1], t_max[2]});
    if (t_enter > t_exit) return result;

    std::array<int32_t, 3> step{}, brick_idx{};
    std::array<double, 3> inv_d{}, t_max_brick{};
    for (size_t a = 0; a < 3; ++a) {
        step[a] = ray_d[a] > 0.0 ? 1 : (ray_d[a] < 0.0 ? -1 : 0);
        inv_d[a] = step[a] != 0 ? (1.0 / ray_d[a]) : 0.0;
        const double p = ray_o[a] + t_enter * ray_d[a] - dom_lo[a];
        const int32_t b = int32_t(std::floor(p / 7.0));
        brick_idx[a] = std::clamp(b, 0, int32_t(grid[a]) - 1);
        t_max_brick[a] = step[a] != 0
            ? (double((first_brick[a] + brick_idx[a] + (step[a] > 0 ? 1 : 0)) * 7) - ray_o[a]) * inv_d[a]
            : 1e300;
    }

    double t_brick_in = t_enter;
    bool from_void = (t_enter > near_t);
    bool in_air = from_void;
    const uint32_t max_bsteps = grid[0] + grid[1] + grid[2] + 8u;

    for (uint32_t bs = 0; bs < max_bsteps; ++bs) {
        size_t next_b_axis = 0;
        double t_next_b = t_max_brick[0];
        if (t_max_brick[1] < t_next_b) { t_next_b = t_max_brick[1]; next_b_axis = 1; }
        if (t_max_brick[2] < t_next_b) { t_next_b = t_max_brick[2]; next_b_axis = 2; }
        const double t_brick_out = std::min(t_exit, std::max(t_brick_in, t_next_b));

        const size_t flat_brick = (size_t(brick_idx[2]) * grid[1] + size_t(brick_idx[1])) * grid[0] + size_t(brick_idx[0]);
        const uint32_t job_idx = lookup[flat_brick];
        if (job_idx == sdf::render_missing_job) {
            from_void = true;
            in_air = true;
        } else {
            const auto& summary = summaries[job_idx];
            if (summary.sign == sdf::RenderBrickSign::StrictPositive) {
                from_void = false;
                in_air = true;
            } else if (summary.sign == sdf::RenderBrickSign::StrictNegative) {
                if (from_void) {
                    result.hit = true;
                    result.solid_face = true;
                    result.hit_t = t_brick_in;
                    break;
                }
                from_void = false;
            } else {
                const auto& job = jobs[job_idx];
                std::array<double, 3> brick_origin_rel{}, t_max_cell{};
                std::array<int32_t, 3> cell_idx{};
                for (size_t a = 0; a < 3; ++a) {
                    const double b_lat = double((first_brick[a] + brick_idx[a]) * 7);
                    brick_origin_rel[a] = ray_o[a] - b_lat;
                    const double pb = std::clamp(brick_origin_rel[a] + t_brick_in * ray_d[a], 0.0, 7.0);
                    cell_idx[a] = std::clamp(int32_t(std::floor(pb)), 0, 6);
                    t_max_cell[a] = step[a] != 0
                        ? (double(cell_idx[a] + (step[a] > 0 ? 1 : 0)) - brick_origin_rel[a]) * inv_d[a]
                        : 1e300;
                }
                double t_cell_in = t_brick_in;
                for (uint32_t cs = 0; cs < 24u; ++cs) {
                    size_t next_c_axis = 0;
                    double t_next_c = t_max_cell[0];
                    if (t_max_cell[1] < t_next_c) { t_next_c = t_max_cell[1]; next_c_axis = 1; }
                    if (t_max_cell[2] < t_next_c) { t_next_c = t_max_cell[2]; next_c_axis = 2; }
                    const double t_cell_out = std::min(t_brick_out, std::max(t_cell_in, t_next_c));

                    double corners[8]{};
                    double cmin = 1e300, cmax = -1e300;
                    for (uint32_t corner = 0; corner < 8u; ++corner) {
                        const uint32_t x = job.atlas_base[0] + uint32_t(cell_idx[0]) + (corner & 1u);
                        const uint32_t y = job.atlas_base[1] + uint32_t(cell_idx[1]) + ((corner >> 1) & 1u);
                        const uint32_t z = job.atlas_base[2] + uint32_t(cell_idx[2]) + ((corner >> 2) & 1u);
                        const size_t offset = (size_t(z) * atlas_extent[1] + size_t(y)) * atlas_extent[0] + size_t(x);
                        const double v = std::max(-1.0, double(raw[offset]) / 32767.0);
                        corners[corner] = v;
                        cmin = std::min(cmin, v);
                        cmax = std::max(cmax, v);
                    }

                    if (cmin > 0.0) {
                        in_air = true;
                        from_void = false;
                    } else if (cmax < 0.0) {
                        if (from_void) {
                            result.hit = true;
                            result.solid_face = true;
                            result.hit_t = t_cell_in;
                            break;
                        }
                        from_void = false;
                    } else {
                        std::array<double, 3> p0{}, p1{};
                        for (size_t a = 0; a < 3; ++a) {
                            const double rel = brick_origin_rel[a] - double(cell_idx[a]);
                            p0[a] = std::clamp(rel + t_cell_in * ray_d[a], 0.0, 1.0);
                            p1[a] = std::clamp(rel + t_cell_out * ray_d[a], 0.0, 1.0);
                        }
                        double u = 0.0;
                        bool solid_face = false;
                        if (solve_cell_64(corners, p0, p1, from_void, in_air, u, solid_face)) {
                            result.hit = true;
                            result.solid_face = solid_face;
                            result.hit_t = t_cell_in + u * (t_cell_out - t_cell_in);
                            break;
                        }
                        from_void = false;
                    }

                    if (t_cell_out >= t_brick_out || step[next_c_axis] == 0) break;
                    t_cell_in = t_cell_out;
                    cell_idx[next_c_axis] += step[next_c_axis];
                    if (cell_idx[next_c_axis] < 0 || cell_idx[next_c_axis] >= 7) break;
                    t_max_cell[next_c_axis] =
                        (double(cell_idx[next_c_axis] + (step[next_c_axis] > 0 ? 1 : 0)) - brick_origin_rel[next_c_axis]) * inv_d[next_c_axis];
                }
                if (result.hit) break;
            }
        }

        if (t_brick_out >= t_exit || step[next_b_axis] == 0) break;
        t_brick_in = t_brick_out;
        brick_idx[next_b_axis] += step[next_b_axis];
        if (brick_idx[next_b_axis] < 0 || brick_idx[next_b_axis] >= int32_t(grid[next_b_axis])) break;
        t_max_brick[next_b_axis] =
            (double((first_brick[next_b_axis] + brick_idx[next_b_axis] + (step[next_b_axis] > 0 ? 1 : 0)) * 7) - ray_o[next_b_axis]) * inv_d[next_b_axis];
    }

    if (result.hit) {
        double depth = 0.0;
        for (size_t a = 0; a < 3; ++a) {
            const double world = origin[a] + result.hit_t * direction[a];
            depth += (world - eye[a]) * forward[a];
        }
        result.view_depth = depth;
    } else {
        result.hit_t = std::numeric_limits<double>::infinity();
        result.view_depth = std::numeric_limits<double>::infinity();
    }
    return result;
}

// ---------- Persistent GPU FastSceneRenderer ----------

struct FastSceneRenderer::Impl {
    bool owns_device = false;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    std::unique_ptr<void, decltype(&CloseHandle)> event{nullptr, CloseHandle};
    UINT64 fence_value = 0;

    ComPtr<ID3D12QueryHeap> clock;
    ComPtr<ID3D12Resource> ticks;
    uint64_t frequency = 0;

    ComPtr<ID3D12DescriptorHeap> heap;
    UINT descriptor_size = 0;
    // Slots: 0=atlas SRV, 1=matcap SRV, 2=frame UAV, 3=atlas UAV
    D3D12_CPU_DESCRIPTOR_HANDLE cpu_slot(UINT idx) const {
        return {heap->GetCPUDescriptorHandleForHeapStart().ptr + SIZE_T(idx) * descriptor_size};
    }
    D3D12_GPU_DESCRIPTOR_HANDLE gpu_slot(UINT idx) const {
        return {heap->GetGPUDescriptorHandleForHeapStart().ptr + UINT64(idx) * descriptor_size};
    }

    ComPtr<ID3D12RootSignature> bake_root, summary_root, render_root, diag_root;
    ComPtr<ID3D12PipelineState> bake_pso, summary_pso, render_pso, diag_pso;
    std::vector<uint8_t> bake_code;

    uint32_t frame_width = 0;
    uint32_t frame_height = 0;
    ComPtr<ID3D12Resource> frame_tex;
    D3D12_RESOURCE_STATES frame_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

    ComPtr<ID3D12Resource> matcap_tex;
    D3D12_RESOURCE_STATES matcap_state = D3D12_RESOURCE_STATE_COPY_DEST;
    ComPtr<ID3D12Resource> matcap_upload;
    std::vector<uint8_t> cached_matcap;

    std::array<uint32_t, 3> atlas_extent{};
    ComPtr<ID3D12Resource> atlas_tex;
    D3D12_RESOURCE_STATES atlas_state = D3D12_RESOURCE_STATE_COMMON;
    ComPtr<ID3D12Resource> atlas_upload;
    size_t atlas_upload_cap = 0;

    ComPtr<ID3D12Resource> bake_input_upload, bake_input, bake_status;
    D3D12_RESOURCE_STATES bake_input_state = D3D12_RESOURCE_STATE_COMMON;
    size_t bake_input_cap = 0, bake_status_cap = 0;

    ComPtr<ID3D12Resource> scene_meta_upload, scene_meta;
    D3D12_RESOURCE_STATES scene_meta_state = D3D12_RESOURCE_STATE_COMMON;
    size_t scene_meta_cap = 0;

    ComPtr<ID3D12Resource> summaries_buf, summaries_readback;
    D3D12_RESOURCE_STATES summaries_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    size_t summaries_cap = 0;

    ComPtr<ID3D12Resource> frame_readback;
    size_t frame_readback_cap = 0;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT frame_footprint{};

    ComPtr<ID3D12Resource> diag_buf, diag_readback;
    size_t diag_cap = 0;

    // Scene geometry parameters pushed to render_fp32 constants
    std::array<int32_t, 3> first_brick{};
    std::array<uint32_t, 3> grid_extent{};
    float scene_spacing = 1.0f;
    float scene_band = 1.0f;
    uint32_t job_count = 0;
    uint32_t jobs_offset = 0;
    uint32_t lookup_offset = 0;

    Impl(ID3D12Device* ext_device, ID3D12CommandQueue* ext_queue,
         uint32_t w, uint32_t h, std::span<const uint8_t> bake_bytecode)
        : frame_width(w), frame_height(h), bake_code(bake_bytecode.begin(), bake_bytecode.end()) {
        if (!w || !h) throw std::invalid_argument("FastSceneRenderer requires non-zero dimensions");
        if (ext_device) {
            owns_device = false;
            device = ext_device;
            queue = ext_queue;
            if (!queue) throw std::invalid_argument("FastSceneRenderer requires command queue with external device");
        } else {
            owns_device = true;
            device = hardware_device();
            D3D12_COMMAND_QUEUE_DESC qdesc{};
            qdesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            check(device->CreateCommandQueue(&qdesc, IID_PPV_ARGS(&queue)), "CreateCommandQueue(FastFP32)");
        }

        check_format_uav_srv(device.Get(), DXGI_FORMAT_R16_SNORM, D3D12_FORMAT_SUPPORT1_TEXTURE3D, "R16_SNORM");
        check_format_uav_srv(device.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_FORMAT_SUPPORT1_TEXTURE2D, "R8G8B8A8_UNORM");

        check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "CreateAllocator(FastFP32)");
        check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)), "CreateList(FastFP32)");
        check(list->Close(), "Close(FastFP32 init)");
        check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "CreateFence(FastFP32)");
        event.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
        if (!event) throw std::runtime_error("Cannot create FastFP32 fence event");

        D3D12_QUERY_HEAP_DESC query_desc{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 8, 0};
        check(device->CreateQueryHeap(&query_desc, IID_PPV_ARGS(&clock)), "CreateQueryHeap(FastFP32)");
        check(queue->GetTimestampFrequency(&frequency), "GetTimestampFrequency(FastFP32)");
        if (!frequency) throw std::runtime_error("Invalid FastFP32 timestamp frequency");
        ticks = buffer(device.Get(), 8 * sizeof(UINT64), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);

        D3D12_DESCRIPTOR_HEAP_DESC heap_desc{};
        heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        heap_desc.NumDescriptors = 4;
        heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        check(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&heap)), "CreateDescriptorHeap(FastFP32)");
        descriptor_size = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

        summary_root = create_summary_root(device.Get());
        render_root = create_render_root(device.Get(), false);
        diag_root = create_render_root(device.Get(), true);
        summary_pso = compute_pipeline(device.Get(), summary_root.Get(), brick_summary_fp32_bytecode);
        render_pso = compute_pipeline(device.Get(), render_root.Get(), render_fp32_bytecode);
        diag_pso = compute_pipeline(device.Get(), diag_root.Get(), render_fp32_diag_bytecode);
        if (!bake_code.empty()) {
            bake_root = create_bake_root(device.Get());
            bake_pso = compute_pipeline(device.Get(), bake_root.Get(), bake_code);
        }

        // Persistent output RGBA UAV texture
        D3D12_RESOURCE_DESC frame_desc{};
        frame_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        frame_desc.Width = frame_width;
        frame_desc.Height = frame_height;
        frame_desc.DepthOrArraySize = 1;
        frame_desc.MipLevels = 1;
        frame_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        frame_desc.SampleDesc.Count = 1;
        frame_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        frame_tex = resource(device.Get(), frame_desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        frame_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

        D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
        uav.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        device->CreateUnorderedAccessView(frame_tex.Get(), nullptr, &uav, cpu_slot(2));

        // Persistent matcap 64x64 texture
        D3D12_RESOURCE_DESC matcap_desc{};
        matcap_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        matcap_desc.Width = 64;
        matcap_desc.Height = 64;
        matcap_desc.DepthOrArraySize = 1;
        matcap_desc.MipLevels = 1;
        matcap_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        matcap_desc.SampleDesc.Count = 1;
        matcap_tex = resource(device.Get(), matcap_desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);

        D3D12_SHADER_RESOURCE_VIEW_DESC msrv{};
        msrv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        msrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        msrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        msrv.Texture2D.MipLevels = 1;
        device->CreateShaderResourceView(matcap_tex.Get(), &msrv, cpu_slot(1));

        UINT64 matcap_bytes = 0;
        device->GetCopyableFootprints(&matcap_desc, 0, 1, 0, nullptr, nullptr, nullptr, &matcap_bytes);
        matcap_upload = buffer(device.Get(), matcap_bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    }

    void ensure_atlas(std::array<uint32_t, 3> extent) {
        if (atlas_tex && atlas_extent == extent) return;
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
        desc.Width = extent[0];
        desc.Height = extent[1];
        desc.DepthOrArraySize = UINT16(extent[2]);
        desc.MipLevels = 1;
        desc.Format = DXGI_FORMAT_R16_SNORM;
        desc.SampleDesc.Count = 1;
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        atlas_tex = resource(device.Get(), desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        atlas_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        atlas_extent = extent;

        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = DXGI_FORMAT_R16_SNORM;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture3D.MipLevels = 1;
        device->CreateShaderResourceView(atlas_tex.Get(), &srv, cpu_slot(0));

        D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
        uav.Format = DXGI_FORMAT_R16_SNORM;
        uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
        uav.Texture3D.WSize = extent[2];
        device->CreateUnorderedAccessView(atlas_tex.Get(), nullptr, &uav, cpu_slot(3));
    }

    void ensure_scene_meta(size_t needed) {
        if (scene_meta && scene_meta_cap >= needed) return;
        const size_t cap = std::max(needed, size_t{65536});
        scene_meta_upload = buffer(device.Get(), cap, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        scene_meta = buffer(device.Get(), cap, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON);
        scene_meta_state = D3D12_RESOURCE_STATE_COMMON;
        scene_meta_cap = cap;
    }

    void ensure_summaries(size_t needed) {
        if (summaries_buf && summaries_cap >= needed) return;
        const size_t cap = std::max(needed, size_t{4096});
        summaries_buf = buffer(device.Get(), cap, D3D12_HEAP_TYPE_DEFAULT,
                               D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        summaries_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        summaries_readback = buffer(device.Get(), cap, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
        summaries_cap = cap;
    }

    void ensure_bake_buffers(size_t input_needed, size_t status_needed) {
        if (!bake_input || bake_input_cap < input_needed) {
            const size_t cap = std::max(input_needed, size_t{65536});
            bake_input_upload = buffer(device.Get(), cap, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
            bake_input = buffer(device.Get(), cap, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON);
            bake_input_state = D3D12_RESOURCE_STATE_COMMON;
            bake_input_cap = cap;
        }
        if (!bake_status || bake_status_cap < status_needed) {
            const size_t cap = std::max(status_needed, size_t{4096});
            bake_status = buffer(device.Get(), cap, D3D12_HEAP_TYPE_DEFAULT,
                                 D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            bake_status_cap = cap;
        }
    }

    static void set_state(ID3D12GraphicsCommandList* l, ID3D12Resource* r,
                          D3D12_RESOURCE_STATES& current, D3D12_RESOURCE_STATES target) {
        if (current != target) {
            transition(l, r, current, target);
            current = target;
        }
    }

    void ensure_diag_buffers() {
        const size_t needed = size_t(frame_width) * frame_height * render_fp32_diag_bytes;
        if (!diag_buf || diag_cap < needed) {
            diag_buf = buffer(device.Get(), needed, D3D12_HEAP_TYPE_DEFAULT,
                              D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            diag_readback = buffer(device.Get(), needed, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
            diag_cap = needed;
        }
    }

    void ensure_frame_readback() {
        if (frame_readback) return;
        const auto desc = frame_tex->GetDesc();
        UINT64 bytes = 0;
        device->GetCopyableFootprints(&desc, 0, 1, 0, &frame_footprint, nullptr, nullptr, &bytes);
        frame_readback_cap = size_t(bytes);
        frame_readback = buffer(device.Get(), bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    }

    template <class Fn>
    std::array<double, 4> submit_timed(UINT query_pairs, Fn&& record, BenchGpuBudget* budget) {
        check(allocator->Reset(), "Reset(FastFP32 alloc)");
        check(list->Reset(allocator.Get(), nullptr), "Reset(FastFP32 list)");
        record(list.Get());
        if (query_pairs > 0) {
            list->ResolveQueryData(clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, query_pairs * 2, ticks.Get(), 0);
        }
        check(list->Close(), "Close(FastFP32 list)");

        ID3D12CommandList* cmd[] = {list.Get()};
        const auto submitted = Clock::now();
        queue->ExecuteCommandLists(1, cmd);
        check(queue->Signal(fence.Get(), ++fence_value), "Signal(FastFP32)");
        check(fence->SetEventOnCompletion(fence_value, event.get()), "SetEventOnCompletion(FastFP32)");
        if (budget) wait_for_bench_fence(event.get());
        else WaitForSingleObject(event.get(), INFINITE);
        check(device->GetDeviceRemovedReason(), "FastFP32 device removed");

        std::array<double, 4> ms{};
        double total_gpu = 0.0;
        if (query_pairs > 0) {
            void* mapped = nullptr;
            const D3D12_RANGE range{0, query_pairs * 2 * sizeof(UINT64)};
            check(ticks->Map(0, &range, &mapped), "Map(FastFP32 ticks)");
            const auto* q = static_cast<const UINT64*>(mapped);
            for (UINT i = 0; i < query_pairs; ++i) {
                ms[i] = double(q[i * 2 + 1] - q[i * 2]) * 1000.0 / double(frequency);
                total_gpu += ms[i];
            }
            const D3D12_RANGE empty{0, 0};
            ticks->Unmap(0, &empty);
        }
        if (budget) {
            const double rest = budget->after_batch(total_gpu, elapsed_ms(submitted));
            if (rest > 0.0) std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(rest));
        }
        return ms;
    }

    void stage_matcap(std::span<const uint8_t> matcap_rgba, bool& need_matcap_copy) {
        if (matcap_rgba.size() != 64u * 64u * 4u)
            throw std::runtime_error("Matcap must be 64x64 RGBA8");
        if (cached_matcap.size() == matcap_rgba.size() &&
            std::equal(cached_matcap.begin(), cached_matcap.end(), matcap_rgba.begin())) {
            need_matcap_copy = false;
            return;
        }
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        const auto desc = matcap_tex->GetDesc();
        device->GetCopyableFootprints(&desc, 0, 1, 0, &fp, nullptr, nullptr, nullptr);
        void* mapped = nullptr;
        const D3D12_RANGE empty{0, 0};
        check(matcap_upload->Map(0, &empty, &mapped), "Map(matcap upload)");
        auto* dst = static_cast<uint8_t*>(mapped) + fp.Offset;
        for (uint32_t y = 0; y < 64u; ++y) {
            std::memcpy(dst + size_t(y) * fp.Footprint.RowPitch, matcap_rgba.data() + size_t(y) * 64u * 4u, 64u * 4u);
        }
        matcap_upload->Unmap(0, nullptr);
        cached_matcap.assign(matcap_rgba.begin(), matcap_rgba.end());
        need_matcap_copy = true;
    }

    void stage_scene_metadata(const sdf::ResidentRenderScene& scene) {
        const auto jobs = scene.jobs();
        const auto lookup = scene.lookup_table();
        first_brick = scene.first_brick();
        grid_extent = scene.grid_extent();
        scene_spacing = scene.bake().constants.spacing;
        scene_band = scene.bake().constants.band;
        job_count = uint32_t(jobs.size());
        jobs_offset = 0;
        lookup_offset = uint32_t(jobs.size() * sizeof(sdf::AtlasBakeJob));
        const size_t total_meta = align_up_size(size_t(lookup_offset) + lookup.size() * sizeof(uint32_t), 256);
        ensure_scene_meta(total_meta);

        std::vector<std::byte> meta(total_meta, std::byte{0});
        for (size_t i = 0; i < jobs.size(); ++i) {
            std::memcpy(meta.data() + i * sizeof(sdf::AtlasBakeJob), &jobs[i], sizeof(sdf::AtlasBakeJob));
        }
        if (!lookup.empty()) {
            std::memcpy(meta.data() + lookup_offset, lookup.data(), lookup.size() * sizeof(uint32_t));
        }
        upload(scene_meta_upload.Get(), meta.data(), total_meta);
        ensure_summaries(std::max<size_t>(1, jobs.size()) * 12u);
    }

    RenderFp32Constants fill_constants(const RenderFp32Constants& cam) const {
        RenderFp32Constants out = cam;
        out.width = frame_width;
        out.height = frame_height;
        out.spacing = scene_spacing;
        out.firstBrickX = first_brick[0];
        out.firstBrickY = first_brick[1];
        out.firstBrickZ = first_brick[2];
        out.band = scene_band;
        out.gridExtentX = grid_extent[0];
        out.gridExtentY = grid_extent[1];
        out.gridExtentZ = grid_extent[2];
        out.jobCount = job_count;
        out.jobsOffset = jobs_offset;
        out.lookupOffset = lookup_offset;
        out.summariesOffset = 0u;
        return out;
    }
};

FastSceneRenderer::FastSceneRenderer(uint32_t frame_width, uint32_t frame_height,
                                     std::span<const uint8_t> bake_bytecode)
    : impl_(std::make_unique<Impl>(nullptr, nullptr, frame_width, frame_height, bake_bytecode)) {}

FastSceneRenderer::FastSceneRenderer(ID3D12Device* device, ID3D12CommandQueue* direct_queue,
                                     uint32_t frame_width, uint32_t frame_height,
                                     std::span<const uint8_t> bake_bytecode)
    : impl_(std::make_unique<Impl>(device, direct_queue, frame_width, frame_height, bake_bytecode)) {}

FastSceneRenderer::~FastSceneRenderer() = default;

uint32_t FastSceneRenderer::width() const noexcept { return impl_->frame_width; }
uint32_t FastSceneRenderer::height() const noexcept { return impl_->frame_height; }

FastSceneStats FastSceneRenderer::update_scene_gpu(const sdf::ResidentRenderScene& scene,
                                                   std::span<const uint8_t> matcap_rgba,
                                                   BenchGpuBudget* budget) {
    if (!impl_->bake_pso) throw std::logic_error("FastSceneRenderer was created without bake bytecode");
    const auto extent = scene.atlas_extent();
    const auto& bake = scene.bake();
    const auto jobs = scene.jobs();

    impl_->ensure_atlas(extent);
    impl_->stage_scene_metadata(scene);

    bool need_matcap_copy = false;
    impl_->stage_matcap(matcap_rgba, need_matcap_copy);

    const size_t status_bytes = size_t(bake.constants.sample_count + std::max<uint32_t>(1, impl_->job_count)) * sizeof(uint32_t);
    impl_->ensure_bake_buffers(std::max<size_t>(256, bake.bytes.size()), status_bytes);
    if (!bake.bytes.empty()) {
        upload(impl_->bake_input_upload.Get(), bake.bytes.data(), bake.bytes.size());
    }

    const size_t meta_bytes = size_t(impl_->lookup_offset) + scene.lookup_table().size() * sizeof(uint32_t);
    const auto bake_consts = std::bit_cast<std::array<uint32_t, 8>>(bake.constants);
    const BrickSummaryConstants sum_consts{impl_->job_count, 0u, 0u, 0u};

    const auto gpu_ms = impl_->submit_timed(3, [&](ID3D12GraphicsCommandList* l) {
        // Pair 0: uploads
        l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
        if (!bake.bytes.empty()) {
            impl_->set_state(l, impl_->bake_input.Get(), impl_->bake_input_state, D3D12_RESOURCE_STATE_COPY_DEST);
            l->CopyBufferRegion(impl_->bake_input.Get(), 0, impl_->bake_input_upload.Get(), 0, bake.bytes.size());
            impl_->set_state(l, impl_->bake_input.Get(), impl_->bake_input_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        if (meta_bytes > 0) {
            impl_->set_state(l, impl_->scene_meta.Get(), impl_->scene_meta_state, D3D12_RESOURCE_STATE_COPY_DEST);
            l->CopyBufferRegion(impl_->scene_meta.Get(), 0, impl_->scene_meta_upload.Get(), 0, meta_bytes);
            impl_->set_state(l, impl_->scene_meta.Get(), impl_->scene_meta_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        if (need_matcap_copy) {
            impl_->set_state(l, impl_->matcap_tex.Get(), impl_->matcap_state, D3D12_RESOURCE_STATE_COPY_DEST);
            D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
            const auto desc = impl_->matcap_tex->GetDesc();
            impl_->device->GetCopyableFootprints(&desc, 0, 1, 0, &fp, nullptr, nullptr, nullptr);
            D3D12_TEXTURE_COPY_LOCATION dst{impl_->matcap_tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
            D3D12_TEXTURE_COPY_LOCATION src{impl_->matcap_upload.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, fp};
            l->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
            impl_->set_state(l, impl_->matcap_tex.Get(), impl_->matcap_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        impl_->set_state(l, impl_->atlas_tex.Get(), impl_->atlas_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);

        ID3D12DescriptorHeap* heaps[] = {impl_->heap.Get()};
        l->SetDescriptorHeaps(1, heaps);

        // Pair 1: GPU BAKE
        l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2);
        if (!jobs.empty()) {
            l->SetPipelineState(impl_->bake_pso.Get());
            l->SetComputeRootSignature(impl_->bake_root.Get());
            l->SetComputeRootShaderResourceView(0, impl_->bake_input->GetGPUVirtualAddress());
            l->SetComputeRootDescriptorTable(1, impl_->gpu_slot(3));
            l->SetComputeRootUnorderedAccessView(2, impl_->bake_status->GetGPUVirtualAddress());
            l->SetComputeRoot32BitConstants(3, 8, bake_consts.data(), 0);
            l->Dispatch(UINT(jobs.size()), 1, 1);
        }
        impl_->set_state(l, impl_->atlas_tex.Get(), impl_->atlas_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 3);

        // Pair 2: GPU BrickSummary directly from VRAM atlas
        l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 4);
        if (!jobs.empty()) {
            impl_->set_state(l, impl_->summaries_buf.Get(), impl_->summaries_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            l->SetPipelineState(impl_->summary_pso.Get());
            l->SetComputeRootSignature(impl_->summary_root.Get());
            l->SetComputeRootShaderResourceView(0, impl_->scene_meta->GetGPUVirtualAddress());
            l->SetComputeRootDescriptorTable(1, impl_->gpu_slot(0));
            l->SetComputeRootUnorderedAccessView(2, impl_->summaries_buf->GetGPUVirtualAddress());
            l->SetComputeRoot32BitConstants(3, render_fp32_summary_constants_words, &sum_consts, 0);
            l->Dispatch(UINT(jobs.size()), 1, 1);
            impl_->set_state(l, impl_->summaries_buf.Get(), impl_->summaries_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 5);
    }, budget);

    return FastSceneStats{gpu_ms[1], gpu_ms[2], gpu_ms[0]};
}

FastSceneStats FastSceneRenderer::upload_certified_scene(const sdf::PackedCameraScene& packed,
                                                         std::span<const uint8_t> matcap_rgba,
                                                         bool compute_gpu_summaries,
                                                         std::vector<sdf::RenderBrickSummary>* out_gpu_summaries,
                                                         BenchGpuBudget* budget) {
    const auto& snap = packed.snapshot();
    const auto resident = snap.scene();
    const auto extent = resident.atlas_extent();
    const auto raw = snap.raw_atlas();
    const auto jobs = resident.jobs();

    impl_->ensure_atlas(extent);
    impl_->stage_scene_metadata(resident);

    bool need_matcap_copy = false;
    impl_->stage_matcap(matcap_rgba, need_matcap_copy);

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT atlas_fp{};
    UINT rows = 0;
    UINT64 row_bytes = 0, atlas_bytes = 0;
    const auto atlas_desc = impl_->atlas_tex->GetDesc();
    impl_->device->GetCopyableFootprints(&atlas_desc, 0, 1, 0, &atlas_fp, &rows, &row_bytes, &atlas_bytes);
    if (!impl_->atlas_upload || impl_->atlas_upload_cap < atlas_bytes) {
        impl_->atlas_upload = buffer(impl_->device.Get(), atlas_bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        impl_->atlas_upload_cap = size_t(atlas_bytes);
    }

    if (!raw.empty()) {
        void* mapped = nullptr;
        const D3D12_RANGE empty{0, 0};
        check(impl_->atlas_upload->Map(0, &empty, &mapped), "Map(certified atlas upload)");
        auto* dst = static_cast<std::byte*>(mapped) + atlas_fp.Offset;
        const size_t slice_pitch = size_t(atlas_fp.Footprint.RowPitch) * rows;
        for (uint32_t z = 0; z < extent[2]; ++z) {
            for (uint32_t y = 0; y < extent[1]; ++y) {
                const size_t src_off = (size_t(z) * extent[1] + y) * extent[0];
                const size_t dst_off = size_t(z) * slice_pitch + size_t(y) * atlas_fp.Footprint.RowPitch;
                std::memcpy(dst + dst_off, raw.data() + src_off, size_t(row_bytes));
            }
        }
        impl_->atlas_upload->Unmap(0, nullptr);
    }

    const size_t meta_bytes = size_t(impl_->lookup_offset) + resident.lookup_table().size() * sizeof(uint32_t);
    const BrickSummaryConstants sum_consts{impl_->job_count, 0u, 0u, 0u};

    ComPtr<ID3D12Resource> cpu_sum_upload;
    std::vector<uint32_t> cpu_sum_words;
    if (!compute_gpu_summaries && !jobs.empty()) {
        const auto cpu_sums = snap.summaries();
        cpu_sum_words.resize(cpu_sums.size() * 3);
        for (size_t i = 0; i < cpu_sums.size(); ++i) {
            cpu_sum_words[i * 3 + 0] = uint32_t(int32_t(cpu_sums[i].minimum));
            cpu_sum_words[i * 3 + 1] = uint32_t(int32_t(cpu_sums[i].maximum));
            cpu_sum_words[i * 3 + 2] = uint32_t(cpu_sums[i].sign);
        }
        cpu_sum_upload = buffer(impl_->device.Get(), cpu_sum_words.size() * sizeof(uint32_t),
                                D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        upload(cpu_sum_upload.Get(), cpu_sum_words.data(), cpu_sum_words.size() * sizeof(uint32_t));
    }

    const auto gpu_ms = impl_->submit_timed(2, [&](ID3D12GraphicsCommandList* l) {
        l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
        if (meta_bytes > 0) {
            impl_->set_state(l, impl_->scene_meta.Get(), impl_->scene_meta_state, D3D12_RESOURCE_STATE_COPY_DEST);
            l->CopyBufferRegion(impl_->scene_meta.Get(), 0, impl_->scene_meta_upload.Get(), 0, meta_bytes);
            impl_->set_state(l, impl_->scene_meta.Get(), impl_->scene_meta_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        if (need_matcap_copy) {
            impl_->set_state(l, impl_->matcap_tex.Get(), impl_->matcap_state, D3D12_RESOURCE_STATE_COPY_DEST);
            D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
            const auto desc = impl_->matcap_tex->GetDesc();
            impl_->device->GetCopyableFootprints(&desc, 0, 1, 0, &fp, nullptr, nullptr, nullptr);
            D3D12_TEXTURE_COPY_LOCATION dst{impl_->matcap_tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
            D3D12_TEXTURE_COPY_LOCATION src{impl_->matcap_upload.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, fp};
            l->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
            impl_->set_state(l, impl_->matcap_tex.Get(), impl_->matcap_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        if (!raw.empty()) {
            impl_->set_state(l, impl_->atlas_tex.Get(), impl_->atlas_state, D3D12_RESOURCE_STATE_COPY_DEST);
            D3D12_TEXTURE_COPY_LOCATION dst{impl_->atlas_tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
            D3D12_TEXTURE_COPY_LOCATION src{impl_->atlas_upload.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, atlas_fp};
            l->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
            impl_->set_state(l, impl_->atlas_tex.Get(), impl_->atlas_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        if (!compute_gpu_summaries && cpu_sum_upload) {
            impl_->set_state(l, impl_->summaries_buf.Get(), impl_->summaries_state, D3D12_RESOURCE_STATE_COPY_DEST);
            l->CopyBufferRegion(impl_->summaries_buf.Get(), 0, cpu_sum_upload.Get(), 0, cpu_sum_words.size() * sizeof(uint32_t));
            impl_->set_state(l, impl_->summaries_buf.Get(), impl_->summaries_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);

        l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2);
        if (compute_gpu_summaries && !jobs.empty()) {
            impl_->set_state(l, impl_->summaries_buf.Get(), impl_->summaries_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            ID3D12DescriptorHeap* heaps[] = {impl_->heap.Get()};
            l->SetDescriptorHeaps(1, heaps);
            l->SetPipelineState(impl_->summary_pso.Get());
            l->SetComputeRootSignature(impl_->summary_root.Get());
            l->SetComputeRootShaderResourceView(0, impl_->scene_meta->GetGPUVirtualAddress());
            l->SetComputeRootDescriptorTable(1, impl_->gpu_slot(0));
            l->SetComputeRootUnorderedAccessView(2, impl_->summaries_buf->GetGPUVirtualAddress());
            l->SetComputeRoot32BitConstants(3, render_fp32_summary_constants_words, &sum_consts, 0);
            l->Dispatch(UINT(jobs.size()), 1, 1);
            if (out_gpu_summaries) {
                impl_->set_state(l, impl_->summaries_buf.Get(), impl_->summaries_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
                l->CopyBufferRegion(impl_->summaries_readback.Get(), 0, impl_->summaries_buf.Get(), 0, jobs.size() * 12u);
                impl_->set_state(l, impl_->summaries_buf.Get(), impl_->summaries_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            } else {
                impl_->set_state(l, impl_->summaries_buf.Get(), impl_->summaries_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            }
        }
        l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 3);
    }, budget);

    if (compute_gpu_summaries && out_gpu_summaries && !jobs.empty()) {
        out_gpu_summaries->resize(jobs.size());
        void* mapped = nullptr;
        const D3D12_RANGE range{0, jobs.size() * 12u};
        check(impl_->summaries_readback->Map(0, &range, &mapped), "Map(GPU summaries readback)");
        const auto* w = static_cast<const uint32_t*>(mapped);
        for (size_t i = 0; i < jobs.size(); ++i) {
            (*out_gpu_summaries)[i].minimum = int16_t(int32_t(w[i * 3 + 0]));
            (*out_gpu_summaries)[i].maximum = int16_t(int32_t(w[i * 3 + 1]));
            (*out_gpu_summaries)[i].sign = sdf::RenderBrickSign(w[i * 3 + 2]);
        }
        const D3D12_RANGE empty{0, 0};
        impl_->summaries_readback->Unmap(0, &empty);
    }

    return FastSceneStats{0.0, gpu_ms[1], gpu_ms[0]};
}

FastFrameStats FastSceneRenderer::render(const RenderFp32Constants& camera_and_debug,
                                         bool copy_to_swapchain,
                                         IDXGISwapChain3* swapchain,
                                         BenchGpuBudget* budget) {
    const RenderFp32Constants constants = impl_->fill_constants(camera_and_debug);
    const UINT gx = (impl_->frame_width + 7u) / 8u;
    const UINT gy = (impl_->frame_height + 7u) / 8u;

    ComPtr<ID3D12Resource> backbuffer;
    if (copy_to_swapchain) {
        if (!swapchain) throw std::invalid_argument("copy_to_swapchain requires IDXGISwapChain3");
        check(swapchain->GetBuffer(swapchain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&backbuffer)),
              "GetBuffer(FastFP32 swapchain)");
    }

    const auto ms = impl_->submit_timed(copy_to_swapchain ? 2u : 1u, [&](ID3D12GraphicsCommandList* l) {
        if (impl_->frame_state != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
            transition(l, impl_->frame_tex.Get(), impl_->frame_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            impl_->frame_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        }
        ID3D12DescriptorHeap* heaps[] = {impl_->heap.Get()};
        l->SetDescriptorHeaps(1, heaps);

        l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
        l->SetPipelineState(impl_->render_pso.Get());
        l->SetComputeRootSignature(impl_->render_root.Get());
        l->SetComputeRootShaderResourceView(0, impl_->scene_meta->GetGPUVirtualAddress());
        l->SetComputeRootDescriptorTable(1, impl_->gpu_slot(0));
        l->SetComputeRootShaderResourceView(2, impl_->summaries_buf->GetGPUVirtualAddress());
        l->SetComputeRootDescriptorTable(3, impl_->gpu_slot(2));
        l->SetComputeRoot32BitConstants(4, render_fp32_constants_words, &constants, 0);
        l->Dispatch(gx, gy, 1);
        l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);

        if (copy_to_swapchain) {
            l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2);
            transition(l, impl_->frame_tex.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
            impl_->frame_state = D3D12_RESOURCE_STATE_COPY_SOURCE;
            transition(l, backbuffer.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
            l->CopyResource(backbuffer.Get(), impl_->frame_tex.Get());
            transition(l, backbuffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
            l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 3);
        }
    }, budget);

    if (copy_to_swapchain) {
        check(swapchain->Present(0, 0), "Present(FastFP32)");
    }

    return FastFrameStats{ms[0], copy_to_swapchain ? ms[1] : 0.0, 0.0};
}

FastFrameStats FastSceneRenderer::render_diagnostic(const RenderFp32Constants& camera_and_debug,
                                                    std::vector<uint8_t>* out_rgba,
                                                    std::vector<FastDiagPixel>* out_diag,
                                                    IDXGISwapChain3* swapchain,
                                                    BenchGpuBudget* budget) {
    const RenderFp32Constants constants = impl_->fill_constants(camera_and_debug);
    const UINT gx = (impl_->frame_width + 7u) / 8u;
    const UINT gy = (impl_->frame_height + 7u) / 8u;
    if (out_diag) impl_->ensure_diag_buffers();
    else if (!impl_->diag_buf) impl_->ensure_diag_buffers(); // diag shader always binds u1
    if (out_rgba) impl_->ensure_frame_readback();

    ComPtr<ID3D12Resource> backbuffer;
    if (swapchain) {
        check(swapchain->GetBuffer(swapchain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&backbuffer)),
              "GetBuffer(FastFP32 diag swapchain)");
    }

    const size_t diag_bytes = size_t(impl_->frame_width) * impl_->frame_height * render_fp32_diag_bytes;
    const auto ms = impl_->submit_timed(swapchain ? 2u : 1u, [&](ID3D12GraphicsCommandList* l) {
        if (impl_->frame_state != D3D12_RESOURCE_STATE_UNORDERED_ACCESS) {
            transition(l, impl_->frame_tex.Get(), impl_->frame_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            impl_->frame_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        }
        ID3D12DescriptorHeap* heaps[] = {impl_->heap.Get()};
        l->SetDescriptorHeaps(1, heaps);

        l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
        l->SetPipelineState(impl_->diag_pso.Get());
        l->SetComputeRootSignature(impl_->diag_root.Get());
        l->SetComputeRootShaderResourceView(0, impl_->scene_meta->GetGPUVirtualAddress());
        l->SetComputeRootDescriptorTable(1, impl_->gpu_slot(0));
        l->SetComputeRootShaderResourceView(2, impl_->summaries_buf->GetGPUVirtualAddress());
        l->SetComputeRootDescriptorTable(3, impl_->gpu_slot(2));
        l->SetComputeRoot32BitConstants(4, render_fp32_constants_words, &constants, 0);
        l->SetComputeRootUnorderedAccessView(5, impl_->diag_buf->GetGPUVirtualAddress());
        l->Dispatch(gx, gy, 1);
        l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);

        if (swapchain || out_rgba) {
            if (swapchain) l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 2);
            transition(l, impl_->frame_tex.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
            impl_->frame_state = D3D12_RESOURCE_STATE_COPY_SOURCE;
            if (swapchain) {
                transition(l, backbuffer.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
                l->CopyResource(backbuffer.Get(), impl_->frame_tex.Get());
                transition(l, backbuffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
            }
            if (out_rgba) {
                D3D12_TEXTURE_COPY_LOCATION src{impl_->frame_tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
                D3D12_TEXTURE_COPY_LOCATION dst{impl_->frame_readback.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, impl_->frame_footprint};
                l->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
            }
            if (swapchain) l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 3);
        }
        if (out_diag) {
            transition(l, impl_->diag_buf.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
            l->CopyBufferRegion(impl_->diag_readback.Get(), 0, impl_->diag_buf.Get(), 0, diag_bytes);
            transition(l, impl_->diag_buf.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
    }, budget);

    if (swapchain) {
        check(swapchain->Present(0, 0), "Present(FastFP32 diag)");
    }

    const D3D12_RANGE empty{0, 0};
    if (out_rgba) {
        const size_t row_bytes = size_t(impl_->frame_width) * 4u;
        const size_t pitch = impl_->frame_footprint.Footprint.RowPitch;
        const D3D12_RANGE range{SIZE_T(impl_->frame_footprint.Offset),
                                SIZE_T(impl_->frame_footprint.Offset + pitch * (impl_->frame_height - 1) + row_bytes)};
        void* mapped = nullptr;
        check(impl_->frame_readback->Map(0, &range, &mapped), "Map(FastFP32 rgba readback)");
        out_rgba->resize(size_t(impl_->frame_width) * impl_->frame_height * 4u);
        const auto* src = static_cast<const uint8_t*>(mapped) + impl_->frame_footprint.Offset;
        for (uint32_t y = 0; y < impl_->frame_height; ++y) {
            std::memcpy(out_rgba->data() + size_t(y) * row_bytes, src + size_t(y) * pitch, row_bytes);
        }
        impl_->frame_readback->Unmap(0, &empty);
    }

    if (out_diag) {
        const D3D12_RANGE range{0, diag_bytes};
        void* mapped = nullptr;
        check(impl_->diag_readback->Map(0, &range, &mapped), "Map(FastFP32 diag readback)");
        out_diag->resize(size_t(impl_->frame_width) * impl_->frame_height);
        std::memcpy(out_diag->data(), mapped, diag_bytes);
        impl_->diag_readback->Unmap(0, &empty);
    }

    return FastFrameStats{ms[0], swapchain ? ms[1] : 0.0, ms[0]};
}

} // namespace sdf_fp32
