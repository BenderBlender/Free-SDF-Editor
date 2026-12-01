#include "lod_fp32_render.h"
#include "bench_d3d12.h"
#include "bench_guard.h"
#include "edit_bvh_upload.h"
#include "lod_evict_lru_bytecode.h"
#include "lod_request_prep_bytecode.h"
#include "lod_request_commit_bytecode.h"
#include "lod_rehash_compact_bytecode.h"
#include "lod_select_programs_bytecode.h"
#include "lod_select_programs_basic_bytecode.h"
#include "lod_bake_bricks_bytecode.h"
#include "lod_bake_bricks_basic_bytecode.h"
#include "lod_invalidate_dirty_bytecode.h"
#include "lod_invalidate_commit_bytecode.h"
#include "lod_verify_k4_hash_bytecode.h"
#include "render_fp32_lod_bytecode.h"
#include "render_fp32_lod_diag_bytecode.h"
#include "render_fp32_error_bytecode.h"
#include "render_fp32_error_basic_bytecode.h"
#include "lod_shade_material_bytecode.h"
#include "lod_ssao_bytecode.h"
#include "lod_path_render_bytecode.h"
#include "lod_denoise_bytecode.h"

#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <thread>

namespace sdf_lod {
namespace {

using namespace bench_d3d12;
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

double elapsed_ms(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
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

void uav_barrier(ID3D12GraphicsCommandList* list, ID3D12Resource* res = nullptr) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
    b.UAV.pResource = res;
    list->ResourceBarrier(1, &b);
}

sdf::Bounds3 expand_bounds_conservative(const sdf::Bounds3& src, double margin) {
    sdf::Bounds3 out = src;
    constexpr float inf = std::numeric_limits<float>::infinity();
    for (int a = 0; a < 3; ++a) {
        const float lo = static_cast<float>(static_cast<double>(src.lower[a]) - margin);
        const float hi = static_cast<float>(static_cast<double>(src.upper[a]) + margin);
        out.lower[a] = std::nextafter(lo, -inf);
        out.upper[a] = std::nextafter(hi, inf);
    }
    return out;
}

D3D12_SHADER_RESOURCE_VIEW_DESC make_raw_srv_desc(UINT num_uint32s) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format = DXGI_FORMAT_R32_TYPELESS;
    d.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Buffer.FirstElement = 0;
    d.Buffer.NumElements = std::max(1u, num_uint32s);
    d.Buffer.Flags = D3D12_BUFFER_SRV_FLAG_RAW;
    return d;
}

D3D12_SHADER_RESOURCE_VIEW_DESC make_struct_srv_desc(UINT count, UINT stride) {
    D3D12_SHADER_RESOURCE_VIEW_DESC d{};
    d.Format = DXGI_FORMAT_UNKNOWN;
    d.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    d.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    d.Buffer.FirstElement = 0;
    d.Buffer.NumElements = std::max(1u, count);
    d.Buffer.StructureByteStride = stride;
    return d;
}

D3D12_UNORDERED_ACCESS_VIEW_DESC make_raw_uav_desc(UINT num_uint32s) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format = DXGI_FORMAT_R32_TYPELESS;
    d.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    d.Buffer.FirstElement = 0;
    d.Buffer.NumElements = std::max(1u, num_uint32s);
    d.Buffer.Flags = D3D12_BUFFER_UAV_FLAG_RAW;
    return d;
}

D3D12_UNORDERED_ACCESS_VIEW_DESC make_struct_uav_desc(UINT count, UINT stride) {
    D3D12_UNORDERED_ACCESS_VIEW_DESC d{};
    d.Format = DXGI_FORMAT_UNKNOWN;
    d.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    d.Buffer.FirstElement = 0;
    d.Buffer.NumElements = std::max(1u, count);
    d.Buffer.StructureByteStride = stride;
    return d;
}

enum HeapSlot : UINT {
    // Pass 1: lod_evict_lru_cs (UAV u0..u5)
    kEvictUavBase = 0, // 0..5

    // Pass 2: render_fp32_lod (SRV t0..t5, UAV u0..u5)
    kRenderSrvBase = 8,  // 8..13
    kRenderUavBase = 16, // 16..21

    // Pass 3: lod_request_prep_cs / lod_request_commit_cs (SRV t0, UAV u0..u6)
    kPrepSrvBase = 24, // 24
    kPrepUavBase = 25, // 25..31

    // Pass 4: lod_select_programs_cs (SRV t0..t11, UAV u0..u2)
    kSelectSrvBase = 32, // 32..43
    kSelectUavBase = 44, // 44..46

    // Pass 5: lod_bake_bricks_cs (SRV t0..t4, UAV u0..u6)
    kBakeSrvBase = 48, // 48..52
    kBakeUavBase = 54, // 54..60

    // Pass 6: render_fp32_error_cs (SRV t0..t4, UAV u0..u1)
    kErrorSrvBase = 62, // 62..66
    kErrorUavBase = 68, // 68..69

    // Pass 7: lod_rehash_compact_cs (UAV u0..u2)
    kRehashUavBase = 70, // 70..72

    // Pass 8: lod_invalidate_dirty_cs / lod_invalidate_commit_cs (SRV t0..t1, UAV u0..u6)
    kInvalidateSrvBase = 74, // 74..75
    kInvalidateUavBase = 76, // 76..82

    // Pass 9: lod_verify_k4_hash_cs (SRV t0..t1, UAV u0..u1)
    kHashK4SrvBase = 84, // 84..85
    kHashK4UavBase = 86, // 86..87

    // Pass 10: lod_shade_material_cs (SRV t0..t20, UAV u0)
    kShadeSrvBase = 128, // 128..148
    kShadeUavBase = 160, // 160

    // Pass 11: lod_ssao_cs (SRV t0, UAV u0)
    kSsaoSrvBase = 164, // 164
    kSsaoUavBase = 165, // 165

    // Pass 12: Wave 2 Progressive HDR Path Tracer + OIDN / Cross-Bilateral Post-Process
    kPathUavEvenBase = 166,   // 166..168 (hdr0, albedo, normal)
    kPathSrvEvenBase = 170,   // 170..192 (t0..t22, t20=hdr1, t21=ibl, t22=gContours)
    kPathSrvOddBase = 194,    // 194..216 (t0..t22, t20=hdr0, t21=ibl, t22=gContours)
    kPathUavOddBase = 218,    // 218..220 (hdr1, albedo, normal)
    kDenoiseSrvEvenBase = 222,// 222..224 (hdr0, albedo, normal)
    kDenoiseSrvOddBase = 225, // 225..227 (hdr1, albedo, normal)
    kDenoiseSrvOidnBase = 228,// 228..230 (oidn_hdr, albedo, normal)
    kDenoiseUavBase = 232,    // 232 (frame_tex)

    kTotalHeapDescriptors = 256
};

ComPtr<ID3D12RootSignature> create_table_root(ID3D12Device* device,
                                              UINT srv_count,
                                              UINT uav_count,
                                              UINT root_const_dwords,
                                              bool with_static_sampler,
                                              bool with_cbv_b1 = false,
                                              bool with_wrap_sampler_s1 = false) {
    D3D12_DESCRIPTOR_RANGE srv_range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, srv_count, 0, 0, 0};
    D3D12_DESCRIPTOR_RANGE uav_range{D3D12_DESCRIPTOR_RANGE_TYPE_UAV, uav_count, 0, 0, 0};

    D3D12_ROOT_PARAMETER params[4]{};
    UINT num_params = 0;
    if (srv_count > 0) {
        params[num_params].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[num_params].DescriptorTable = {1, &srv_range};
        ++num_params;
    }
    if (uav_count > 0) {
        params[num_params].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[num_params].DescriptorTable = {1, &uav_range};
        ++num_params;
    }
    if (root_const_dwords > 0) {
        params[num_params].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[num_params].Constants.ShaderRegister = 0;
        params[num_params].Constants.RegisterSpace = 0;
        params[num_params].Constants.Num32BitValues = root_const_dwords;
        ++num_params;
    }
    if (with_cbv_b1) {
        params[num_params].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[num_params].Descriptor.ShaderRegister = 1;
        params[num_params].Descriptor.RegisterSpace = 0;
        ++num_params;
    }

    D3D12_STATIC_SAMPLER_DESC samplers[2]{};
    UINT num_samplers = 0;
    if (with_static_sampler) {
        samplers[num_samplers].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        samplers[num_samplers].AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samplers[num_samplers].AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samplers[num_samplers].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samplers[num_samplers].ShaderRegister = 0;
        samplers[num_samplers].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        ++num_samplers;
    }
    if (with_wrap_sampler_s1) {
        samplers[num_samplers].Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        samplers[num_samplers].AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
        samplers[num_samplers].AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samplers[num_samplers].AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        samplers[num_samplers].ShaderRegister = 1;
        samplers[num_samplers].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        ++num_samplers;
    }

    D3D12_ROOT_SIGNATURE_DESC desc{};
    desc.NumParameters = num_params;
    desc.pParameters = params;
    if (num_samplers > 0) {
        desc.NumStaticSamplers = num_samplers;
        desc.pStaticSamplers = samplers;
    }
    return create_root_signature(device, desc);
}

LodBakeConstants make_bake_constants(const LodSceneData& scene,
                                     const LodRendererOptions& opt,
                                     uint32_t frame_index) {
    LodBakeConstants c{};
    c.editCount = scene.bvh_edit_count;
    c.instCount = static_cast<uint32_t>(scene.instructions.size());
    c.bvhNodeCount = scene.bvh_node_count;
    c.bvhIndicesOffset = scene.bvh_indices_offset;
    c.bvhBoundsOffset = scene.bvh_bounds_offset;
    c.unindexedCount = static_cast<uint32_t>(scene.unindexed_seqs.size());
    c.structCount = static_cast<uint32_t>(scene.gpu_groups.size());
    c.hashMask = (1u << opt.hash_table_pow2) - 1u;
    c.slotShiftX = opt.slot_shift_x;
    c.slotMaskX = (1u << opt.slot_shift_x) - 1u;
    c.slotShiftY = opt.slot_shift_y;
    c.slotMaskY = (1u << opt.slot_shift_y) - 1u;
    c.frameIndex = frame_index;
    c.maxBakePerFrame = std::min(opt.max_bake_per_frame, lod_max_bake_per_frame);
    c.maxEvalBudget = 2048u;
    c.maxProgramArena = (opt.token_arena_words > 0u) ? opt.token_arena_words : 8388608u;
    c.evalBand0 = scene.global_eval_band;
    c.evalBand1 = scene.eval_band[1];
    c.evalBand2 = scene.eval_band[2];
    c.evalBand3 = scene.eval_band[3];
    c.evalBand4 = scene.eval_band[4];
    c.evalBand5 = scene.eval_band[5];
    c.evalBand6 = scene.eval_band[6];
    c.evalBand7 = scene.eval_band[7];
    c.evalBand8 = scene.eval_band[8];
    c.evalBand9 = scene.eval_band[9];
    c.evalBand10 = scene.eval_band[10];
    c.intersectCount = static_cast<uint32_t>(scene.intersect_seqs.size());
    c.tailBvhNodeCount = scene.tail_bvh_node_count;
    c.tailBvhEditCount = scene.tail_bvh_edit_count;
    c.tailBvhIndicesOffset = scene.tail_bvh_indices_offset;
    c.tailBvhBoundsOffset = scene.tail_bvh_bounds_offset;
    return c;
}

} // namespace

LodSceneData build_lod_scene_data(std::span<const sdf_engine::Edit> edits,
                                  std::span<const sdf::BrickInstruction> instructions,
                                  const LodSceneConfig& config) {
    LodSceneData out;
    out.config = config;
    out.edits.assign(edits.begin(), edits.end());
    out.instructions.assign(instructions.begin(), instructions.end());
    out.min_lod_level = std::min(config.min_lod_level, 10u);
    out.edit_to_seqs.assign(edits.size(), {});
    out.seq_to_bvh_leaf.assign(instructions.size(), UINT32_MAX);

    // 1. Validate structure, record groups, and compute global fallback band for offline ErrorVsOracle.
    std::vector<uint32_t> group_stack;
    std::vector<uint32_t> seq_to_group(instructions.size(), 0xffffffffu);
    unsigned depth = 0;
    for (uint32_t seq = 0; seq < static_cast<uint32_t>(instructions.size()); ++seq) {
        const auto& ins = instructions[seq];
        if (ins.kind == sdf::BrickInstructionKind::Begin) {
            if (++depth > 8u) {
                throw std::invalid_argument("LodSceneData exceeds maximum group depth");
            }
            const uint32_t gid = static_cast<uint32_t>(out.gpu_groups.size());
            LodGroupGPU g{};
            g.begin_seq = seq;
            g.parent_idx = group_stack.empty() ? 0xffffffffu : group_stack.back();
            out.gpu_groups.push_back(g);
            group_stack.push_back(gid);
            seq_to_group[seq] = gid;
        } else if (ins.kind == sdf::BrickInstructionKind::Edit) {
            if (ins.edit_index >= edits.size()) {
                throw std::invalid_argument("Unknown edit index in instructions");
            }
            seq_to_group[seq] = group_stack.empty() ? 0xffffffffu : group_stack.back();
        } else if (ins.kind == sdf::BrickInstructionKind::End) {
            if (depth == 0) {
                throw std::invalid_argument("Unmatched group End in instructions");
            }
            --depth;
            const uint32_t gid = group_stack.back();
            group_stack.pop_back();
            auto& g = out.gpu_groups[gid];
            g.end_seq = seq;
            g.end_k = ins.k;
            if (ins.op == sdf_engine::Operation::Intersect) g.flags |= 1u;
            if (ins.k > 0.0f && (ins.op == sdf_engine::Operation::Difference ||
                                 ins.op == sdf_engine::Operation::Inset)) {
                g.flags |= 4u;
            }
            seq_to_group[seq] = gid;
        } else {
            throw std::invalid_argument("Unsupported instruction kind in source scene");
        }
    }
    if (depth != 0) {
        throw std::invalid_argument("Unclosed group in source scene");
    }

    float g_w = lod_base_spacing_mm;
    for (auto it = instructions.rbegin(); it != instructions.rend(); ++it) {
        const float k = it->kind == sdf::BrickInstructionKind::Edit
            ? edits[it->edit_index].blend_radius_k
            : (it->kind == sdf::BrickInstructionKind::End ? it->k : 0.0f);
        if (k > 0.0f) {
            g_w = std::nextafter(static_cast<float>(static_cast<double>(g_w) + static_cast<double>(k)),
                                 std::numeric_limits<float>::infinity());
        }
    }
    out.global_eval_band = g_w;
    {
        float max_edit_k = 0.0f;
        for (const auto& e : edits) {
            max_edit_k = std::max(max_edit_k, std::max(0.0f, e.blend_radius_k));
        }
        float max_chain_k = 0.0f;
        for (size_t gi = 0; gi < out.gpu_groups.size(); ++gi) {
            float chain = 0.0f;
            uint32_t cur = static_cast<uint32_t>(gi);
            while (cur != UINT32_MAX) {
                chain += std::max(0.0f, out.gpu_groups[cur].end_k);
                cur = out.gpu_groups[cur].parent_idx;
            }
            max_chain_k = std::max(max_chain_k, chain);
        }
        out.max_local_k_mm = max_edit_k + max_chain_k;
    }
    for (uint32_t k = 0; k < lod_level_count; ++k) {
        out.eval_band[k] = lod_base_spacing_mm * static_cast<float>(1u << k);
    }

    // 2. Compute tight geometry + own blend k bounds (W=0) using shared sdf::conservative_influence_bounds.
    out.all_edit_bounds.resize(edits.size());
    std::vector<std::optional<sdf::Bounds3>> local_infl(edits.size());
    bool have_domain = false;
    sdf::Bounds3 dom{{0, 0, 0}, {0, 0, 0}};

    for (size_t i = 0; i < edits.size(); ++i) {
        try {
            const sdf::Bounds3 geom = sdf::primitive_bounds(edits[i].type, edits[i].transform, edits[i].params);
            const auto infl0 = sdf::conservative_influence_bounds(edits[i], geom, 0.0f);
            if (infl0) {
                local_infl[i] = *infl0;
                out.all_edit_bounds[i] = *infl0;
                if (!have_domain) {
                    dom = *infl0;
                    have_domain = true;
                } else {
                    for (int a = 0; a < 3; ++a) {
                        dom.lower[a] = std::min(dom.lower[a], infl0->lower[a]);
                        dom.upper[a] = std::max(dom.upper[a], infl0->upper[a]);
                    }
                }
            } else {
                out.all_edit_bounds[i] = sdf::Bounds3{{-1e20f, -1e20f, -1e20f}, {1e20f, 1e20f, 1e20f}};
            }
        } catch (const std::invalid_argument&) {
            out.all_edit_bounds[i] = sdf::Bounds3{{-1e20f, -1e20f, -1e20f}, {1e20f, 1e20f, 1e20f}};
        } catch (const std::overflow_error&) {
            out.all_edit_bounds[i] = sdf::Bounds3{{-1e20f, -1e20f, -1e20f}, {1e20f, 1e20f, 1e20f}};
        }
    }

    if (!have_domain) {
        dom = sdf::Bounds3{{-16.0f, -16.0f, -16.0f}, {16.0f, 16.0f, 16.0f}};
    }
    out.domain_bounds = dom;

    // 3. Build un-bloated EditBVH over indexed Edit instructions & propagate bounds upward across gpu_groups.
    std::vector<sdf::Bounds3> bvh_bounds;
    bvh_bounds.reserve(instructions.size());
    std::vector<uint8_t> group_has_bounds(out.gpu_groups.size(), 0u);
    std::vector<uint32_t> gstack;
    out.seq_to_group = seq_to_group;
    out.group_child_seqs.resize(out.gpu_groups.size());

    for (uint32_t seq = 0; seq < static_cast<uint32_t>(instructions.size()); ++seq) {
        const auto& ins = instructions[seq];
        if (ins.kind == sdf::BrickInstructionKind::Begin) {
            if (!gstack.empty()) {
                out.group_child_seqs[gstack.back()].push_back(seq);
            }
            gstack.push_back(seq_to_group[seq]);
        } else if (ins.kind == sdf::BrickInstructionKind::Edit) {
            const uint32_t ei = ins.edit_index;
            out.edit_to_seqs[ei].push_back(seq);
            const uint32_t parent_gid = gstack.empty() ? 0xffffffffu : gstack.back();
            if (!gstack.empty()) {
                out.group_child_seqs[gstack.back()].push_back(seq);
            }
            if (local_infl[ei]) {
                out.seq_to_bvh_leaf[seq] = static_cast<uint32_t>(bvh_bounds.size());
                bvh_bounds.push_back(*local_infl[ei]);
                out.edit_to_seq.push_back(seq);
                if (edits[ei].op == sdf_engine::Operation::Intersect) {
                    out.intersect_seqs.push_back({seq, parent_gid});
                }
                if (parent_gid != 0xffffffffu) {
                    auto& pg = out.gpu_groups[parent_gid];
                    if (!group_has_bounds[parent_gid]) {
                        pg.loX = local_infl[ei]->lower[0]; pg.loY = local_infl[ei]->lower[1]; pg.loZ = local_infl[ei]->lower[2];
                        pg.hiX = local_infl[ei]->upper[0]; pg.hiY = local_infl[ei]->upper[1]; pg.hiZ = local_infl[ei]->upper[2];
                        group_has_bounds[parent_gid] = 1u;
                    } else {
                        pg.loX = std::min(pg.loX, local_infl[ei]->lower[0]);
                        pg.loY = std::min(pg.loY, local_infl[ei]->lower[1]);
                        pg.loZ = std::min(pg.loZ, local_infl[ei]->lower[2]);
                        pg.hiX = std::max(pg.hiX, local_infl[ei]->upper[0]);
                        pg.hiY = std::max(pg.hiY, local_infl[ei]->upper[1]);
                        pg.hiZ = std::max(pg.hiZ, local_infl[ei]->upper[2]);
                    }
                }
            } else {
                out.unindexed_seqs.push_back(seq);
                if (parent_gid != 0xffffffffu) out.gpu_groups[parent_gid].flags |= 2u;
            }
        } else if (ins.kind == sdf::BrickInstructionKind::End) {
            const uint32_t gid = gstack.back();
            gstack.pop_back();
            if (!gstack.empty()) {
                const uint32_t pid = gstack.back();
                auto& child = out.gpu_groups[gid];
                auto& par = out.gpu_groups[pid];
                if (child.flags & 2u) par.flags |= 2u;
                if (group_has_bounds[gid]) {
                    if (!group_has_bounds[pid]) {
                        par.loX = child.loX; par.loY = child.loY; par.loZ = child.loZ;
                        par.hiX = child.hiX; par.hiY = child.hiY; par.hiZ = child.hiZ;
                        group_has_bounds[pid] = 1u;
                    } else {
                        par.loX = std::min(par.loX, child.loX);
                        par.loY = std::min(par.loY, child.loY);
                        par.loZ = std::min(par.loZ, child.loZ);
                        par.hiX = std::max(par.hiX, child.hiX);
                        par.hiY = std::max(par.hiY, child.hiY);
                        par.hiZ = std::max(par.hiZ, child.hiZ);
                    }
                }
            }
        }
    }
    for (size_t gid = 0; gid < out.gpu_groups.size(); ++gid) {
        if (!group_has_bounds[gid]) {
            out.gpu_groups[gid].flags |= 8u;
            out.gpu_groups[gid].loX = 1.0f; out.gpu_groups[gid].hiX = -1.0f;
            out.gpu_groups[gid].loY = 1.0f; out.gpu_groups[gid].hiY = -1.0f;
            out.gpu_groups[gid].loZ = 1.0f; out.gpu_groups[gid].hiZ = -1.0f;
        }
    }
    {
        std::vector<float> max_child_sk(out.gpu_groups.size(), 0.0f);
        std::vector<float> max_child_ek(out.gpu_groups.size(), 0.0f);
        for (size_t gid = out.gpu_groups.size(); gid-- > 0;) {
            const float sk = max_child_sk[gid] + max_child_ek[gid];
            std::memcpy(&out.gpu_groups[gid].pad0, &sk, 4u);
            const uint32_t pid = out.gpu_groups[gid].parent_idx;
            if (pid < out.gpu_groups.size()) {
                max_child_sk[pid] = std::max(max_child_sk[pid], sk);
                max_child_ek[pid] = std::max(max_child_ek[pid], std::max(0.0f, out.gpu_groups[gid].end_k));
            }
        }
    }

    sdf::EditBVH bvh;
    bvh.build(bvh_bounds);
    const auto layout = sdf::edit_bvh_layout(bvh);
    out.bvh_bytes = sdf::pack_edit_bvh(bvh);
    out.bvh_node_count = layout.node_count;
    out.bvh_edit_count = layout.edit_count;
    out.bvh_indices_offset = layout.indices_offset;
    out.bvh_bounds_offset = layout.bounds_offset;
    out.bvh = std::move(bvh);

    // Select coarsest kTop such that domain fits in <= config.max_coarse_bricks
    const uint32_t min_k = std::min(config.min_coarse_level, 10u);
    const uint32_t max_k = std::max(min_k, std::min(config.max_coarse_level, 10u));
    uint32_t chosen_k = max_k;
    std::array<int32_t, 3> chosen_first{};
    std::array<uint32_t, 3> chosen_grid{1, 1, 1};
    const double dom_pad = static_cast<double>(std::max(0.0f, config.domain_pad_mm));

    for (uint32_t k = min_k; k <= max_k; ++k) {
        const double D = 7.0 * static_cast<double>(lod_base_spacing_mm) * static_cast<double>(1u << k);
        std::array<int32_t, 3> first{};
        std::array<uint32_t, 3> extent{};
        uint64_t total = 1;
        for (int a = 0; a < 3; ++a) {
            const double lo = static_cast<double>(dom.lower[a]) - dom_pad - 0.5 * D;
            const double hi = static_cast<double>(dom.upper[a]) + dom_pad + 0.5 * D;
            const int32_t f = static_cast<int32_t>(std::floor(lo / D));
            const int32_t l = static_cast<int32_t>(std::floor(hi / D));
            first[a] = f;
            extent[a] = static_cast<uint32_t>(std::max(1, l - f + 1));
            total *= extent[a];
        }
        chosen_k = k;
        chosen_first = first;
        chosen_grid = extent;
        if (total <= config.max_coarse_bricks) break;
    }

    out.k_top = chosen_k;
    out.coarse_first = chosen_first;
    out.coarse_grid = chosen_grid;
    return out;
}

LodSceneData build_lod_scene_tail(const LodSceneData& base_scene,
                                  std::span<const sdf_engine::Edit> edits,
                                  std::span<const sdf::BrickInstruction> instructions) {
    const size_t base_edit_cnt = base_scene.edits.size();
    const size_t base_inst_cnt = base_scene.instructions.size();
    if (edits.size() < base_edit_cnt || instructions.size() < base_inst_cnt) {
        return build_lod_scene_data(edits, instructions, base_scene.config);
    }

    LodSceneData out = base_scene;
    out.base_edit_count = static_cast<uint32_t>(base_edit_cnt);
    out.edits.assign(edits.begin(), edits.end());
    out.instructions.assign(instructions.begin(), instructions.end());
    out.edit_to_seqs.resize(edits.size());
    out.seq_to_bvh_leaf.resize(instructions.size(), UINT32_MAX);
    out.seq_to_group.resize(instructions.size(), 0xffffffffu);
    out.all_edit_bounds.resize(edits.size());

    bool need_fallback = false;
    bool have_domain = true;
    sdf::Bounds3 dom = base_scene.domain_bounds;
    if (base_edit_cnt == 0u) {
        have_domain = false;
    }

    std::vector<std::optional<sdf::Bounds3>> tail_infl(edits.size() - base_edit_cnt);
    float max_tail_k = 0.0f;
    for (size_t i = base_edit_cnt; i < edits.size(); ++i) {
        max_tail_k = std::max(max_tail_k, std::max(0.0f, edits[i].blend_radius_k));
        try {
            const sdf::Bounds3 geom = sdf::primitive_bounds(edits[i].type, edits[i].transform, edits[i].params);
            const auto infl0 = sdf::conservative_influence_bounds(edits[i], geom, 0.0f);
            if (!infl0) {
                need_fallback = true;
                break;
            }
            tail_infl[i - base_edit_cnt] = *infl0;
            out.all_edit_bounds[i] = *infl0;
            if (!have_domain) {
                dom = *infl0;
                have_domain = true;
            } else {
                for (int a = 0; a < 3; ++a) {
                    dom.lower[a] = std::min(dom.lower[a], infl0->lower[a]);
                    dom.upper[a] = std::max(dom.upper[a], infl0->upper[a]);
                }
            }
        } catch (const std::invalid_argument&) {
            need_fallback = true;
            break;
        } catch (const std::overflow_error&) {
            need_fallback = true;
            break;
        }
    }
    if (!have_domain) {
        dom = sdf::Bounds3{{-16.0f, -16.0f, -16.0f}, {16.0f, 16.0f, 16.0f}};
    }
    out.domain_bounds = dom;

    if (!need_fallback) {
        std::vector<uint32_t> group_stack;
        std::vector<uint8_t> tail_group_has_bounds;
        std::vector<sdf::Bounds3> tail_bvh_bounds;
        out.tail_edit_to_seq.clear();

        const uint32_t base_group_cnt = static_cast<uint32_t>(base_scene.gpu_groups.size());
        float max_tail_chain_k = 0.0f;
        for (uint32_t seq = static_cast<uint32_t>(base_inst_cnt);
             seq < static_cast<uint32_t>(instructions.size()); ++seq) {
            const auto& ins = instructions[seq];
            if (ins.kind == sdf::BrickInstructionKind::Begin) {
                if (group_stack.size() >= 8u) { need_fallback = true; break; }
                const uint32_t gid = static_cast<uint32_t>(out.gpu_groups.size());
                LodGroupGPU g{};
                g.begin_seq = seq;
                g.parent_idx = group_stack.empty() ? 0xffffffffu : group_stack.back();
                g.loX = 1.0f; g.hiX = -1.0f;
                g.loY = 1.0f; g.hiY = -1.0f;
                g.loZ = 1.0f; g.hiZ = -1.0f;
                out.gpu_groups.push_back(g);
                out.group_child_seqs.emplace_back();
                tail_group_has_bounds.push_back(0u);
                if (!group_stack.empty()) {
                    out.group_child_seqs[group_stack.back()].push_back(seq);
                }
                group_stack.push_back(gid);
                out.seq_to_group[seq] = gid;
            } else if (ins.kind == sdf::BrickInstructionKind::Edit) {
                if (ins.edit_index < base_edit_cnt || ins.edit_index >= edits.size() ||
                    edits[ins.edit_index].op == sdf_engine::Operation::Intersect) {
                    need_fallback = true;
                    break;
                }
                const uint32_t ei = ins.edit_index;
                out.edit_to_seqs[ei].push_back(seq);
                const uint32_t parent_gid = group_stack.empty() ? 0xffffffffu : group_stack.back();
                out.seq_to_group[seq] = parent_gid;
                if (!group_stack.empty()) {
                    out.group_child_seqs[group_stack.back()].push_back(seq);
                }
                const auto& b = *tail_infl[ei - base_edit_cnt];
                tail_bvh_bounds.push_back(b);
                out.tail_edit_to_seq.push_back(seq);
                if (parent_gid != 0xffffffffu) {
                    const size_t local_gi = parent_gid - base_group_cnt;
                    auto& pg = out.gpu_groups[parent_gid];
                    if (!tail_group_has_bounds[local_gi]) {
                        pg.loX = b.lower[0]; pg.loY = b.lower[1]; pg.loZ = b.lower[2];
                        pg.hiX = b.upper[0]; pg.hiY = b.upper[1]; pg.hiZ = b.upper[2];
                        tail_group_has_bounds[local_gi] = 1u;
                    } else {
                        pg.loX = std::min(pg.loX, b.lower[0]);
                        pg.loY = std::min(pg.loY, b.lower[1]);
                        pg.loZ = std::min(pg.loZ, b.lower[2]);
                        pg.hiX = std::max(pg.hiX, b.upper[0]);
                        pg.hiY = std::max(pg.hiY, b.upper[1]);
                        pg.hiZ = std::max(pg.hiZ, b.upper[2]);
                    }
                }
            } else if (ins.kind == sdf::BrickInstructionKind::End) {
                if (group_stack.empty()) { need_fallback = true; break; }
                const uint32_t gid = group_stack.back();
                group_stack.pop_back();
                auto& g = out.gpu_groups[gid];
                g.end_seq = seq;
                g.end_k = ins.k;
                if (ins.op == sdf_engine::Operation::Intersect) {
                    need_fallback = true;
                    break;
                }
                if (ins.k > 0.0f && (ins.op == sdf_engine::Operation::Difference ||
                                     ins.op == sdf_engine::Operation::Inset)) {
                    g.flags |= 4u;
                }
                out.seq_to_group[seq] = gid;
                const size_t local_gi = gid - base_group_cnt;
                if (!tail_group_has_bounds[local_gi]) {
                    g.flags |= 8u;
                } else if (!group_stack.empty()) {
                    const uint32_t pid = group_stack.back();
                    const size_t local_pi = pid - base_group_cnt;
                    auto& par = out.gpu_groups[pid];
                    if (!tail_group_has_bounds[local_pi]) {
                        par.loX = g.loX; par.loY = g.loY; par.loZ = g.loZ;
                        par.hiX = g.hiX; par.hiY = g.hiY; par.hiZ = g.hiZ;
                        tail_group_has_bounds[local_pi] = 1u;
                    } else {
                        par.loX = std::min(par.loX, g.loX);
                        par.loY = std::min(par.loY, g.loY);
                        par.loZ = std::min(par.loZ, g.loZ);
                        par.hiX = std::max(par.hiX, g.hiX);
                        par.hiY = std::max(par.hiY, g.hiY);
                        par.hiZ = std::max(par.hiZ, g.hiZ);
                    }
                }
                float chain = 0.0f;
                uint32_t cur = gid;
                while (cur != UINT32_MAX) {
                    chain += std::max(0.0f, out.gpu_groups[cur].end_k);
                    cur = out.gpu_groups[cur].parent_idx;
                }
                max_tail_chain_k = std::max(max_tail_chain_k, chain);
            } else {
                need_fallback = true;
                break;
            }
        }
        if (!group_stack.empty()) need_fallback = true;
        if (!need_fallback) {
            {
                std::vector<float> max_child_sk(out.gpu_groups.size(), 0.0f);
                std::vector<float> max_child_ek(out.gpu_groups.size(), 0.0f);
                for (size_t gi = out.gpu_groups.size(); gi-- > 0;) {
                    const float sk = max_child_sk[gi] + max_child_ek[gi];
                    std::memcpy(&out.gpu_groups[gi].pad0, &sk, 4u);
                    const uint32_t pid = out.gpu_groups[gi].parent_idx;
                    if (pid < out.gpu_groups.size()) {
                        max_child_sk[pid] = std::max(max_child_sk[pid], sk);
                        max_child_ek[pid] = std::max(max_child_ek[pid], std::max(0.0f, out.gpu_groups[gi].end_k));
                    }
                }
            }
            out.max_local_k_mm = std::max(base_scene.max_local_k_mm, max_tail_k + max_tail_chain_k);
            float g_w = lod_base_spacing_mm;
            for (auto it = instructions.rbegin(); it != instructions.rend(); ++it) {
                const float k = it->kind == sdf::BrickInstructionKind::Edit
                    ? edits[it->edit_index].blend_radius_k
                    : (it->kind == sdf::BrickInstructionKind::End ? it->k : 0.0f);
                if (k > 0.0f) {
                    g_w = std::nextafter(static_cast<float>(static_cast<double>(g_w) + static_cast<double>(k)),
                                         std::numeric_limits<float>::infinity());
                }
            }
            out.global_eval_band = g_w;

            sdf::EditBVH tail_bvh;
            tail_bvh.build(tail_bvh_bounds);
            const auto tlayout = sdf::edit_bvh_layout(tail_bvh);
            out.tail_bvh_bytes = sdf::pack_edit_bvh(tail_bvh);
            out.tail_bvh_node_count = tlayout.node_count;
            out.tail_bvh_edit_count = tlayout.edit_count;
            out.tail_bvh_indices_offset = tlayout.indices_offset;
            out.tail_bvh_bounds_offset = tlayout.bounds_offset;

            const double dom_pad = static_cast<double>(std::max(0.0f, base_scene.config.domain_pad_mm));
            const double D = 7.0 * static_cast<double>(lod_base_spacing_mm) * static_cast<double>(1u << base_scene.k_top);
            bool fits_base = true;
            std::array<int32_t, 3> exp_first{};
            std::array<uint32_t, 3> exp_grid{};
            uint64_t exp_total = 1;
            for (int a = 0; a < 3; ++a) {
                const int32_t old_f = base_scene.coarse_first[a];
                const int32_t old_l = old_f + static_cast<int32_t>(base_scene.coarse_grid[a]) - 1;
                const int32_t req_f = static_cast<int32_t>(std::floor((static_cast<double>(dom.lower[a]) - dom_pad - 0.5 * D) / D));
                const int32_t req_l = static_cast<int32_t>(std::floor((static_cast<double>(dom.upper[a]) + dom_pad + 0.5 * D) / D));
                if (req_f < old_f || req_l > old_l) fits_base = false;
                exp_first[a] = std::min(old_f, req_f);
                const int32_t hi_l = std::max(old_l, req_l);
                exp_grid[a] = static_cast<uint32_t>(std::max(1, hi_l - exp_first[a] + 1));
                exp_total *= exp_grid[a];
            }
            if (fits_base) {
                out.k_top = base_scene.k_top;
                out.coarse_first = base_scene.coarse_first;
                out.coarse_grid = base_scene.coarse_grid;
            } else if (exp_total <= base_scene.config.max_coarse_bricks) {
                out.k_top = base_scene.k_top;
                out.coarse_first = exp_first;
                out.coarse_grid = exp_grid;
            } else {
                need_fallback = true;
            }
        }
    }

    if (need_fallback) {
        return build_lod_scene_data(edits, instructions, base_scene.config);
    }
    return out;
}

struct LodFp32Renderer::Impl {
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
    UINT64 frequency = 0;

    ComPtr<ID3D12DescriptorHeap> heap;
    UINT descriptor_size = 0;

    ComPtr<ID3D12CommandSignature> dispatch_sig;

    ComPtr<ID3D12RootSignature> evict_root, render_root, render_diag_root, prep_root, select_root, bake_root, error_root, rehash_root, invalidate_root, hash_k4_root, shade_root, ssao_root, path_render_root, denoise_root;
    ComPtr<ID3D12PipelineState> evict_pso, render_pso, render_diag_pso, prep_pso, commit_pso, select_pso, select_basic_pso, bake_pso, bake_basic_pso, error_pso, error_basic_pso, rehash_pso, invalidate_pso, invalidate_commit_pso, hash_k4_pso, shade_pso, ssao_pso, path_render_pso, denoise_pso;

    // Wave 2 (P-034.2): Progressive HDR Path Render & IBL/OIDN state
    ComPtr<ID3D12Resource> hdr_accum_tex[2], albedo_aux_tex, normal_aux_tex, oidn_hdr_tex, ibl_tex;
    D3D12_RESOURCE_STATES hdr_accum_state[2]{D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE};
    D3D12_RESOURCE_STATES albedo_aux_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    D3D12_RESOURCE_STATES normal_aux_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    D3D12_RESOURCE_STATES oidn_hdr_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    D3D12_RESOURCE_STATES ibl_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    ComPtr<ID3D12Resource> path_env_cbs[8];
    void* path_env_mapped[8]{};
    uint32_t path_env_cursor = 0;
    uint32_t path_tex_w = 0, path_tex_h = 0;
    uint32_t ibl_w = 1, ibl_h = 1;
    bool has_ibl_tex = false;
    uint32_t path_spp = 0;
    uint32_t path_last_written_idx = 0;
    bool oidn_valid = false;
    uint32_t oidn_spp_tag = 0;
    uint64_t scene_rev = 1;
    uint64_t last_path_scene_rev = 0;
    bool have_last_path_cam = false;
    bool default_ibl_uploaded = false;
    LodCameraParams last_path_cam{};
    sdf_engine::RenderEnvDesc render_env_cur{};
    sdf_engine::RenderEnvDesc last_path_env{};
    uint32_t complex_edit_count = 0;

    static bool is_complex_bake_edit(const sdf_engine::Edit& e) noexcept {
        return static_cast<uint32_t>(e.type) >= static_cast<uint32_t>(sdf_engine::PrimitiveType::Ellipsoid);
    }
    void recompute_complex_edit_count() noexcept {
        uint32_t cnt = 0;
        for (const auto& e : current_scene.edits) {
            if (is_complex_bake_edit(e)) ++cnt;
        }
        complex_edit_count = cnt;
    }
    ID3D12PipelineState* active_select_pso() const noexcept {
        return (complex_edit_count == 0u && select_basic_pso) ? select_basic_pso.Get() : select_pso.Get();
    }
    ID3D12PipelineState* active_bake_pso() const noexcept {
        return (complex_edit_count == 0u && bake_basic_pso) ? bake_basic_pso.Get() : bake_pso.Get();
    }
    ID3D12PipelineState* active_error_pso() const noexcept {
        return (complex_edit_count == 0u && error_basic_pso) ? error_basic_pso.Get() : error_pso.Get();
    }
    ComPtr<ID3D12DescriptorHeap> clear_cpu_heap;
    bool diag_needs_clear = true;
    LodCameraParams last_render_cam{};
    uint32_t last_render_w = 0;
    uint32_t last_render_h = 0;

    uint32_t frame_width = 0;
    uint32_t frame_height = 0;
    LodRendererOptions opt{};

    uint32_t max_atlas_slots = 0;
    uint32_t hash_table_cap = 0;

    // Persistent LOD pool resources
    ComPtr<ID3D12Resource> atlas_tex;
    D3D12_RESOURCE_STATES atlas_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

    ComPtr<ID3D12Resource> hash_table, brick_meta, brick_lru, brick_bake_frame, brick_eval_band, free_slot_stack, free_meta_stack;
    ComPtr<ID3D12Resource> req_seen, req_queue, bake_jobs, token_arena, counters, indirect_args;
    ComPtr<ID3D12Resource> init_hash_empty, init_slot_stack, init_meta_stack, init_zero, init_indirect;

    D3D12_RESOURCE_STATES hash_state = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES meta_state = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES lru_state = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES bake_frame_state = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES eval_band_state = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES free_slot_state = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES free_meta_state = D3D12_RESOURCE_STATE_COMMON;
    D3D12_RESOURCE_STATES req_seen_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    D3D12_RESOURCE_STATES req_queue_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    D3D12_RESOURCE_STATES jobs_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    D3D12_RESOURCE_STATES arena_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    D3D12_RESOURCE_STATES counters_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    D3D12_RESOURCE_STATES indirect_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

    // Frame + Matcap + Diagnostics
    ComPtr<ID3D12Resource> frame_tex, matcap_tex, matcap_upload, diag_buf;
    D3D12_RESOURCE_STATES frame_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    uint64_t output_generation = 1;
    D3D12_RESOURCE_STATES matcap_state = D3D12_RESOURCE_STATE_COPY_DEST;
    D3D12_RESOURCE_STATES diag_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    std::vector<uint8_t> cached_matcap;

    // Persistent grow-on-demand scene buffers (zero re-allocation on incremental edits)
    struct SceneBuffer {
        ComPtr<ID3D12Resource> res;
        size_t capacity = 0;
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    };
    SceneBuffer coarse_lookup, edits_buf, instructions_buf, bvh_buf;
    SceneBuffer all_bounds_buf, edit_to_seq_buf, unindexed_buf, struct_seqs_buf, intersect_seqs_buf, dirty_boxes_buf;
    SceneBuffer tail_bvh_buf, tail_edit_to_seq_buf, seq_to_group_buf;
    SceneBuffer paint_stamps_buf, paint_bvh_buf, paint_idx_buf;
    SceneBuffer materials_buf;
    std::vector<MaterialGPU> cpu_materials;
    SceneBuffer contours_buf;
    std::vector<sdf_engine::ContourSegGPU> cpu_contours;
    std::vector<PaintStampGPU> paint_stamps;
    std::vector<PaintBvhNodeGPU> paint_bvh_nodes;
    std::vector<uint32_t> paint_bvh_indices;

    // 6-slot pipelined command + staging upload + timestamp/counter readback ring
    struct FrameSlot {
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> list;
        ComPtr<ID3D12Resource> upload_buf;
        void* upload_mapped = nullptr;
        size_t upload_cap = 0;
        ComPtr<ID3D12Resource> ticks_rb;
        ComPtr<ID3D12Resource> counters_rb;
        UINT64 fence_val = 0;
        uint32_t query_base = 0;
        UINT pending_query_pairs = 0;
        bool has_render_counters = false;
        BenchGpuBudget* pending_budget = nullptr;
        Clock::time_point submitted_tp{};
    };
    std::array<FrameSlot, 6> frame_slots;
    uint32_t slot_cursor = 0;

    // Ring readback for counters + on-demand readback for frames/tests
    std::array<ComPtr<ID3D12Resource>, 3> counters_ring;
    std::array<UINT64, 3> ring_fences{};
    uint32_t ring_cursor = 0;

    ~Impl() {
        if (fence && event) {
            try { flush_queue(); } catch (...) {}
        }
        for (auto& s : frame_slots) {
            if (s.upload_buf && s.upload_mapped) {
                s.upload_buf->Unmap(0, nullptr);
                s.upload_mapped = nullptr;
            }
        }
    }

    ComPtr<ID3D12Resource> counters_blocking_rb, frame_readback, diag_readback;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT frame_fp{};
    size_t frame_rb_cap = 0;

    bool has_scene = false;
    bool scene_descriptors_written = false;
    bool pending_full_rebuild = false;
    std::vector<uint32_t> coarse_lkp_cpu;
    uint32_t base_coarse_count = 0;
    bool coarse_scattered = false;

    void transition_scene_srvs(ID3D12GraphicsCommandList* l) {
        set_state(l, coarse_lookup.res.Get(), coarse_lookup.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, edits_buf.res.Get(), edits_buf.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, instructions_buf.res.Get(), instructions_buf.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, bvh_buf.res.Get(), bvh_buf.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, all_bounds_buf.res.Get(), all_bounds_buf.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, edit_to_seq_buf.res.Get(), edit_to_seq_buf.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, unindexed_buf.res.Get(), unindexed_buf.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, struct_seqs_buf.res.Get(), struct_seqs_buf.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, intersect_seqs_buf.res.Get(), intersect_seqs_buf.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, dirty_boxes_buf.res.Get(), dirty_boxes_buf.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, tail_bvh_buf.res.Get(), tail_bvh_buf.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, tail_edit_to_seq_buf.res.Get(), tail_edit_to_seq_buf.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, seq_to_group_buf.res.Get(), seq_to_group_buf.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, paint_stamps_buf.res.Get(), paint_stamps_buf.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, paint_bvh_buf.res.Get(), paint_bvh_buf.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, paint_idx_buf.res.Get(), paint_idx_buf.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, materials_buf.res.Get(), materials_buf.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, contours_buf.res.Get(), contours_buf.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }

    bool ensure_scene_buffers_for(const LodSceneData& sc, bool include_coarse) {
        const uint32_t coarse_count = sc.coarse_grid[0] * sc.coarse_grid[1] * sc.coarse_grid[2];
        bool reallocated = false;
        if (include_coarse) {
            reallocated |= ensure_scene_buffer(coarse_lookup, size_t(std::max(1u, coarse_count)) * 4u, 65536u);
        }
        reallocated |= ensure_scene_buffer(edits_buf, std::max<size_t>(1, sc.edits.size()) * sizeof(sdf_engine::Edit), 2u << 20);
        reallocated |= ensure_scene_buffer(instructions_buf, std::max<size_t>(1, sc.instructions.size()) * sizeof(sdf::BrickInstruction), 1u << 20);
        reallocated |= ensure_scene_buffer(bvh_buf, std::max<size_t>(4, sc.bvh_bytes.size()), 4u << 20);
        reallocated |= ensure_scene_buffer(all_bounds_buf, std::max<size_t>(1, sc.all_edit_bounds.size()) * sizeof(sdf::Bounds3), 512u << 10);
        reallocated |= ensure_scene_buffer(edit_to_seq_buf, std::max<size_t>(1, sc.edit_to_seq.size()) * 4u, 512u << 10);
        reallocated |= ensure_scene_buffer(unindexed_buf, std::max<size_t>(1, sc.unindexed_seqs.size()) * 4u, 65536u);
        reallocated |= ensure_scene_buffer(struct_seqs_buf, std::max<size_t>(1, sc.gpu_groups.size()) * sizeof(LodGroupGPU), 512u << 10);
        reallocated |= ensure_scene_buffer(intersect_seqs_buf, std::max<size_t>(1, sc.intersect_seqs.size()) * 8u, 256u << 10);
        reallocated |= ensure_scene_buffer(tail_bvh_buf, std::max<size_t>(4, sc.tail_bvh_bytes.size()), 512u << 10);
        reallocated |= ensure_scene_buffer(tail_edit_to_seq_buf, std::max<size_t>(1, sc.tail_edit_to_seq.size()) * 4u, 128u << 10);
        reallocated |= ensure_scene_buffer(seq_to_group_buf, std::max<size_t>(1, sc.seq_to_group.size()) * 4u, 512u << 10);
        if (reallocated || !scene_descriptors_written) {
            write_scene_descriptors(sc);
            scene_descriptors_written = true;
        }
        return reallocated;
    }

    LodSceneData current_scene{};
    uint32_t frame_counter = 1;
    uint32_t min_level_override = 0;
    LodStepStats latest_ring_stats{};

    D3D12_CPU_DESCRIPTOR_HANDLE cpu_slot(UINT idx) const {
        auto h = heap->GetCPUDescriptorHandleForHeapStart();
        h.ptr += SIZE_T(idx) * descriptor_size;
        return h;
    }
    D3D12_GPU_DESCRIPTOR_HANDLE gpu_slot(UINT idx) const {
        auto h = heap->GetGPUDescriptorHandleForHeapStart();
        h.ptr += UINT64(idx) * descriptor_size;
        return h;
    }

    static void set_state(ID3D12GraphicsCommandList* l, ID3D12Resource* r,
                          D3D12_RESOURCE_STATES& cur, D3D12_RESOURCE_STATES tgt) {
        if (cur != tgt) {
            transition(l, r, cur, tgt);
            cur = tgt;
        }
    }

    void wait_fence(UINT64 val) {
        const UINT64 comp = fence->GetCompletedValue();
        if (comp == UINT64_MAX) {
            const HRESULT reason = device->GetDeviceRemovedReason();
            char buf[128];
            std::snprintf(buf, sizeof(buf), "D3D12 DeviceRemoved before wait_fence: reason=0x%08X", static_cast<unsigned>(reason));
            throw std::runtime_error(buf);
        }
        if (comp < val) {
            check(fence->SetEventOnCompletion(val, event.get()), "SetEventOnCompletion(LOD)");
            WaitForSingleObject(event.get(), INFINITE);
            if (fence->GetCompletedValue() == UINT64_MAX) {
                const HRESULT reason = device->GetDeviceRemovedReason();
                char buf[128];
                std::snprintf(buf, sizeof(buf), "D3D12 DeviceRemoved during wait_fence: reason=0x%08X", static_cast<unsigned>(reason));
                throw std::runtime_error(buf);
            }
        }
    }

    void flush_queue() {
        check(queue->Signal(fence.Get(), ++fence_value), "Signal(LOD flush)");
        wait_fence(fence_value);
    }

    void ensure_upload_capacity(FrameSlot& fs, size_t min_bytes) {
        if (fs.upload_buf && fs.upload_cap >= min_bytes) return;
        wait_fence(fs.fence_val);
        if (fs.upload_buf && fs.upload_mapped) {
            fs.upload_buf->Unmap(0, nullptr);
            fs.upload_mapped = nullptr;
        }
        fs.upload_cap = std::max<size_t>(8u << 20, align_up_size(min_bytes * 2u, 4096u));
        fs.upload_buf = buffer(device.Get(), fs.upload_cap, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        const D3D12_RANGE empty{0, 0};
        check(fs.upload_buf->Map(0, &empty, &fs.upload_mapped), "Map(FrameSlot upload)");
    }

    bool ensure_scene_buffer(SceneBuffer& sb, size_t min_bytes, size_t min_alloc = 4096u) {
        const size_t need = std::max<size_t>(min_bytes, 256u);
        if (sb.res && sb.capacity >= need) return false;
        if (sb.res) flush_queue();
        const size_t alloc_cap = std::max(min_alloc, align_up_size(need * 2u, 4096u));
        sb.res = buffer(device.Get(), alloc_cap, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
        sb.capacity = alloc_cap;
        sb.state = D3D12_RESOURCE_STATE_COPY_DEST;
        return true;
    }

    void consume_completed_slot(FrameSlot& fs) {
        std::array<double, 5> ms{};
        double total_gpu = 0.0;
        if (fs.pending_query_pairs > 0u) {
            void* mapped = nullptr;
            const D3D12_RANGE range{0, fs.pending_query_pairs * 2 * sizeof(UINT64)};
            check(fs.ticks_rb->Map(0, &range, &mapped), "Map(async ticks)");
            const auto* q = static_cast<const UINT64*>(mapped);
            const UINT n = std::min<UINT>(fs.pending_query_pairs, 5u);
            for (UINT i = 0; i < n; ++i) {
                ms[i] = double(q[i * 2 + 1] - q[i * 2 + 0]) * 1000.0 / double(frequency);
                total_gpu += ms[i];
            }
            const D3D12_RANGE empty{0, 0};
            fs.ticks_rb->Unmap(0, &empty);
        }
        if (fs.pending_budget != nullptr) {
            BenchGpuBudget* b = fs.pending_budget;
            fs.pending_budget = nullptr;
            const double rest = b->after_batch(total_gpu, elapsed_ms(fs.submitted_tp));
            if (rest > 0.0) std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(rest));
        }
        if (fs.has_render_counters) {
            LodStepStats st = decode_counters(fs.counters_rb.Get());
            if (fs.pending_query_pairs >= 3u) {
                st.last_invalidate_gpu_ms = latest_ring_stats.last_invalidate_gpu_ms;
                st.last_bake_gpu_ms = latest_ring_stats.last_bake_gpu_ms;
                st.evict_gpu_ms = ms[0];
                st.render_gpu_ms = ms[1];
                st.stream_gpu_ms = ms[2];
                if (fs.pending_query_pairs >= 4u) st.error_gpu_ms = ms[3];
                if (fs.pending_query_pairs >= 5u) st.present_gpu_ms = ms[4];
                st.path_spp = path_spp;
                st.oidn_applied = oidn_valid && (render_env_cur.use_oidn != 0u);
                latest_ring_stats = st;
            } else {
                if (fs.pending_query_pairs >= 2u) {
                    latest_ring_stats.last_invalidate_gpu_ms = ms[0];
                    latest_ring_stats.last_bake_gpu_ms = ms[1];
                }
                latest_ring_stats.raw_requests = st.raw_requests;
                latest_ring_stats.free_slots = st.free_slots;
                latest_ring_stats.max_atlas_slots = st.max_atlas_slots;
                latest_ring_stats.free_meta = st.free_meta;
                latest_ring_stats.max_meta_pool = st.max_meta_pool;
                latest_ring_stats.accepted_bakes = st.accepted_bakes;
                latest_ring_stats.tombstones = st.tombstones;
                latest_ring_stats.has_pending = st.has_pending;
                latest_ring_stats.select_overflow = st.select_overflow;
                latest_ring_stats.path_spp = path_spp;
                latest_ring_stats.oidn_applied = oidn_valid && (render_env_cur.use_oidn != 0u);
            }
            if ((st.select_overflow & (16u | 32u)) != 0u) {
                pending_full_rebuild = true;
            }
        }
        fs.pending_query_pairs = 0;
        fs.has_render_counters = false;
    }

    uint32_t poll_completed_slots() {
        if (!fence) return 0u;
        const UINT64 completed = fence->GetCompletedValue();
        if (completed == UINT64_MAX) return 0u;

        std::array<FrameSlot*, 6> ready{};
        size_t ready_cnt = 0;
        uint32_t in_flight = 0u;
        for (auto& fs : frame_slots) {
            const bool pending_slot = (fs.pending_query_pairs > 0u) || fs.has_render_counters || (fs.pending_budget != nullptr);
            if (!pending_slot) continue;
            if (fs.fence_val <= completed) {
                ready[ready_cnt++] = &fs;
            } else if (fs.has_render_counters) {
                ++in_flight;
            }
        }
        if (ready_cnt > 1u) {
            std::sort(ready.begin(), ready.begin() + ready_cnt,
                      [](const FrameSlot* a, const FrameSlot* b) { return a->fence_val < b->fence_val; });
        }
        for (size_t i = 0; i < ready_cnt; ++i) {
            consume_completed_slot(*ready[i]);
        }
        return in_flight;
    }

    FrameSlot& begin_slot(size_t max_upload_bytes) {
        FrameSlot& fs = frame_slots[slot_cursor];
        slot_cursor = (slot_cursor + 1u) % uint32_t(frame_slots.size());
        wait_fence(fs.fence_val);
        consume_completed_slot(fs);
        ensure_upload_capacity(fs, max_upload_bytes);
        check(fs.allocator->Reset(), "Reset(slot alloc)");
        check(fs.list->Reset(fs.allocator.Get(), nullptr), "Reset(slot list)");
        return fs;
    }

    size_t stage_write(FrameSlot& fs, size_t& staging_off, const void* data, size_t bytes) const {
        const size_t off = align_up_size(staging_off, 16u);
        if (off + bytes > fs.upload_cap) {
            throw std::runtime_error("FrameSlot upload staging capacity exceeded");
        }
        if (data && bytes > 0) {
            std::memcpy(static_cast<uint8_t*>(fs.upload_mapped) + off, data, bytes);
        } else if (bytes > 0) {
            std::memset(static_cast<uint8_t*>(fs.upload_mapped) + off, 0, bytes);
        }
        staging_off = off + bytes;
        return off;
    }

    void stage_copy(FrameSlot& fs, size_t& staging_off, SceneBuffer& dst, size_t dst_off, const void* data, size_t bytes) const {
        if (bytes == 0) return;
        const size_t off = stage_write(fs, staging_off, data, bytes);
        set_state(fs.list.Get(), dst.res.Get(), dst.state, D3D12_RESOURCE_STATE_COPY_DEST);
        fs.list->CopyBufferRegion(dst.res.Get(), dst_off, fs.upload_buf.Get(), off, bytes);
    }

    std::array<double, 5> end_slot(FrameSlot& fs, UINT query_pairs, bool wait_now, BenchGpuBudget* budget,
                                    Clock::time_point* out_ready_time = nullptr, bool has_render_counters = false) {
        if (query_pairs > 0) {
            fs.list->ResolveQueryData(clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, fs.query_base, query_pairs * 2, fs.ticks_rb.Get(), 0);
        }
        check(fs.list->Close(), "Close(slot list)");
        const auto submitted = Clock::now();
        ID3D12CommandList* lists[] = {fs.list.Get()};
        queue->ExecuteCommandLists(1, lists);
        check(queue->Signal(fence.Get(), ++fence_value), "Signal(slot)");
        fs.fence_val = fence_value;
        std::array<double, 5> ms{};
        if (wait_now) {
            fs.pending_query_pairs = 0;
            fs.has_render_counters = false;
            fs.pending_budget = nullptr;
            wait_fence(fs.fence_val);
            if (out_ready_time) *out_ready_time = Clock::now();
            double total_gpu = 0.0;
            if (query_pairs > 0) {
                void* mapped = nullptr;
                const D3D12_RANGE range{0, query_pairs * 2 * sizeof(UINT64)};
                check(fs.ticks_rb->Map(0, &range, &mapped), "Map(slot ticks)");
                const auto* q = static_cast<const UINT64*>(mapped);
                for (UINT i = 0; i < query_pairs; ++i) {
                    const double dt = double(q[i * 2 + 1] - q[i * 2 + 0]) * 1000.0 / double(frequency);
                    ms[i] = dt;
                    total_gpu += dt;
                }
                const D3D12_RANGE empty{0, 0};
                fs.ticks_rb->Unmap(0, &empty);
            }
            if (budget) {
                const double rest = budget->after_batch(total_gpu, elapsed_ms(submitted));
                if (rest > 0.0) std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(rest));
            }
        } else {
            fs.pending_query_pairs = query_pairs;
            fs.has_render_counters = has_render_counters;
            fs.pending_budget = budget;
            fs.submitted_tp = submitted;
        }
        return ms;
    }

    template <class Fn>
    std::array<double, 5> submit_timed(UINT query_pairs, Fn&& record, BenchGpuBudget* budget) {
        check(allocator->Reset(), "Reset(LOD alloc)");
        check(list->Reset(allocator.Get(), nullptr), "Reset(LOD list)");
        record(list.Get());
        if (query_pairs > 0) {
            list->ResolveQueryData(clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, query_pairs * 2, ticks.Get(), 0);
        }
        check(list->Close(), "Close(LOD list)");

        const auto submitted = Clock::now();
        ID3D12CommandList* lists[] = {list.Get()};
        queue->ExecuteCommandLists(1, lists);
        check(queue->Signal(fence.Get(), ++fence_value), "Signal(LOD)");
        wait_fence(fence_value);

        std::array<double, 5> ms{};
        double total_gpu = 0.0;
        if (query_pairs > 0) {
            void* mapped = nullptr;
            const D3D12_RANGE range{0, query_pairs * 2 * sizeof(UINT64)};
            check(ticks->Map(0, &range, &mapped), "Map(LOD ticks)");
            const auto* q = static_cast<const UINT64*>(mapped);
            for (UINT i = 0; i < query_pairs; ++i) {
                const double dt = double(q[i * 2 + 1] - q[i * 2 + 0]) * 1000.0 / double(frequency);
                ms[i] = dt;
                total_gpu += dt;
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

    ComPtr<ID3D12Resource> upload_default_buffer(const void* data, size_t bytes, D3D12_RESOURCE_STATES final_state,
                                                 D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE) {
        const size_t alloc_bytes = std::max<size_t>(bytes, 256);
        auto up = buffer(device.Get(), alloc_bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        if (data && bytes > 0) upload(up.Get(), data, bytes);
        else {
            std::vector<uint8_t> zeros(alloc_bytes, 0);
            upload(up.Get(), zeros.data(), alloc_bytes);
        }
        auto def = buffer(device.Get(), alloc_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST, flags);
        check(allocator->Reset(), "Reset(upload_default alloc)");
        check(list->Reset(allocator.Get(), nullptr), "Reset(upload_default list)");
        list->CopyBufferRegion(def.Get(), 0, up.Get(), 0, alloc_bytes);
        if (final_state != D3D12_RESOURCE_STATE_COPY_DEST) {
            transition(list.Get(), def.Get(), D3D12_RESOURCE_STATE_COPY_DEST, final_state);
        }
        check(list->Close(), "Close(upload_default list)");
        ID3D12CommandList* lists[] = {list.Get()};
        queue->ExecuteCommandLists(1, lists);
        flush_queue();
        return def;
    }

    Impl(ID3D12Device* ext_dev, ID3D12CommandQueue* ext_q, uint32_t w, uint32_t h, const LodRendererOptions& options)
        : frame_width(w), frame_height(h), opt(options) {
        if (!w || !h) throw std::invalid_argument("LodFp32Renderer requires non-zero dimensions");
        if (ext_dev) {
            owns_device = false;
            device = ext_dev;
            queue = ext_q;
            if (!queue) throw std::invalid_argument("External queue required with external device");
        } else {
            owns_device = true;
            device = hardware_device();
            D3D12_COMMAND_QUEUE_DESC qdesc{};
            qdesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
            check(device->CreateCommandQueue(&qdesc, IID_PPV_ARGS(&queue)), "CreateCommandQueue(LOD)");
        }

        check_format_uav_srv(device.Get(), DXGI_FORMAT_R16_SNORM, D3D12_FORMAT_SUPPORT1_TEXTURE3D, "R16_SNORM(LOD)");
        check_format_uav_srv(device.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_FORMAT_SUPPORT1_TEXTURE2D, "R8G8B8A8(LOD)");

        check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator)), "CreateAlloc(LOD)");
        check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list)), "CreateList(LOD)");
        check(list->Close(), "Close(LOD init)");
        check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "CreateFence(LOD)");
        event.reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));

        D3D12_QUERY_HEAP_DESC qd{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, 128, 0};
        check(device->CreateQueryHeap(&qd, IID_PPV_ARGS(&clock)), "CreateQueryHeap(LOD)");
        check(queue->GetTimestampFrequency(&frequency), "GetTimestampFrequency(LOD)");
        ticks = buffer(device.Get(), 10 * sizeof(UINT64), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);

        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors = kTotalHeapDescriptors;
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        check(device->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&heap)), "CreateHeap(LOD)");
        descriptor_size = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

        D3D12_DESCRIPTOR_HEAP_DESC chd{};
        chd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        chd.NumDescriptors = 1;
        chd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        check(device->CreateDescriptorHeap(&chd, IID_PPV_ARGS(&clear_cpu_heap)), "CreateClearCpuHeap(LOD)");

        // Indirect Dispatch command signature (12 B stride)
        D3D12_INDIRECT_ARGUMENT_DESC arg{};
        arg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
        D3D12_COMMAND_SIGNATURE_DESC sig{};
        sig.ByteStride = sizeof(D3D12_DISPATCH_ARGUMENTS);
        sig.NumArgumentDescs = 1;
        sig.pArgumentDescs = &arg;
        check(device->CreateCommandSignature(&sig, nullptr, IID_PPV_ARGS(&dispatch_sig)), "CreateCommandSignature(LOD)");

        evict_root = create_table_root(device.Get(), 0, 6, 4, false);
        render_root = create_table_root(device.Get(), 6, 5, 32, true);
        render_diag_root = create_table_root(device.Get(), 6, 6, 32, true);
        prep_root = create_table_root(device.Get(), 1, 7, 32, false);
        select_root = create_table_root(device.Get(), 12, 3, 32, false);
        bake_root = create_table_root(device.Get(), 5, 7, 32, false);
        error_root = create_table_root(device.Get(), 5, 2, 36, false);
        rehash_root = create_table_root(device.Get(), 0, 3, 4, false);
        invalidate_root = create_table_root(device.Get(), 2, 7, 8, false);
        hash_k4_root = create_table_root(device.Get(), 2, 2, 8, false);
        shade_root = create_table_root(device.Get(), 21, 1, 48, true);
        ssao_root = create_table_root(device.Get(), 1, 1, 36, false);

        evict_pso = compute_pipeline(device.Get(), evict_root.Get(), lod_evict_lru_bytecode);
        render_pso = compute_pipeline(device.Get(), render_root.Get(), render_fp32_lod_bytecode);
        render_diag_pso = compute_pipeline(device.Get(), render_diag_root.Get(), render_fp32_lod_diag_bytecode);
        prep_pso = compute_pipeline(device.Get(), prep_root.Get(), lod_request_prep_bytecode);
        commit_pso = compute_pipeline(device.Get(), prep_root.Get(), lod_request_commit_bytecode);
        select_pso = compute_pipeline(device.Get(), select_root.Get(), lod_select_programs_bytecode);
        select_basic_pso = compute_pipeline(device.Get(), select_root.Get(), lod_select_programs_basic_bytecode);
        bake_pso = compute_pipeline(device.Get(), bake_root.Get(), lod_bake_bricks_bytecode);
        bake_basic_pso = compute_pipeline(device.Get(), bake_root.Get(), lod_bake_bricks_basic_bytecode);
        error_pso = compute_pipeline(device.Get(), error_root.Get(), render_fp32_error_bytecode);
        error_basic_pso = compute_pipeline(device.Get(), error_root.Get(), render_fp32_error_basic_bytecode);
        rehash_pso = compute_pipeline(device.Get(), rehash_root.Get(), lod_rehash_compact_bytecode);
        invalidate_pso = compute_pipeline(device.Get(), invalidate_root.Get(), lod_invalidate_dirty_bytecode);
        invalidate_commit_pso = compute_pipeline(device.Get(), invalidate_root.Get(), lod_invalidate_commit_bytecode);
        hash_k4_pso = compute_pipeline(device.Get(), hash_k4_root.Get(), lod_verify_k4_hash_bytecode);
        shade_pso = compute_pipeline(device.Get(), shade_root.Get(), lod_shade_material_bytecode);
        ssao_pso = compute_pipeline(device.Get(), ssao_root.Get(), lod_ssao_bytecode);

        // Pool sizes
        const uint32_t grid_x = 1u << opt.slot_shift_x;
        const uint32_t grid_y = 1u << opt.slot_shift_y;
        max_atlas_slots = grid_x * grid_y * opt.slot_count_z;
        hash_table_cap = 1u << opt.hash_table_pow2;

        // 3D Atlas Texture
        D3D12_RESOURCE_DESC ad{};
        ad.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
        ad.Width = grid_x * lod_brick_side;
        ad.Height = grid_y * lod_brick_side;
        ad.DepthOrArraySize = UINT16(opt.slot_count_z * lod_brick_side);
        ad.MipLevels = 1;
        ad.Format = DXGI_FORMAT_R16_SNORM;
        ad.SampleDesc.Count = 1;
        ad.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        atlas_tex = resource(device.Get(), ad, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        atlas_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

        // Buffers
        const size_t hash_bytes = size_t(hash_table_cap) * 4;
        const size_t meta_bytes = size_t(opt.meta_pool_cap) * sizeof(BrickMetaGPU);
        const size_t lru_bytes = size_t(opt.meta_pool_cap) * 4;
        const size_t slot_stack_bytes = size_t(max_atlas_slots) * 4;
        const size_t meta_stack_bytes = size_t(opt.meta_pool_cap) * 4;
        const size_t req_seen_bytes = size_t(lod_req_seen_mask + 1u) * 4;
        const size_t req_queue_bytes = size_t(lod_req_queue_total) * sizeof(LodRequestGPU);
        const size_t jobs_bytes = size_t(lod_stream_stage_base + 4096u) * sizeof(LodBakeJobGPU);
        const size_t arena_words = (opt.token_arena_words > 0u) ? size_t(opt.token_arena_words) : size_t(8388608u);
        const size_t arena_bytes = arena_words * sizeof(uint32_t);

        hash_table = buffer(device.Get(), hash_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        brick_meta = buffer(device.Get(), meta_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        brick_lru = buffer(device.Get(), lru_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        brick_bake_frame = buffer(device.Get(), lru_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        brick_eval_band = buffer(device.Get(), lru_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        free_slot_stack = buffer(device.Get(), slot_stack_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        free_meta_stack = buffer(device.Get(), meta_stack_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        req_seen = buffer(device.Get(), req_seen_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        req_queue = buffer(device.Get(), req_queue_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        bake_jobs = buffer(device.Get(), jobs_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        token_arena = buffer(device.Get(), arena_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        counters = buffer(device.Get(), 256, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        indirect_args = buffer(device.Get(), 256, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);

        // Static init templates for fast GPU VRAM resets
        std::vector<uint32_t> empty_hash(hash_table_cap, lod_hash_empty);
        init_hash_empty = upload_default_buffer(empty_hash.data(), empty_hash.size() * 4, D3D12_RESOURCE_STATE_COPY_SOURCE);

        std::vector<uint32_t> slots_desc(max_atlas_slots);
        for (uint32_t i = 0; i < max_atlas_slots; ++i) slots_desc[i] = max_atlas_slots - 1u - i;
        init_slot_stack = upload_default_buffer(slots_desc.data(), slots_desc.size() * 4, D3D12_RESOURCE_STATE_COPY_SOURCE);

        std::vector<uint32_t> metas_desc(opt.meta_pool_cap);
        for (uint32_t i = 0; i < opt.meta_pool_cap; ++i) metas_desc[i] = opt.meta_pool_cap - 1u - i;
        init_meta_stack = upload_default_buffer(metas_desc.data(), metas_desc.size() * 4, D3D12_RESOURCE_STATE_COPY_SOURCE);

        init_zero = upload_default_buffer(nullptr, std::max<size_t>(256, meta_bytes), D3D12_RESOURCE_STATE_COPY_SOURCE);
        const std::array<uint32_t, 4> empty_ind{0u, 1u, 1u, 0u};
        init_indirect = upload_default_buffer(empty_ind.data(), sizeof(empty_ind), D3D12_RESOURCE_STATE_COPY_SOURCE);

        // Output Frame + Matcap + Diag
        D3D12_RESOURCE_DESC fd{};
        fd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        fd.Width = frame_width;
        fd.Height = frame_height;
        fd.DepthOrArraySize = 1;
        fd.MipLevels = 1;
        fd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        fd.SampleDesc.Count = 1;
        fd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        frame_tex = resource(device.Get(), fd, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        frame_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

        D3D12_RESOURCE_DESC md{};
        md.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        md.Width = 64;
        md.Height = 64;
        md.DepthOrArraySize = 1;
        md.MipLevels = 1;
        md.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        md.SampleDesc.Count = 1;
        matcap_tex = resource(device.Get(), md, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
        UINT64 mbytes = 0;
        device->GetCopyableFootprints(&md, 0, 1, 0, nullptr, nullptr, nullptr, &mbytes);
        matcap_upload = buffer(device.Get(), mbytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);

        diag_buf = buffer(device.Get(), size_t(frame_width) * frame_height * 16u, D3D12_HEAP_TYPE_DEFAULT,
                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);

        for (auto& rb : counters_ring) {
            rb = buffer(device.Get(), lod_counters_bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
        }
        counters_blocking_rb = buffer(device.Get(), lod_counters_bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);

        for (uint32_t si = 0; si < uint32_t(frame_slots.size()); ++si) {
            auto& s = frame_slots[si];
            s.query_base = 16u + si * 16u;
            check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&s.allocator)), "CreateSlotAlloc(LOD)");
            check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, s.allocator.Get(), nullptr, IID_PPV_ARGS(&s.list)), "CreateSlotList(LOD)");
            check(s.list->Close(), "Close(slot init)");
            s.upload_cap = 8u << 20; // 8 MiB per frame slot persistent staging
            s.upload_buf = buffer(device.Get(), s.upload_cap, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
            const D3D12_RANGE empty{0, 0};
            check(s.upload_buf->Map(0, &empty, &s.upload_mapped), "Map(slot init upload)");
            s.ticks_rb = buffer(device.Get(), 16 * sizeof(UINT64), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
            s.counters_rb = buffer(device.Get(), lod_counters_bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
        }

        // Pre-allocate persistent growable DEFAULT scene buffers to eliminate alloc/flush stalls
        ensure_scene_buffer(coarse_lookup, 65536u, 65536u);
        ensure_scene_buffer(edits_buf, 2u << 20, 2u << 20);
        ensure_scene_buffer(instructions_buf, 1u << 20, 1u << 20);
        ensure_scene_buffer(bvh_buf, 4u << 20, 4u << 20);
        ensure_scene_buffer(all_bounds_buf, 512u << 10, 512u << 10);
        ensure_scene_buffer(edit_to_seq_buf, 512u << 10, 512u << 10);
        ensure_scene_buffer(unindexed_buf, 65536u, 65536u);
        ensure_scene_buffer(struct_seqs_buf, 512u << 10, 512u << 10);
        ensure_scene_buffer(intersect_seqs_buf, 256u << 10, 256u << 10);
        ensure_scene_buffer(dirty_boxes_buf, sdf::DirtyRegion::max_coalesced_boxes * 32u, 4096u);
        ensure_scene_buffer(tail_bvh_buf, 512u << 10, 512u << 10);
        ensure_scene_buffer(tail_edit_to_seq_buf, 128u << 10, 128u << 10);
        ensure_scene_buffer(seq_to_group_buf, 512u << 10, 512u << 10);
        ensure_scene_buffer(paint_stamps_buf, 128u << 10, 128u << 10);
        ensure_scene_buffer(paint_bvh_buf, 128u << 10, 128u << 10);
        ensure_scene_buffer(paint_idx_buf, 64u << 10, 64u << 10);
        ensure_scene_buffer(materials_buf, 256u * sizeof(MaterialGPU), 256u * sizeof(MaterialGPU));
        ensure_scene_buffer(contours_buf, 256u * sizeof(sdf_engine::ContourSegGPU), 256u * sizeof(sdf_engine::ContourSegGPU));

        write_persistent_descriptors();

        // Default clay matcap so renderer can render immediately if user forgets set_matcap
        std::vector<uint8_t> def_matcap(64u * 64u * 4u);
        for (uint32_t y = 0; y < 64u; ++y) {
            for (uint32_t x = 0; x < 64u; ++x) {
                const float u = (float(x) + 0.5f) / 32.0f - 1.0f;
                const float v = 1.0f - (float(y) + 0.5f) / 32.0f;
                const float z2 = std::max(0.0f, 1.0f - u * u - v * v);
                const float nz = std::sqrt(z2);
                const float diff = std::max(0.0f, u * -0.4f + v * 0.6f + nz * 0.69f);
                const float rim = 0.25f * (1.0f - nz);
                const uint8_t r = uint8_t(std::clamp((0.28f + 0.62f * diff + rim) * 255.0f, 0.0f, 255.0f));
                const uint8_t g = uint8_t(std::clamp((0.27f + 0.58f * diff + rim) * 255.0f, 0.0f, 255.0f));
                const uint8_t b = uint8_t(std::clamp((0.26f + 0.55f * diff + rim) * 255.0f, 0.0f, 255.0f));
                const size_t p = (size_t(y) * 64u + x) * 4u;
                def_matcap[p + 0] = r;
                def_matcap[p + 1] = g;
                def_matcap[p + 2] = b;
                def_matcap[p + 3] = 255;
            }
        }
        upload_matcap(def_matcap);
    }

    void write_persistent_descriptors() {
        const auto h_srv = make_struct_srv_desc(hash_table_cap, 4);
        const auto m_srv = make_struct_srv_desc(opt.meta_pool_cap, sizeof(BrickMetaGPU));
        const auto bf_srv = make_struct_srv_desc(opt.meta_pool_cap, 4);
        const auto req_srv = make_struct_srv_desc(lod_req_queue_total, sizeof(LodRequestGPU));
        const auto job_srv = make_struct_srv_desc(lod_stream_stage_base + 4096u, sizeof(LodBakeJobGPU));
        const uint32_t arena_words_cap = (opt.token_arena_words > 0u) ? opt.token_arena_words : 8388608u;
        const auto arena_srv = make_struct_srv_desc(arena_words_cap, 4);

        const auto h_uav = make_struct_uav_desc(hash_table_cap, 4);
        const auto m_uav = make_struct_uav_desc(opt.meta_pool_cap, sizeof(BrickMetaGPU));
        const auto lru_uav = make_struct_uav_desc(opt.meta_pool_cap, 4);
        const auto fs_uav = make_struct_uav_desc(max_atlas_slots, 4);
        const auto fm_uav = make_struct_uav_desc(opt.meta_pool_cap, 4);
        const auto rs_uav = make_struct_uav_desc(lod_req_seen_mask + 1u, 4);
        const auto rq_uav = make_struct_uav_desc(lod_req_queue_total, sizeof(LodRequestGPU));
        const auto job_uav = make_struct_uav_desc(lod_stream_stage_base + 4096u, sizeof(LodBakeJobGPU));
        const auto arena_uav = make_struct_uav_desc(arena_words_cap, 4);
        const auto ctr_uav = make_raw_uav_desc(64);
        const auto ind_uav = make_raw_uav_desc(64);
        const auto diag_srv = make_raw_srv_desc(frame_width * frame_height * 4u);
        const auto diag_uav = make_raw_uav_desc(frame_width * frame_height * 4u);

        D3D12_SHADER_RESOURCE_VIEW_DESC atlas_srv{};
        atlas_srv.Format = DXGI_FORMAT_R16_SNORM;
        atlas_srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        atlas_srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        atlas_srv.Texture3D.MipLevels = 1;

        D3D12_UNORDERED_ACCESS_VIEW_DESC atlas_uav{};
        atlas_uav.Format = DXGI_FORMAT_R16_SNORM;
        atlas_uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
        atlas_uav.Texture3D.WSize = opt.slot_count_z * lod_brick_side;

        D3D12_SHADER_RESOURCE_VIEW_DESC matcap_srv{};
        matcap_srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        matcap_srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        matcap_srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        matcap_srv.Texture2D.MipLevels = 1;

        D3D12_UNORDERED_ACCESS_VIEW_DESC frame_uav{};
        frame_uav.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        frame_uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;

        // Pass 1: evict UAV u0..u5
        device->CreateUnorderedAccessView(hash_table.Get(), nullptr, &h_uav, cpu_slot(kEvictUavBase + 0));
        device->CreateUnorderedAccessView(brick_meta.Get(), nullptr, &m_uav, cpu_slot(kEvictUavBase + 1));
        device->CreateUnorderedAccessView(brick_lru.Get(), nullptr, &lru_uav, cpu_slot(kEvictUavBase + 2));
        device->CreateUnorderedAccessView(free_slot_stack.Get(), nullptr, &fs_uav, cpu_slot(kEvictUavBase + 3));
        device->CreateUnorderedAccessView(free_meta_stack.Get(), nullptr, &fm_uav, cpu_slot(kEvictUavBase + 4));
        device->CreateUnorderedAccessView(counters.Get(), nullptr, &ctr_uav, cpu_slot(kEvictUavBase + 5));

        // Pass 2: render SRV t1..t5 + UAV u0..u5
        device->CreateShaderResourceView(hash_table.Get(), &h_srv, cpu_slot(kRenderSrvBase + 1));
        device->CreateShaderResourceView(brick_meta.Get(), &m_srv, cpu_slot(kRenderSrvBase + 2));
        device->CreateShaderResourceView(atlas_tex.Get(), &atlas_srv, cpu_slot(kRenderSrvBase + 3));
        device->CreateShaderResourceView(matcap_tex.Get(), &matcap_srv, cpu_slot(kRenderSrvBase + 4));
        device->CreateShaderResourceView(brick_bake_frame.Get(), &bf_srv, cpu_slot(kRenderSrvBase + 5));
        device->CreateUnorderedAccessView(frame_tex.Get(), nullptr, &frame_uav, cpu_slot(kRenderUavBase + 0));
        device->CreateUnorderedAccessView(brick_lru.Get(), nullptr, &lru_uav, cpu_slot(kRenderUavBase + 1));
        device->CreateUnorderedAccessView(req_seen.Get(), nullptr, &rs_uav, cpu_slot(kRenderUavBase + 2));
        device->CreateUnorderedAccessView(req_queue.Get(), nullptr, &rq_uav, cpu_slot(kRenderUavBase + 3));
        device->CreateUnorderedAccessView(counters.Get(), nullptr, &ctr_uav, cpu_slot(kRenderUavBase + 4));
        device->CreateUnorderedAccessView(diag_buf.Get(), nullptr, &diag_uav, cpu_slot(kRenderUavBase + 5));

        // Pass 3: prep SRV t0 + UAV u0..u6
        device->CreateShaderResourceView(req_queue.Get(), &req_srv, cpu_slot(kPrepSrvBase + 0));
        device->CreateUnorderedAccessView(hash_table.Get(), nullptr, &h_uav, cpu_slot(kPrepUavBase + 0));
        device->CreateUnorderedAccessView(brick_meta.Get(), nullptr, &m_uav, cpu_slot(kPrepUavBase + 1));
        device->CreateUnorderedAccessView(free_slot_stack.Get(), nullptr, &fs_uav, cpu_slot(kPrepUavBase + 2));
        device->CreateUnorderedAccessView(free_meta_stack.Get(), nullptr, &fm_uav, cpu_slot(kPrepUavBase + 3));
        device->CreateUnorderedAccessView(bake_jobs.Get(), nullptr, &job_uav, cpu_slot(kPrepUavBase + 4));
        device->CreateUnorderedAccessView(counters.Get(), nullptr, &ctr_uav, cpu_slot(kPrepUavBase + 5));
        device->CreateUnorderedAccessView(indirect_args.Get(), nullptr, &ind_uav, cpu_slot(kPrepUavBase + 6));

        // Pass 4: select UAV u0..u2
        device->CreateUnorderedAccessView(bake_jobs.Get(), nullptr, &job_uav, cpu_slot(kSelectUavBase + 0));
        device->CreateUnorderedAccessView(token_arena.Get(), nullptr, &arena_uav, cpu_slot(kSelectUavBase + 1));
        device->CreateUnorderedAccessView(counters.Get(), nullptr, &ctr_uav, cpu_slot(kSelectUavBase + 2));

        // Pass 5: bake SRV t2..t3 + UAV u0..u6
        device->CreateShaderResourceView(bake_jobs.Get(), &job_srv, cpu_slot(kBakeSrvBase + 2));
        device->CreateShaderResourceView(token_arena.Get(), &arena_srv, cpu_slot(kBakeSrvBase + 3));
        device->CreateUnorderedAccessView(atlas_tex.Get(), nullptr, &atlas_uav, cpu_slot(kBakeUavBase + 0));
        device->CreateUnorderedAccessView(brick_meta.Get(), nullptr, &m_uav, cpu_slot(kBakeUavBase + 1));
        device->CreateUnorderedAccessView(brick_lru.Get(), nullptr, &lru_uav, cpu_slot(kBakeUavBase + 2));
        device->CreateUnorderedAccessView(free_slot_stack.Get(), nullptr, &fs_uav, cpu_slot(kBakeUavBase + 3));
        device->CreateUnorderedAccessView(counters.Get(), nullptr, &ctr_uav, cpu_slot(kBakeUavBase + 4));
        device->CreateUnorderedAccessView(brick_bake_frame.Get(), nullptr, &lru_uav, cpu_slot(kBakeUavBase + 5));
        device->CreateUnorderedAccessView(brick_eval_band.Get(), nullptr, &lru_uav, cpu_slot(kBakeUavBase + 6));

        // Pass 6: error SRV t0 + UAV u0..u1
        device->CreateShaderResourceView(diag_buf.Get(), &diag_srv, cpu_slot(kErrorSrvBase + 0));
        device->CreateUnorderedAccessView(frame_tex.Get(), nullptr, &frame_uav, cpu_slot(kErrorUavBase + 0));
        device->CreateUnorderedAccessView(counters.Get(), nullptr, &ctr_uav, cpu_slot(kErrorUavBase + 1));

        // Pass 7: rehash compact UAV u0..u2
        device->CreateUnorderedAccessView(hash_table.Get(), nullptr, &h_uav, cpu_slot(kRehashUavBase + 0));
        device->CreateUnorderedAccessView(brick_meta.Get(), nullptr, &m_uav, cpu_slot(kRehashUavBase + 1));
        device->CreateUnorderedAccessView(counters.Get(), nullptr, &ctr_uav, cpu_slot(kRehashUavBase + 2));

        // Pass 8: invalidate dirty / commit SRV t0..t1 + UAV u0..u6
        const auto dbox_srv = make_struct_srv_desc(UINT(sdf::DirtyRegion::max_coalesced_boxes * 2u), 16);
        device->CreateShaderResourceView(dirty_boxes_buf.res.Get(), &dbox_srv, cpu_slot(kInvalidateSrvBase + 0));
        device->CreateShaderResourceView(brick_eval_band.Get(), &bf_srv, cpu_slot(kInvalidateSrvBase + 1));
        device->CreateUnorderedAccessView(hash_table.Get(), nullptr, &h_uav, cpu_slot(kInvalidateUavBase + 0));
        device->CreateUnorderedAccessView(brick_meta.Get(), nullptr, &m_uav, cpu_slot(kInvalidateUavBase + 1));
        device->CreateUnorderedAccessView(free_slot_stack.Get(), nullptr, &fs_uav, cpu_slot(kInvalidateUavBase + 2));
        device->CreateUnorderedAccessView(free_meta_stack.Get(), nullptr, &fm_uav, cpu_slot(kInvalidateUavBase + 3));
        device->CreateUnorderedAccessView(bake_jobs.Get(), nullptr, &job_uav, cpu_slot(kInvalidateUavBase + 4));
        device->CreateUnorderedAccessView(counters.Get(), nullptr, &ctr_uav, cpu_slot(kInvalidateUavBase + 5));
        device->CreateUnorderedAccessView(indirect_args.Get(), nullptr, &ind_uav, cpu_slot(kInvalidateUavBase + 6));

        // Pass 9: hash_k4 SRV t0..t1 (UAV u0..u1 bound lazily on test_only_hash_k4_bricks)
        device->CreateShaderResourceView(brick_meta.Get(), &m_srv, cpu_slot(kHashK4SrvBase + 0));
        device->CreateShaderResourceView(atlas_tex.Get(), &atlas_srv, cpu_slot(kHashK4SrvBase + 1));

        // Pass 10: shade_material persistent descriptors (t0=diag, t11=matcap, t12..14=paint, t16..18=cache, t19=materials, u0=frame_tex)
        device->CreateShaderResourceView(diag_buf.Get(), &diag_srv, cpu_slot(kShadeSrvBase + 0));
        device->CreateShaderResourceView(matcap_tex.Get(), &matcap_srv, cpu_slot(kShadeSrvBase + 11));
        write_paint_descriptors();
        write_materials_descriptor();
        write_contours_descriptor();
        device->CreateShaderResourceView(hash_table.Get(), &h_srv, cpu_slot(kShadeSrvBase + 16));
        device->CreateShaderResourceView(brick_meta.Get(), &m_srv, cpu_slot(kShadeSrvBase + 17));
        device->CreateShaderResourceView(atlas_tex.Get(), &atlas_srv, cpu_slot(kShadeSrvBase + 18));
        device->CreateUnorderedAccessView(frame_tex.Get(), nullptr, &frame_uav, cpu_slot(kShadeUavBase + 0));
        write_path_diag_and_frame();

        // Pass 11: SSAO (t0=diag, u0=frame_tex) + non-shader-visible UAV clear slot for diag_buf
        device->CreateShaderResourceView(diag_buf.Get(), &diag_srv, cpu_slot(kSsaoSrvBase + 0));
        device->CreateUnorderedAccessView(frame_tex.Get(), nullptr, &frame_uav, cpu_slot(kSsaoUavBase + 0));
        device->CreateUnorderedAccessView(diag_buf.Get(), nullptr, &diag_uav, clear_cpu_heap->GetCPUDescriptorHandleForHeapStart());
    }

    void write_contours_descriptor() {
        const auto c_srv = make_struct_srv_desc(
            static_cast<UINT>(contours_buf.capacity / sizeof(sdf_engine::ContourSegGPU)),
            sizeof(sdf_engine::ContourSegGPU));
        device->CreateShaderResourceView(contours_buf.res.Get(), &c_srv, cpu_slot(kSelectSrvBase + 11));
        device->CreateShaderResourceView(contours_buf.res.Get(), &c_srv, cpu_slot(kBakeSrvBase + 4));
        device->CreateShaderResourceView(contours_buf.res.Get(), &c_srv, cpu_slot(kErrorSrvBase + 4));
        device->CreateShaderResourceView(contours_buf.res.Get(), &c_srv, cpu_slot(kShadeSrvBase + 20));
        device->CreateShaderResourceView(contours_buf.res.Get(), &c_srv, cpu_slot(kPathSrvEvenBase + 22));
        device->CreateShaderResourceView(contours_buf.res.Get(), &c_srv, cpu_slot(kPathSrvOddBase + 22));
    }

    void write_materials_descriptor() {
        const auto mat_srv = make_struct_srv_desc(
            static_cast<UINT>(materials_buf.capacity / sizeof(MaterialGPU)), sizeof(MaterialGPU));
        device->CreateShaderResourceView(materials_buf.res.Get(), &mat_srv, cpu_slot(kShadeSrvBase + 19));
        device->CreateShaderResourceView(materials_buf.res.Get(), &mat_srv, cpu_slot(kPathSrvEvenBase + 19));
        device->CreateShaderResourceView(materials_buf.res.Get(), &mat_srv, cpu_slot(kPathSrvOddBase + 19));
    }

    void write_paint_descriptors() {
        const auto pst_srv = make_struct_srv_desc(
            static_cast<UINT>(paint_stamps_buf.capacity / sizeof(PaintStampGPU)), sizeof(PaintStampGPU));
        const auto pbvh_srv = make_struct_srv_desc(
            static_cast<UINT>(paint_bvh_buf.capacity / sizeof(PaintBvhNodeGPU)), sizeof(PaintBvhNodeGPU));
        const auto pidx_srv = make_struct_srv_desc(
            static_cast<UINT>(paint_idx_buf.capacity / 4u), 4);
        for (UINT base : {UINT(kShadeSrvBase), UINT(kPathSrvEvenBase), UINT(kPathSrvOddBase)}) {
            device->CreateShaderResourceView(paint_stamps_buf.res.Get(), &pst_srv, cpu_slot(base + 12));
            device->CreateShaderResourceView(paint_bvh_buf.res.Get(), &pbvh_srv, cpu_slot(base + 13));
            device->CreateShaderResourceView(paint_idx_buf.res.Get(), &pidx_srv, cpu_slot(base + 14));
        }
    }

    void write_path_diag_and_frame() {
        const auto diag_srv = make_raw_srv_desc(frame_width * frame_height * 4u);
        D3D12_SHADER_RESOURCE_VIEW_DESC matcap_srv{};
        matcap_srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        matcap_srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        matcap_srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        matcap_srv.Texture2D.MipLevels = 1;
        D3D12_SHADER_RESOURCE_VIEW_DESC ibl_srv{};
        ibl_srv.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        ibl_srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        ibl_srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        ibl_srv.Texture2D.MipLevels = 1;
        const auto dummy_srv = make_raw_srv_desc(64u);

        for (UINT base : {UINT(kPathSrvEvenBase), UINT(kPathSrvOddBase)}) {
            device->CreateShaderResourceView(diag_buf.Get(), &diag_srv, cpu_slot(base + 0));
            device->CreateShaderResourceView(matcap_tex.Get(), &matcap_srv, cpu_slot(base + 11));
            for (UINT ds = 15u; ds <= 18u; ++ds) {
                device->CreateShaderResourceView(diag_buf.Get(), &dummy_srv, cpu_slot(base + ds));
            }
            if (ibl_tex) {
                device->CreateShaderResourceView(ibl_tex.Get(), &ibl_srv, cpu_slot(base + 21));
            }
        }
        D3D12_UNORDERED_ACCESS_VIEW_DESC frame_uav{};
        frame_uav.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        frame_uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        device->CreateUnorderedAccessView(frame_tex.Get(), nullptr, &frame_uav, cpu_slot(kDenoiseUavBase + 0));
    }

    void ensure_path_pipelines() {
        if (path_render_pso && denoise_pso) return;
        if (!path_render_root) {
            path_render_root = create_table_root(device.Get(), 23, 3, 48, true, true, true);
        }
        if (!denoise_root) {
            denoise_root = create_table_root(device.Get(), 3, 1, 32, false, true, false);
        }
        if (!path_render_pso) {
            path_render_pso = compute_pipeline(device.Get(), path_render_root.Get(), lod_path_render_bytecode);
        }
        if (!denoise_pso) {
            denoise_pso = compute_pipeline(device.Get(), denoise_root.Get(), lod_denoise_bytecode);
        }
        for (uint32_t ci = 0; ci < 8u; ++ci) {
            if (!path_env_cbs[ci]) {
                path_env_cbs[ci] = buffer(device.Get(), 256u, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
                const D3D12_RANGE empty{0, 0};
                check(path_env_cbs[ci]->Map(0, &empty, &path_env_mapped[ci]), "Map(path_env_cb)");
                std::memset(path_env_mapped[ci], 0, 256u);
            }
        }
        if (!ibl_tex) {
            D3D12_RESOURCE_DESC idesc{};
            idesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
            idesc.Width = 1; idesc.Height = 1; idesc.DepthOrArraySize = 1; idesc.MipLevels = 1;
            idesc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
            idesc.SampleDesc.Count = 1;
            ibl_tex = resource(device.Get(), idesc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            ibl_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        }
    }

    void ensure_path_textures(uint32_t w, uint32_t h) {
        ensure_path_pipelines();
        if (path_tex_w == w && path_tex_h == h && hdr_accum_tex[0] && hdr_accum_tex[1] &&
            albedo_aux_tex && normal_aux_tex && oidn_hdr_tex) {
            return;
        }
        flush_queue();
        path_tex_w = w;
        path_tex_h = h;
        path_spp = 0;
        oidn_valid = false;
        oidn_spp_tag = 0;

        D3D12_RESOURCE_DESC td{};
        td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Width = w;
        td.Height = h;
        td.DepthOrArraySize = 1;
        td.MipLevels = 1;
        td.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        td.SampleDesc.Count = 1;
        td.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

        for (int i = 0; i < 2; ++i) {
            hdr_accum_tex[i] = resource(device.Get(), td, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            hdr_accum_state[i] = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        }
        albedo_aux_tex = resource(device.Get(), td, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        albedo_aux_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        normal_aux_tex = resource(device.Get(), td, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        normal_aux_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        oidn_hdr_tex = resource(device.Get(), td, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        oidn_hdr_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = 1;
        D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
        uav.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;

        // Even sample reads hdr[1], writes hdr[0]; Odd sample reads hdr[0], writes hdr[1]
        device->CreateShaderResourceView(hdr_accum_tex[1].Get(), &srv, cpu_slot(kPathSrvEvenBase + 20));
        device->CreateShaderResourceView(hdr_accum_tex[0].Get(), &srv, cpu_slot(kPathSrvOddBase + 20));

        device->CreateUnorderedAccessView(hdr_accum_tex[0].Get(), nullptr, &uav, cpu_slot(kPathUavEvenBase + 0));
        device->CreateUnorderedAccessView(albedo_aux_tex.Get(), nullptr, &uav, cpu_slot(kPathUavEvenBase + 1));
        device->CreateUnorderedAccessView(normal_aux_tex.Get(), nullptr, &uav, cpu_slot(kPathUavEvenBase + 2));

        device->CreateUnorderedAccessView(hdr_accum_tex[1].Get(), nullptr, &uav, cpu_slot(kPathUavOddBase + 0));
        device->CreateUnorderedAccessView(albedo_aux_tex.Get(), nullptr, &uav, cpu_slot(kPathUavOddBase + 1));
        device->CreateUnorderedAccessView(normal_aux_tex.Get(), nullptr, &uav, cpu_slot(kPathUavOddBase + 2));

        device->CreateShaderResourceView(hdr_accum_tex[0].Get(), &srv, cpu_slot(kDenoiseSrvEvenBase + 0));
        device->CreateShaderResourceView(albedo_aux_tex.Get(), &srv, cpu_slot(kDenoiseSrvEvenBase + 1));
        device->CreateShaderResourceView(normal_aux_tex.Get(), &srv, cpu_slot(kDenoiseSrvEvenBase + 2));

        device->CreateShaderResourceView(hdr_accum_tex[1].Get(), &srv, cpu_slot(kDenoiseSrvOddBase + 0));
        device->CreateShaderResourceView(albedo_aux_tex.Get(), &srv, cpu_slot(kDenoiseSrvOddBase + 1));
        device->CreateShaderResourceView(normal_aux_tex.Get(), &srv, cpu_slot(kDenoiseSrvOddBase + 2));

        device->CreateShaderResourceView(oidn_hdr_tex.Get(), &srv, cpu_slot(kDenoiseSrvOidnBase + 0));
        device->CreateShaderResourceView(albedo_aux_tex.Get(), &srv, cpu_slot(kDenoiseSrvOidnBase + 1));
        device->CreateShaderResourceView(normal_aux_tex.Get(), &srv, cpu_slot(kDenoiseSrvOidnBase + 2));

        write_path_diag_and_frame();
        if (!has_ibl_tex && !default_ibl_uploaded && ibl_tex) {
            const float zeros[4]{0.0f, 0.0f, 0.0f, 1.0f};
            auto up = buffer(device.Get(), 256u, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
            D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
            const auto idesc = ibl_tex->GetDesc();
            device->GetCopyableFootprints(&idesc, 0, 1, 0, &fp, nullptr, nullptr, nullptr);
            void* mapped = nullptr;
            const D3D12_RANGE empty{0, 0};
            check(up->Map(0, &empty, &mapped), "Map(default ibl)");
            std::memcpy(static_cast<uint8_t*>(mapped) + fp.Offset, zeros, sizeof(zeros));
            up->Unmap(0, &empty);
            check(allocator->Reset(), "Reset(default ibl)");
            check(list->Reset(allocator.Get(), nullptr), "Reset(default ibl list)");
            set_state(list.Get(), ibl_tex.Get(), ibl_state, D3D12_RESOURCE_STATE_COPY_DEST);
            D3D12_TEXTURE_COPY_LOCATION dl{ibl_tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
            D3D12_TEXTURE_COPY_LOCATION sl{up.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, fp};
            list->CopyTextureRegion(&dl, 0, 0, 0, &sl, nullptr);
            set_state(list.Get(), ibl_tex.Get(), ibl_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            check(list->Close(), "Close(default ibl)");
            ID3D12CommandList* lists[] = {list.Get()};
            queue->ExecuteCommandLists(1, lists);
            flush_queue();
            default_ibl_uploaded = true;
        }
    }

    static bool same_path_cam(const LodCameraParams& a, const LodCameraParams& b) noexcept {
        auto feq = [](float x, float y) noexcept { return std::abs(x - y) <= 1e-5f; };
        return a.ortho_mode == b.ortho_mode &&
               feq(a.proj_scale_x, b.proj_scale_x) &&
               feq(a.proj_scale_y, b.proj_scale_y) &&
               feq(a.near_t, b.near_t) &&
               feq(a.far_t, b.far_t) &&
               feq(a.eye[0], b.eye[0]) && feq(a.eye[1], b.eye[1]) && feq(a.eye[2], b.eye[2]) &&
               feq(a.right[0], b.right[0]) && feq(a.right[1], b.right[1]) && feq(a.right[2], b.right[2]) &&
               feq(a.up[0], b.up[0]) && feq(a.up[1], b.up[1]) && feq(a.up[2], b.up[2]) &&
               feq(a.forward[0], b.forward[0]) && feq(a.forward[1], b.forward[1]) && feq(a.forward[2], b.forward[2]);
    }

    static bool same_path_accum_env(const sdf_engine::RenderEnvDesc& a, const sdf_engine::RenderEnvDesc& b) noexcept {
        auto feq = [](float x, float y) noexcept { return std::abs(x - y) <= 1e-5f; };
        return a.env_mode == b.env_mode &&
               a.max_bounces == b.max_bounces &&
               a.enable_ground == b.enable_ground &&
               a.auto_ground_z == b.auto_ground_z &&
               a.ground_axis == b.ground_axis &&
               feq(a.sun_elevation_deg, b.sun_elevation_deg) &&
               feq(a.sun_azimuth_deg, b.sun_azimuth_deg) &&
               feq(a.sun_angular_deg, b.sun_angular_deg) &&
               feq(a.sun_intensity, b.sun_intensity) &&
               feq(a.sun_color[0], b.sun_color[0]) && feq(a.sun_color[1], b.sun_color[1]) && feq(a.sun_color[2], b.sun_color[2]) &&
               feq(a.sky_intensity, b.sky_intensity) &&
               feq(a.sky_zenith[0], b.sky_zenith[0]) && feq(a.sky_zenith[1], b.sky_zenith[1]) && feq(a.sky_zenith[2], b.sky_zenith[2]) &&
               feq(a.sky_horizon[0], b.sky_horizon[0]) && feq(a.sky_horizon[1], b.sky_horizon[1]) && feq(a.sky_horizon[2], b.sky_horizon[2]) &&
               feq(a.ibl_rotation_deg, b.ibl_rotation_deg) &&
               feq(a.ibl_intensity, b.ibl_intensity) &&
               feq(a.ground_z_mm, b.ground_z_mm) &&
               feq(a.ground_rough, b.ground_rough) &&
               feq(a.ground_albedo[0], b.ground_albedo[0]) && feq(a.ground_albedo[1], b.ground_albedo[1]) && feq(a.ground_albedo[2], b.ground_albedo[2]) &&
               feq(a.bounce_gi, b.bounce_gi) &&
               feq(a.aperture_mm, b.aperture_mm) &&
               feq(a.focus_dist_mm, b.focus_dist_mm);
    }

    sdf_lod::RenderEnvGPU build_render_env_gpu(uint32_t sample_idx, bool for_denoise) const noexcept {
        constexpr float kPi = 3.14159265359f;
        sdf_lod::RenderEnvGPU g{};
        g.envMode = render_env_cur.env_mode;
        g.sampleIndex = sample_idx;
        g.maxBounces = std::clamp(render_env_cur.max_bounces, 1u, 6u);
        const bool use_oidn_here = for_denoise && oidn_valid && (render_env_cur.use_oidn != 0u);
        const bool y_up_world = (render_env_cur.ground_axis == 1u);
        g.flags = (render_env_cur.tone_map_aces != 0u ? 1u : 0u) |
                  (render_env_cur.enable_ground != 0u ? 2u : 0u) |
                  (has_ibl_tex ? 4u : 0u) |
                  (use_oidn_here ? 8u : 0u) |
                  16u |
                  (y_up_world ? 32u : 0u);

        const float el = std::clamp(render_env_cur.sun_elevation_deg, -85.0f, 89.0f) * kPi / 180.0f;
        const float az = render_env_cur.sun_azimuth_deg * kPi / 180.0f;
        if (y_up_world) {
            g.sunDirX = std::cos(el) * std::cos(az);
            g.sunDirY = std::sin(el);
            g.sunDirZ = std::cos(el) * std::sin(az);
        } else {
            g.sunDirX = std::cos(el) * std::cos(az);
            g.sunDirY = std::cos(el) * std::sin(az);
            g.sunDirZ = std::sin(el);
        }
        const float half_sun = std::clamp(render_env_cur.sun_angular_deg, 0.2f, 25.0f) * 0.5f * kPi / 180.0f;
        g.sunCosHalfAngle = std::cos(half_sun);

        g.sunColorR = render_env_cur.sun_color[0];
        g.sunColorG = render_env_cur.sun_color[1];
        g.sunColorB = render_env_cur.sun_color[2];
        g.sunIntensity = std::max(0.0f, render_env_cur.sun_intensity);

        g.skyZenithR = render_env_cur.sky_zenith[0];
        g.skyZenithG = render_env_cur.sky_zenith[1];
        g.skyZenithB = render_env_cur.sky_zenith[2];
        g.skyIntensity = std::max(0.0f, render_env_cur.sky_intensity);

        g.skyHorizonR = render_env_cur.sky_horizon[0];
        g.skyHorizonG = render_env_cur.sky_horizon[1];
        g.skyHorizonB = render_env_cur.sky_horizon[2];
        g.iblRotationRad = render_env_cur.ibl_rotation_deg * kPi / 180.0f;

        g.iblIntensity = std::max(0.0f, render_env_cur.ibl_intensity);
        g.iblWidth = float(std::max(1u, ibl_w));
        g.iblHeight = float(std::max(1u, ibl_h));
        float auto_gz = render_env_cur.ground_z_mm;
        const int g_ax = y_up_world ? 1 : 2;
        if (render_env_cur.auto_ground_z != 0u &&
            current_scene.domain_bounds.lower[g_ax] <= current_scene.domain_bounds.upper[g_ax] &&
            std::abs(current_scene.domain_bounds.lower[g_ax]) < 1e9f) {
            auto_gz = current_scene.domain_bounds.lower[g_ax];
        }
        g.groundZ = auto_gz;

        g.groundAlbedoR = render_env_cur.ground_albedo[0];
        g.groundAlbedoG = render_env_cur.ground_albedo[1];
        g.groundAlbedoB = render_env_cur.ground_albedo[2];
        g.groundRough = std::clamp(render_env_cur.ground_rough, 0.02f, 1.0f);

        g.exposureScale = std::pow(2.0f, std::clamp(render_env_cur.exposure_ev, -8.0f, 8.0f));
        g.invGamma = 1.0f / std::clamp(render_env_cur.gamma, 0.5f, 4.0f);
        g.vignette = std::clamp(render_env_cur.vignette, 0.0f, 2.0f);
        g.bloomIntensity = std::clamp(render_env_cur.bloom_intensity, 0.0f, 2.0f);

        g.bounceGi = std::clamp(render_env_cur.bounce_gi, 0.0f, 2.0f);
        g.apertureMm = std::max(0.0f, render_env_cur.aperture_mm);
        g.focusDistMm = std::max(5.0f, render_env_cur.focus_dist_mm);
        g.denoiseStrength = std::clamp(render_env_cur.denoise_strength, 0.0f, 1.0f);
        return g;
    }

    uint32_t upload_path_env_cb(const sdf_lod::RenderEnvGPU& g) noexcept {
        const uint32_t idx = path_env_cursor;
        path_env_cursor = (path_env_cursor + 1u) % 8u;
        std::memcpy(path_env_mapped[idx], &g, sizeof(g));
        return idx;
    }

    void check_and_update_path_state(const LodCameraParams& cam) {
        ensure_path_textures(frame_width, frame_height);
        const bool need_reset =
            (render_env_cur.reset_accum != 0u) ||
            (last_path_scene_rev != scene_rev) ||
            !have_last_path_cam ||
            !same_path_cam(last_path_cam, cam) ||
            !same_path_accum_env(last_path_env, render_env_cur);
        if (need_reset) {
            path_spp = 0u;
            oidn_valid = false;
            oidn_spp_tag = 0u;
            render_env_cur.reset_accum = 0u;
            last_path_scene_rev = scene_rev;
            last_path_cam = cam;
            have_last_path_cam = true;
            last_path_env = render_env_cur;
        }
    }

    void write_scene_descriptors(const LodSceneData&) {
        const auto c_srv = make_raw_srv_desc(static_cast<UINT>(coarse_lookup.capacity / 4u));
        const auto bvh_srv = make_raw_srv_desc(static_cast<UINT>(bvh_buf.capacity / 4u));
        const auto ins_srv = make_raw_srv_desc(static_cast<UINT>(instructions_buf.capacity / 4u));
        const auto ets_srv = make_struct_srv_desc(static_cast<UINT>(edit_to_seq_buf.capacity / 4u), 4);
        const auto unx_srv = make_struct_srv_desc(static_cast<UINT>(unindexed_buf.capacity / 4u), 4);
        const auto grp_srv = make_struct_srv_desc(static_cast<UINT>(struct_seqs_buf.capacity / sizeof(LodGroupGPU)), sizeof(LodGroupGPU));
        const auto isq_srv = make_struct_srv_desc(static_cast<UINT>(intersect_seqs_buf.capacity / 8u), 8);
        const auto edt_srv = make_raw_srv_desc(static_cast<UINT>(edits_buf.capacity / 4u));
        const auto bnd_srv = make_raw_srv_desc(static_cast<UINT>(all_bounds_buf.capacity / 4u));
        const auto tbvh_srv = make_raw_srv_desc(static_cast<UINT>(tail_bvh_buf.capacity / 4u));
        const auto tets_srv = make_struct_srv_desc(static_cast<UINT>(tail_edit_to_seq_buf.capacity / 4u), 4);
        const auto stg_srv = make_struct_srv_desc(static_cast<UINT>(seq_to_group_buf.capacity / 4u), 4);

        device->CreateShaderResourceView(coarse_lookup.res.Get(), &c_srv, cpu_slot(kRenderSrvBase + 0));

        device->CreateShaderResourceView(bvh_buf.res.Get(), &bvh_srv, cpu_slot(kSelectSrvBase + 0));
        device->CreateShaderResourceView(instructions_buf.res.Get(), &ins_srv, cpu_slot(kSelectSrvBase + 1));
        device->CreateShaderResourceView(edit_to_seq_buf.res.Get(), &ets_srv, cpu_slot(kSelectSrvBase + 2));
        device->CreateShaderResourceView(unindexed_buf.res.Get(), &unx_srv, cpu_slot(kSelectSrvBase + 3));
        device->CreateShaderResourceView(struct_seqs_buf.res.Get(), &grp_srv, cpu_slot(kSelectSrvBase + 4));
        device->CreateShaderResourceView(intersect_seqs_buf.res.Get(), &isq_srv, cpu_slot(kSelectSrvBase + 5));
        device->CreateShaderResourceView(edits_buf.res.Get(), &edt_srv, cpu_slot(kSelectSrvBase + 6));
        device->CreateShaderResourceView(tail_bvh_buf.res.Get(), &tbvh_srv, cpu_slot(kSelectSrvBase + 7));
        device->CreateShaderResourceView(tail_edit_to_seq_buf.res.Get(), &tets_srv, cpu_slot(kSelectSrvBase + 8));
        device->CreateShaderResourceView(all_bounds_buf.res.Get(), &bnd_srv, cpu_slot(kSelectSrvBase + 9));
        device->CreateShaderResourceView(seq_to_group_buf.res.Get(), &stg_srv, cpu_slot(kSelectSrvBase + 10));

        device->CreateShaderResourceView(edits_buf.res.Get(), &edt_srv, cpu_slot(kBakeSrvBase + 0));
        device->CreateShaderResourceView(instructions_buf.res.Get(), &ins_srv, cpu_slot(kBakeSrvBase + 1));

        device->CreateShaderResourceView(edits_buf.res.Get(), &edt_srv, cpu_slot(kErrorSrvBase + 1));
        device->CreateShaderResourceView(all_bounds_buf.res.Get(), &bnd_srv, cpu_slot(kErrorSrvBase + 2));
        device->CreateShaderResourceView(instructions_buf.res.Get(), &ins_srv, cpu_slot(kErrorSrvBase + 3));

        // Pass 10 & 12: shade_material + path_render scene SRVs t1..t10
        for (UINT base : {UINT(kShadeSrvBase), UINT(kPathSrvEvenBase), UINT(kPathSrvOddBase)}) {
            device->CreateShaderResourceView(edits_buf.res.Get(), &edt_srv, cpu_slot(base + 1));
            device->CreateShaderResourceView(instructions_buf.res.Get(), &ins_srv, cpu_slot(base + 2));
            device->CreateShaderResourceView(bvh_buf.res.Get(), &bvh_srv, cpu_slot(base + 3));
            device->CreateShaderResourceView(edit_to_seq_buf.res.Get(), &ets_srv, cpu_slot(base + 4));
            device->CreateShaderResourceView(tail_bvh_buf.res.Get(), &tbvh_srv, cpu_slot(base + 5));
            device->CreateShaderResourceView(tail_edit_to_seq_buf.res.Get(), &tets_srv, cpu_slot(base + 6));
            device->CreateShaderResourceView(unindexed_buf.res.Get(), &unx_srv, cpu_slot(base + 7));
            device->CreateShaderResourceView(struct_seqs_buf.res.Get(), &grp_srv, cpu_slot(base + 8));
            device->CreateShaderResourceView(seq_to_group_buf.res.Get(), &stg_srv, cpu_slot(base + 9));
            device->CreateShaderResourceView(intersect_seqs_buf.res.Get(), &isq_srv, cpu_slot(base + 10));
        }
        device->CreateShaderResourceView(coarse_lookup.res.Get(), &c_srv, cpu_slot(kShadeSrvBase + 15));
    }

    void upload_matcap(std::span<const uint8_t> matcap_rgba) {
        if (matcap_rgba.size() != 64u * 64u * 4u) throw std::runtime_error("Matcap must be 64x64 RGBA8");
        if (cached_matcap.size() == matcap_rgba.size() &&
            std::equal(cached_matcap.begin(), cached_matcap.end(), matcap_rgba.begin())) {
            return;
        }
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
        const auto desc = matcap_tex->GetDesc();
        device->GetCopyableFootprints(&desc, 0, 1, 0, &fp, nullptr, nullptr, nullptr);
        void* mapped = nullptr;
        const D3D12_RANGE empty{0, 0};
        check(matcap_upload->Map(0, &empty, &mapped), "Map(matcap LOD)");
        auto* dst = static_cast<uint8_t*>(mapped) + fp.Offset;
        for (uint32_t y = 0; y < 64u; ++y) {
            std::memcpy(dst + size_t(y) * fp.Footprint.RowPitch, matcap_rgba.data() + size_t(y) * 64u * 4u, 64u * 4u);
        }
        matcap_upload->Unmap(0, nullptr);
        cached_matcap.assign(matcap_rgba.begin(), matcap_rgba.end());

        check(allocator->Reset(), "Reset(matcap LOD)");
        check(list->Reset(allocator.Get(), nullptr), "Reset(matcap list LOD)");
        set_state(list.Get(), matcap_tex.Get(), matcap_state, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_TEXTURE_COPY_LOCATION dl{matcap_tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        D3D12_TEXTURE_COPY_LOCATION sl{matcap_upload.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, fp};
        list->CopyTextureRegion(&dl, 0, 0, 0, &sl, nullptr);
        set_state(list.Get(), matcap_tex.Get(), matcap_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        check(list->Close(), "Close(matcap LOD)");
        ID3D12CommandList* lists[] = {list.Get()};
        queue->ExecuteCommandLists(1, lists);
        flush_queue();
    }

    LodRenderConstants make_render_constants(const LodCameraParams& cam) const {
        LodRenderConstants c{};
        c.width = frame_width;
        c.height = frame_height;
        c.orthoMode = cam.ortho_mode;
        c.frameIndex = frame_counter;
        c.eyeX = cam.eye[0]; c.eyeY = cam.eye[1]; c.eyeZ = cam.eye[2];
        c.nearT = cam.near_t;
        c.rightX = cam.right[0]; c.rightY = cam.right[1]; c.rightZ = cam.right[2];
        c.farT = cam.far_t;
        c.upX = cam.up[0]; c.upY = cam.up[1]; c.upZ = cam.up[2];
        c.projScaleX = cam.proj_scale_x;
        c.forwardX = cam.forward[0]; c.forwardY = cam.forward[1]; c.forwardZ = cam.forward[2];
        c.projScaleY = cam.proj_scale_y;
        c.coarseFirstX = current_scene.coarse_first[0];
        c.coarseFirstY = current_scene.coarse_first[1];
        c.coarseFirstZ = current_scene.coarse_first[2];
        c.kTop = current_scene.k_top;
        c.coarseGridX = current_scene.coarse_grid[0];
        c.coarseGridY = current_scene.coarse_grid[1];
        c.coarseGridZ = current_scene.coarse_grid[2];
        const uint32_t eff_min = std::min(std::max(current_scene.min_lod_level, min_level_override), current_scene.k_top);
        c.minLodLevel = lod_pack_level_layout(eff_min, opt.slot_shift_x, opt.slot_shift_y);
        c.hashMask = hash_table_cap - 1u;
        uint32_t fl = cam.debug_mode & lod_debug_mask;
        if (cam.allow_void_solid) fl |= lod_flag_solid_void;
        if (cam.freeze_stream) fl |= lod_flag_freeze_stream;
        if (cam.error_full_frame) fl |= lod_flag_error_full;
        c.flags = fl;
        c.lodScale = std::max(0.05f, cam.lod_scale);
        c.reqQueueCap = lod_max_raw_requests;
        return c;
    }

    LodStepStats decode_counters(ID3D12Resource* rb) const {
        void* mapped = nullptr;
        const D3D12_RANGE range{0, lod_counters_bytes};
        check(rb->Map(0, &range, &mapped), "Map(counters rb)");
        const auto* w = static_cast<const uint32_t*>(mapped);
        LodStepStats st{};
        st.raw_requests = w[lod_ctr_req_count / 4];
        st.free_slots = w[lod_ctr_free_slot_top / 4];
        st.max_atlas_slots = max_atlas_slots;
        st.free_meta = w[lod_ctr_free_meta_top / 4];
        st.max_meta_pool = opt.meta_pool_cap;
        st.accepted_bakes = w[lod_ctr_accepted_count / 4];
        st.tombstones = w[lod_ctr_tombstone_count / 4];
        st.has_pending = w[lod_ctr_has_pending / 4];
        st.select_overflow = w[lod_ctr_select_overflow / 4];
        st.error_checked = w[lod_ctr_error_checked / 4];
        st.error_within_half = w[lod_ctr_error_within_half / 4];
        const D3D12_RANGE empty{0, 0};
        rb->Unmap(0, &empty);
        return st;
    }

    std::vector<LodRequestGPU> collect_seed_requests(const LodSceneData& target_scene,
                                                     const sdf::DirtyRegion& seed_dirty,
                                                     float seed_min_radius_mm,
                                                     uint32_t seed_target_level,
                                                     bool mark_subcell_hint) const {
        std::vector<LodRequestGPU> out;
        if (seed_dirty.empty() || target_scene.k_top == 0u) return out;

        uint32_t k_seed = seed_target_level;
        if (k_seed == 0xffffffffu) {
            const float target_h = std::max(lod_base_spacing_mm,
                                            std::min(std::max(0.0625f, seed_min_radius_mm * 0.5f), 0.25f));
            k_seed = 0u;
            while (k_seed + 1u < target_scene.k_top &&
                   lod_base_spacing_mm * static_cast<float>(1u << k_seed) * 2.0f <= target_h + 1e-6f) {
                ++k_seed;
            }
            const uint32_t eff_min = std::min(std::max(target_scene.min_lod_level, min_level_override),
                                              target_scene.k_top);
            k_seed = std::clamp(k_seed, eff_min, target_scene.k_top - 1u);
        } else {
            k_seed = std::min(k_seed, target_scene.k_top - 1u);
        }

        std::vector<uint64_t> seen_keys;
        seen_keys.reserve(256);

        for (int lev = static_cast<int>(target_scene.k_top) - 1;
             lev >= static_cast<int>(k_seed) && out.size() < lod_max_raw_requests; --lev) {
            const uint32_t ulev = static_cast<uint32_t>(lev);
            const double D = 7.0 * static_cast<double>(lod_base_spacing_mm) * static_cast<double>(1u << ulev);
            const double pad = static_cast<double>(target_scene.eval_band[ulev]) + 1e-3;
            const uint32_t hint_bit = (mark_subcell_hint && ulev > k_seed) ? 1u : 0u;

            for (const auto& bx_box : seed_dirty.boxes()) {
                if (out.size() >= lod_max_raw_requests) break;
                const int32_t x0 = static_cast<int32_t>(std::floor((static_cast<double>(bx_box.lower[0]) - pad) / D));
                const int32_t y0 = static_cast<int32_t>(std::floor((static_cast<double>(bx_box.lower[1]) - pad) / D));
                const int32_t z0 = static_cast<int32_t>(std::floor((static_cast<double>(bx_box.lower[2]) - pad) / D));
                const int32_t x1 = static_cast<int32_t>(std::floor((static_cast<double>(bx_box.upper[0]) + pad) / D));
                const int32_t y1 = static_cast<int32_t>(std::floor((static_cast<double>(bx_box.upper[1]) + pad) / D));
                const int32_t z1 = static_cast<int32_t>(std::floor((static_cast<double>(bx_box.upper[2]) + pad) / D));

                for (int32_t bz = z0; bz <= z1 && out.size() < lod_max_raw_requests; ++bz) {
                    for (int32_t by = y0; by <= y1 && out.size() < lod_max_raw_requests; ++by) {
                        for (int32_t bx = x0; bx <= x1 && out.size() < lod_max_raw_requests; ++bx) {
                            const uint32_t ux = static_cast<uint32_t>(bx + int32_t(lod_coord_bias)) & 0xffffu;
                            const uint32_t uy = static_cast<uint32_t>(by + int32_t(lod_coord_bias)) & 0xffffu;
                            const uint32_t uz = static_cast<uint32_t>(bz + int32_t(lod_coord_bias)) & 0xffffu;
                            const uint32_t key_lo = ux | (uy << 16);
                            const uint32_t key_hi = uz | ((ulev & 0xfu) << 16);
                            const uint64_t packed = uint64_t(key_lo) | (uint64_t(key_hi) << 32);
                            if (std::find(seen_keys.begin(), seen_keys.end(), packed) != seen_keys.end()) continue;
                            seen_keys.push_back(packed);

                            const uint32_t rank = static_cast<uint32_t>(std::min<size_t>(out.size(), 0xfffu));
                            LodRequestGPU req{};
                            req.key_lo = key_lo;
                            req.key_hi = key_hi;
                            req.priority = ((ulev & 0xfu) << 28) | ((0xfffu - rank) << 16) | hint_bit;
                            req.parent_meta = 0u;
                            out.push_back(req);
                        }
                    }
                }
            }
        }
        return out;
    }

    template <class StageFn>
    LodIncrementalStats run_dirty_invalidate_and_bake(
        const LodSceneData& target_scene,
        const sdf::DirtyRegion& dirty,
        size_t extra_upload_bytes,
        StageFn&& stage_fn,
        bool wait_for_gpu,
        BenchGpuBudget* budget,
        Clock::time_point call_start,
        bool mark_subcell_hint = false,
        const sdf::DirtyRegion* seed_dirty = nullptr,
        float seed_min_radius_mm = 0.0f,
        uint32_t seed_target_level = 0xffffffffu) {
        LodIncrementalStats stats{};
        const auto& boxes = dirty.boxes();
        const uint32_t box_count = static_cast<uint32_t>(std::min<size_t>(boxes.size(), sdf::DirtyRegion::max_coalesced_boxes));
        stats.dirty_boxes = box_count;
        if (box_count == 0u) return stats;

        std::vector<std::array<float, 4>> dboxes(size_t(box_count) * 2u);
        for (uint32_t i = 0; i < box_count; ++i) {
            dboxes[size_t(i) * 2u + 0u] = {boxes[i].lower[0], boxes[i].lower[1], boxes[i].lower[2], 0.0f};
            dboxes[size_t(i) * 2u + 1u] = {boxes[i].upper[0], boxes[i].upper[1], boxes[i].upper[2], 0.0f};
        }

        const std::vector<LodRequestGPU> seed_reqs = seed_dirty
            ? collect_seed_requests(target_scene, *seed_dirty, seed_min_radius_mm, seed_target_level, mark_subcell_hint)
            : std::vector<LodRequestGPU>{};
        const size_t seed_upload_bytes = seed_reqs.empty() ? 0u : (seed_reqs.size() * sizeof(LodRequestGPU) + 64u);

        const uint32_t coarse_count = target_scene.coarse_grid[0] * target_scene.coarse_grid[1] * target_scene.coarse_grid[2];
        const LodBakeConstants bconst = make_bake_constants(target_scene, opt, ++frame_counter);

        poll_completed_slots();
        auto& fs = begin_slot(extra_upload_bytes + dboxes.size() * 16u + seed_upload_bytes + 1024u);
        auto* l = fs.list.Get();
        size_t off = 0;

        stage_fn(fs, off);
        stage_copy(fs, off, dirty_boxes_buf, 0, dboxes.data(), dboxes.size() * 16u);
        transition_scene_srvs(l);

        ID3D12DescriptorHeap* heaps[] = {heap.Get()};
        l->SetDescriptorHeaps(1, heaps);

        if (latest_ring_stats.tombstones > hash_table_cap / 4u) {
            set_state(l, hash_table.Get(), hash_state, D3D12_RESOURCE_STATE_COPY_DEST);
            set_state(l, counters.Get(), counters_state, D3D12_RESOURCE_STATE_COPY_DEST);
            l->CopyBufferRegion(hash_table.Get(), 0, init_hash_empty.Get(), 0, size_t(hash_table_cap) * 4u);
            l->CopyBufferRegion(counters.Get(), lod_ctr_tombstone_count, init_zero.Get(), 0, 4);

            set_state(l, hash_table.Get(), hash_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            set_state(l, brick_meta.Get(), meta_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            set_state(l, counters.Get(), counters_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            const std::array<uint32_t, 4> rehash_consts{opt.meta_pool_cap, hash_table_cap - 1u, 0u, 0u};
            l->SetPipelineState(rehash_pso.Get());
            l->SetComputeRootSignature(rehash_root.Get());
            l->SetComputeRootDescriptorTable(0, gpu_slot(kRehashUavBase));
            l->SetComputeRoot32BitConstants(1, 4, rehash_consts.data(), 0);
            l->Dispatch((opt.meta_pool_cap + 255u) / 256u, 1, 1);
            uav_barrier(l);
        }

        const uint32_t pre_evict_floor = std::max(512u, opt.evict_target_free_slots);
        if (latest_ring_stats.free_slots < pre_evict_floor) {
            set_state(l, hash_table.Get(), hash_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            set_state(l, brick_meta.Get(), meta_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            set_state(l, brick_lru.Get(), lru_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            set_state(l, free_slot_stack.Get(), free_slot_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            set_state(l, free_meta_stack.Get(), free_meta_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            set_state(l, counters.Get(), counters_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            const std::array<uint32_t, 4> evict_consts{
                frame_counter, hash_table_cap - 1u, opt.meta_pool_cap, opt.evict_target_free_slots
            };
            l->SetPipelineState(evict_pso.Get());
            l->SetComputeRootSignature(evict_root.Get());
            l->SetComputeRootDescriptorTable(0, gpu_slot(kEvictUavBase));
            l->SetComputeRoot32BitConstants(1, 4, evict_consts.data(), 0);
            l->Dispatch(1, 1, 1);
            uav_barrier(l);
        }

        set_state(l, counters.Get(), counters_state, D3D12_RESOURCE_STATE_COPY_DEST);
        set_state(l, indirect_args.Get(), indirect_state, D3D12_RESOURCE_STATE_COPY_DEST);
        l->CopyBufferRegion(counters.Get(), lod_ctr_arena_head, init_zero.Get(), 0, 8); // arena_head + accepted_count
        l->CopyBufferRegion(counters.Get(), lod_ctr_select_overflow, init_zero.Get(), 0, 4);
        l->CopyBufferRegion(indirect_args.Get(), 0, init_indirect.Get(), 0, 16);

        // Pass 0/1: DirtyBounds scan across gBrickMeta -> queue jobs / overflow-evict -> commit free slots
        l->EndQuery(clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, fs.query_base + 0);
        set_state(l, brick_eval_band.Get(), eval_band_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, hash_table.Get(), hash_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        set_state(l, brick_meta.Get(), meta_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        set_state(l, free_slot_stack.Get(), free_slot_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        set_state(l, free_meta_stack.Get(), free_meta_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        set_state(l, bake_jobs.Get(), jobs_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        set_state(l, counters.Get(), counters_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        set_state(l, indirect_args.Get(), indirect_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        LodInvalidateConstants inv{};
        inv.coarseCount = coarse_scattered ? opt.meta_pool_cap : coarse_count;
        inv.metaPoolCap = opt.meta_pool_cap;
        inv.dirtyBoxCount = box_count;
        inv.hashMask = hash_table_cap - 1u;
        inv.maxSyncJobs = lod_max_sync_jobs_cap;
        inv.slotReserve = 64u;
        inv.pad0 = mark_subcell_hint ? 1u : 0u;

        l->SetPipelineState(invalidate_pso.Get());
        l->SetComputeRootSignature(invalidate_root.Get());
        l->SetComputeRootDescriptorTable(0, gpu_slot(kInvalidateSrvBase));
        l->SetComputeRootDescriptorTable(1, gpu_slot(kInvalidateUavBase));

        inv.passMode = 0u;
        l->SetComputeRoot32BitConstants(2, sizeof(LodInvalidateConstants) / 4, &inv, 0);
        l->Dispatch((inv.coarseCount + 63u) / 64u, 1, 1);
        uav_barrier(l);

        const uint32_t fine_start = coarse_scattered ? base_coarse_count : coarse_count;
        if (opt.meta_pool_cap > fine_start) {
            inv.coarseCount = fine_start;
            inv.passMode = 1u;
            l->SetComputeRoot32BitConstants(2, sizeof(LodInvalidateConstants) / 4, &inv, 0);
            l->Dispatch((opt.meta_pool_cap - fine_start + 63u) / 64u, 1, 1);
        }
        uav_barrier(l);

        l->SetPipelineState(invalidate_commit_pso.Get());
        l->Dispatch(1, 1, 1);
        l->EndQuery(clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, fs.query_base + 1);

        // Pass 2: ExecuteIndirect(select -> bake) over dirty jobs only
        l->EndQuery(clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, fs.query_base + 2);
        set_state(l, indirect_args.Get(), indirect_state, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
        set_state(l, token_arena.Get(), arena_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        uav_barrier(l);

        l->SetPipelineState(active_select_pso());
        l->SetComputeRootSignature(select_root.Get());
        l->SetComputeRootDescriptorTable(0, gpu_slot(kSelectSrvBase));
        l->SetComputeRootDescriptorTable(1, gpu_slot(kSelectUavBase));
        l->SetComputeRoot32BitConstants(2, sizeof(LodBakeConstants) / 4, &bconst, 0);
        l->ExecuteIndirect(dispatch_sig.Get(), 1, indirect_args.Get(), 0, nullptr, 0);

        set_state(l, bake_jobs.Get(), jobs_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, token_arena.Get(), arena_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, atlas_tex.Get(), atlas_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        set_state(l, brick_lru.Get(), lru_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        set_state(l, brick_bake_frame.Get(), bake_frame_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        set_state(l, brick_eval_band.Get(), eval_band_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        uav_barrier(l);

        l->SetPipelineState(active_bake_pso());
        l->SetComputeRootSignature(bake_root.Get());
        l->SetComputeRootDescriptorTable(0, gpu_slot(kBakeSrvBase));
        l->SetComputeRootDescriptorTable(1, gpu_slot(kBakeUavBase));
        l->SetComputeRoot32BitConstants(2, sizeof(LodBakeConstants) / 4, &bconst, 0);
        l->ExecuteIndirect(dispatch_sig.Get(), 1, indirect_args.Get(), 0, nullptr, 0);
        uav_barrier(l);

        if (!seed_reqs.empty()) {
            const uint32_t seed_cnt = static_cast<uint32_t>(seed_reqs.size());
            const size_t rq_off = stage_write(fs, off, seed_reqs.data(), seed_reqs.size() * sizeof(LodRequestGPU));
            const size_t sc_off = stage_write(fs, off, &seed_cnt, 4u);

            set_state(l, req_queue.Get(), req_queue_state, D3D12_RESOURCE_STATE_COPY_DEST);
            set_state(l, counters.Get(), counters_state, D3D12_RESOURCE_STATE_COPY_DEST);
            set_state(l, indirect_args.Get(), indirect_state, D3D12_RESOURCE_STATE_COPY_DEST);
            l->CopyBufferRegion(req_queue.Get(), 0, fs.upload_buf.Get(), rq_off, seed_reqs.size() * sizeof(LodRequestGPU));
            l->CopyBufferRegion(counters.Get(), lod_ctr_req_count, fs.upload_buf.Get(), sc_off, 4u);
            l->CopyBufferRegion(counters.Get(), lod_ctr_arena_head, init_zero.Get(), 0, 8u); // arena_head + accepted_count
            l->CopyBufferRegion(counters.Get(), lod_ctr_has_pending, init_zero.Get(), 0, 4u);
            l->CopyBufferRegion(counters.Get(), lod_ctr_bank_unique_base, init_zero.Get(), 0, 192u); // bank_unique + 44 level buckets
            l->CopyBufferRegion(indirect_args.Get(), 0, init_indirect.Get(), 0, 16u);

            set_state(l, req_queue.Get(), req_queue_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            set_state(l, bake_jobs.Get(), jobs_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            set_state(l, counters.Get(), counters_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            set_state(l, indirect_args.Get(), indirect_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

            LodBakeConstants seed_consts = bconst;
            seed_consts.maxBakePerFrame = lod_max_raw_requests;

            l->SetPipelineState(prep_pso.Get());
            l->SetComputeRootSignature(prep_root.Get());
            l->SetComputeRootDescriptorTable(0, gpu_slot(kPrepSrvBase));
            l->SetComputeRootDescriptorTable(1, gpu_slot(kPrepUavBase));
            l->SetComputeRoot32BitConstants(2, sizeof(LodBakeConstants) / 4, &seed_consts, 0);
            l->Dispatch(lod_req_bank_count, 1, 1);

            uav_barrier(l, bake_jobs.Get());
            uav_barrier(l, counters.Get());

            l->SetPipelineState(commit_pso.Get());
            l->SetComputeRootSignature(prep_root.Get());
            l->SetComputeRootDescriptorTable(0, gpu_slot(kPrepSrvBase));
            l->SetComputeRootDescriptorTable(1, gpu_slot(kPrepUavBase));
            l->SetComputeRoot32BitConstants(2, sizeof(LodBakeConstants) / 4, &seed_consts, 0);
            l->Dispatch(1, 1, 1);

            set_state(l, indirect_args.Get(), indirect_state, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
            set_state(l, token_arena.Get(), arena_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            uav_barrier(l);

            l->SetPipelineState(active_select_pso());
            l->SetComputeRootSignature(select_root.Get());
            l->SetComputeRootDescriptorTable(0, gpu_slot(kSelectSrvBase));
            l->SetComputeRootDescriptorTable(1, gpu_slot(kSelectUavBase));
            l->SetComputeRoot32BitConstants(2, sizeof(LodBakeConstants) / 4, &seed_consts, 0);
            l->ExecuteIndirect(dispatch_sig.Get(), 1, indirect_args.Get(), 0, nullptr, 0);

            set_state(l, bake_jobs.Get(), jobs_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            set_state(l, token_arena.Get(), arena_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            uav_barrier(l);

            l->SetPipelineState(active_bake_pso());
            l->SetComputeRootSignature(bake_root.Get());
            l->SetComputeRootDescriptorTable(0, gpu_slot(kBakeSrvBase));
            l->SetComputeRootDescriptorTable(1, gpu_slot(kBakeUavBase));
            l->SetComputeRoot32BitConstants(2, sizeof(LodBakeConstants) / 4, &seed_consts, 0);
            l->ExecuteIndirect(dispatch_sig.Get(), 1, indirect_args.Get(), 0, nullptr, 0);
            uav_barrier(l);
        }
        l->EndQuery(clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, fs.query_base + 3);

        set_state(l, counters.Get(), counters_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        l->CopyBufferRegion(fs.counters_rb.Get(), 0, counters.Get(), 0, lod_counters_bytes);
        set_state(l, counters.Get(), counters_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        Clock::time_point ready_tp = Clock::now();
        const auto ms = end_slot(fs, 2, wait_for_gpu, budget, &ready_tp, true);
        if (wait_for_gpu) {
            const auto rb = decode_counters(fs.counters_rb.Get());
            latest_ring_stats.last_invalidate_gpu_ms = ms[0];
            latest_ring_stats.last_bake_gpu_ms = ms[1];
            latest_ring_stats.raw_requests = rb.raw_requests;
            latest_ring_stats.free_slots = rb.free_slots;
            latest_ring_stats.max_atlas_slots = rb.max_atlas_slots;
            latest_ring_stats.free_meta = rb.free_meta;
            latest_ring_stats.max_meta_pool = rb.max_meta_pool;
            latest_ring_stats.accepted_bakes = rb.accepted_bakes;
            latest_ring_stats.tombstones = rb.tombstones;
            latest_ring_stats.has_pending = rb.has_pending;
            latest_ring_stats.select_overflow = rb.select_overflow;
            stats.invalidate_gpu_ms = ms[0];
            stats.bake_gpu_ms = ms[1];
            stats.dirty_jobs = rb.accepted_bakes;
            stats.select_overflow = rb.select_overflow;
            stats.total_wall_ms = std::chrono::duration<double, std::milli>(ready_tp - call_start).count();
        } else {
            stats.total_wall_ms = elapsed_ms(call_start);
        }
        return stats;
    }

    bool can_expand_coarse(const LodSceneData& src, const LodSceneData& dst) const {
        if (!has_scene || src.k_top != dst.k_top) return false;
        const uint32_t new_count = dst.coarse_grid[0] * dst.coarse_grid[1] * dst.coarse_grid[2];
        if (new_count == 0 || new_count > max_atlas_slots || new_count >= opt.meta_pool_cap) return false;
        for (int a = 0; a < 3; ++a) {
            const int32_t old_lo = src.coarse_first[a];
            const int32_t old_hi = old_lo + static_cast<int32_t>(src.coarse_grid[a]);
            const int32_t new_lo = dst.coarse_first[a];
            const int32_t new_hi = new_lo + static_cast<int32_t>(dst.coarse_grid[a]);
            if (new_lo > old_lo || new_hi < old_hi) return false;
        }
        return true;
    }

    bool expand_coarse_grid_preserve_cache(const LodSceneData& updated_scene, BenchGpuBudget* budget) {
        if (!can_expand_coarse(current_scene, updated_scene)) return false;
        const uint32_t new_coarse_count = updated_scene.coarse_grid[0] * updated_scene.coarse_grid[1] * updated_scene.coarse_grid[2];
        const uint32_t old_coarse_count = current_scene.coarse_grid[0] * current_scene.coarse_grid[1] * current_scene.coarse_grid[2];
        if (new_coarse_count <= old_coarse_count || coarse_lkp_cpu.size() != old_coarse_count) return false;
        const uint32_t new_bricks_needed = new_coarse_count - old_coarse_count;

        flush_queue();
        for (auto& s : frame_slots) { consume_completed_slot(s); }

        // Read current free_meta_top and free_slot_top
        submit_timed(0, [&](ID3D12GraphicsCommandList* l) {
            set_state(l, counters.Get(), counters_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
            l->CopyBufferRegion(counters_blocking_rb.Get(), 0, counters.Get(), 0, lod_counters_bytes);
            set_state(l, counters.Get(), counters_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }, budget);
        const LodStepStats cur_st = decode_counters(counters_blocking_rb.Get());
        if (cur_st.free_meta < new_bricks_needed + 64u || cur_st.free_slots < 64u) {
            return false;
        }

        const uint32_t fm_base = cur_st.free_meta - new_bricks_needed;
        auto meta_rb = buffer(device.Get(), size_t(new_bricks_needed) * 4u, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
        submit_timed(0, [&](ID3D12GraphicsCommandList* l) {
            set_state(l, free_meta_stack.Get(), free_meta_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
            l->CopyBufferRegion(meta_rb.Get(), 0, free_meta_stack.Get(), size_t(fm_base) * 4u, size_t(new_bricks_needed) * 4u);
            set_state(l, free_meta_stack.Get(), free_meta_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }, nullptr);

        std::vector<uint32_t> popped_metas(new_bricks_needed);
        {
            void* mapped = nullptr;
            const D3D12_RANGE range{0, size_t(new_bricks_needed) * 4u};
            check(meta_rb->Map(0, &range, &mapped), "Map(expand meta rb)");
            std::memcpy(popped_metas.data(), mapped, size_t(new_bricks_needed) * 4u);
            const D3D12_RANGE empty{0, 0};
            meta_rb->Unmap(0, &empty);
        }

        std::vector<uint32_t> new_lkp(new_coarse_count);
        std::vector<std::pair<uint32_t, BrickMetaGPU>> new_meta_patches;
        new_meta_patches.reserve(new_bricks_needed);
        uint32_t pop_cursor = 0;

        for (uint32_t z = 0; z < updated_scene.coarse_grid[2]; ++z) {
            const int32_t bz = updated_scene.coarse_first[2] + static_cast<int32_t>(z);
            for (uint32_t y = 0; y < updated_scene.coarse_grid[1]; ++y) {
                const int32_t by = updated_scene.coarse_first[1] + static_cast<int32_t>(y);
                for (uint32_t x = 0; x < updated_scene.coarse_grid[0]; ++x) {
                    const int32_t bx = updated_scene.coarse_first[0] + static_cast<int32_t>(x);
                    const uint32_t nidx = (z * updated_scene.coarse_grid[1] + y) * updated_scene.coarse_grid[0] + x;

                    const int32_t ox = bx - current_scene.coarse_first[0];
                    const int32_t oy = by - current_scene.coarse_first[1];
                    const int32_t oz = bz - current_scene.coarse_first[2];
                    if (ox >= 0 && ox < static_cast<int32_t>(current_scene.coarse_grid[0]) &&
                        oy >= 0 && oy < static_cast<int32_t>(current_scene.coarse_grid[1]) &&
                        oz >= 0 && oz < static_cast<int32_t>(current_scene.coarse_grid[2])) {
                        const uint32_t oidx = (uint32_t(oz) * current_scene.coarse_grid[1] + uint32_t(oy)) *
                                              current_scene.coarse_grid[0] + uint32_t(ox);
                        new_lkp[nidx] = coarse_lkp_cpu[oidx];
                    } else {
                        const uint32_t metaIdx = popped_metas[pop_cursor++];
                        new_lkp[nidx] = metaIdx;
                        const uint32_t ux = static_cast<uint32_t>(bx + int32_t(lod_coord_bias)) & 0xffffu;
                        const uint32_t uy = static_cast<uint32_t>(by + int32_t(lod_coord_bias)) & 0xffffu;
                        const uint32_t uz = static_cast<uint32_t>(bz + int32_t(lod_coord_bias)) & 0xffffu;
                        BrickMetaGPU m{};
                        m.key_lo = ux | (uy << 16);
                        m.key_hi = uz | ((updated_scene.k_top & 0xfu) << 16);
                        m.slot_state_sign = (lod_no_slot & 0x1fffffu) | (lod_sign_positive << 21) |
                                            (lod_state_valid << 24) | (1u << 27);
                        m.minmax_packed = (32767u) | (32767u << 16);
                        new_meta_patches.emplace_back(metaIdx, m);
                    }
                }
            }
        }

        const bool need_rebind = ensure_scene_buffer(coarse_lookup, size_t(new_coarse_count) * 4u, 65536u);
        if (need_rebind) {
            write_scene_descriptors(updated_scene);
        }

        const size_t need_up = new_lkp.size() * 4u + new_meta_patches.size() * sizeof(BrickMetaGPU) + 64u;
        auto& fs = begin_slot(need_up);
        auto* l = fs.list.Get();
        size_t off = 0;

        stage_copy(fs, off, coarse_lookup, 0, new_lkp.data(), new_lkp.size() * 4u);
        set_state(l, coarse_lookup.res.Get(), coarse_lookup.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

        std::vector<BrickMetaGPU> packed_metas;
        packed_metas.reserve(new_meta_patches.size());
        for (const auto& [mi, m] : new_meta_patches) packed_metas.push_back(m);
        const size_t meta_up_off = stage_write(fs, off, packed_metas.data(), packed_metas.size() * sizeof(BrickMetaGPU));
        const size_t fm_off = stage_write(fs, off, &fm_base, 4u);

        set_state(l, brick_meta.Get(), meta_state, D3D12_RESOURCE_STATE_COPY_DEST);
        set_state(l, brick_eval_band.Get(), eval_band_state, D3D12_RESOURCE_STATE_COPY_DEST);
        set_state(l, counters.Get(), counters_state, D3D12_RESOURCE_STATE_COPY_DEST);

        for (size_t i = 0; i < new_meta_patches.size(); ++i) {
            const uint32_t metaIdx = new_meta_patches[i].first;
            l->CopyBufferRegion(brick_meta.Get(), size_t(metaIdx) * sizeof(BrickMetaGPU),
                                fs.upload_buf.Get(), meta_up_off + i * sizeof(BrickMetaGPU), sizeof(BrickMetaGPU));
            l->CopyBufferRegion(brick_eval_band.Get(), size_t(metaIdx) * 4u, init_zero.Get(), 0, 4u);
        }
        l->CopyBufferRegion(counters.Get(), lod_ctr_free_meta_top, fs.upload_buf.Get(), fm_off, 4u);

        set_state(l, brick_meta.Get(), meta_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, brick_eval_band.Get(), eval_band_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        set_state(l, counters.Get(), counters_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        end_slot(fs, 0, true, nullptr);

        coarse_lkp_cpu = std::move(new_lkp);
        coarse_scattered = true;
        current_scene.coarse_first = updated_scene.coarse_first;
        current_scene.coarse_grid = updated_scene.coarse_grid;
        latest_ring_stats.free_meta = fm_base;
        return true;
    }

    void record_render_commands(ID3D12GraphicsCommandList* l,
                                uint32_t query_base,
                                ID3D12Resource* rb_counters,
                                const LodCameraParams& cam,
                                bool diagnostic,
                                bool copy_to_swapchain,
                                ID3D12Resource* backbuffer) {
        const bool want_path_render = ((cam.debug_mode & 0xffu) == lod_debug_path_render);
        LodRenderConstants rconst = make_render_constants(cam);
        if (want_path_render) {
            rconst.flags = (rconst.flags & ~lod_debug_mask) | lod_debug_shaded;
        }
        const LodBakeConstants bconst = make_bake_constants(current_scene, opt, frame_counter);
        const UINT gx = (frame_width + 7u) / 8u;
        const UINT gy = (frame_height + 7u) / 8u;
        const bool want_shaded = !want_path_render && ((rconst.flags & lod_debug_mask) == lod_debug_shaded);
        const bool want_paint = !want_path_render && !paint_stamps.empty() &&
                                (((rconst.flags & lod_debug_mask) == lod_debug_clay) || want_shaded);
        const bool want_shade_pass = want_shaded || want_paint;
        const bool want_ssao = !want_path_render && cam.enable_ssao &&
                               ((rconst.flags & lod_debug_mask) == lod_debug_clay || want_shaded);
        const bool need_diag = diagnostic || cam.run_error_pass || want_shade_pass || cam.emit_depth_diag || want_ssao || want_path_render;
        const bool do_stream = !cam.freeze_stream;

        last_render_cam = cam;
        last_render_w = frame_width;
        last_render_h = frame_height;

        ID3D12DescriptorHeap* heaps[] = {heap.Get()};
        l->SetDescriptorHeaps(1, heaps);

        if (diag_needs_clear && diag_buf) {
            set_state(l, diag_buf.Get(), diag_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            static constexpr UINT kClearMissDiag[4]{0u, 0u, 0u, 0u};
            l->ClearUnorderedAccessViewUint(
                gpu_slot(kRenderUavBase + 5),
                clear_cpu_heap->GetCPUDescriptorHandleForHeapStart(),
                diag_buf.Get(), kClearMissDiag, 0u, nullptr);
            uav_barrier(l, diag_buf.Get());
            diag_needs_clear = false;
        }

        // 0: Optional tombstone compaction (>25%) + LRU eviction
        l->EndQuery(clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query_base + 0);
        if (do_stream) {
            if (latest_ring_stats.tombstones > hash_table_cap / 4u) {
                set_state(l, hash_table.Get(), hash_state, D3D12_RESOURCE_STATE_COPY_DEST);
                set_state(l, counters.Get(), counters_state, D3D12_RESOURCE_STATE_COPY_DEST);
                l->CopyBufferRegion(hash_table.Get(), 0, init_hash_empty.Get(), 0, size_t(hash_table_cap) * 4);
                l->CopyBufferRegion(counters.Get(), lod_ctr_tombstone_count, init_zero.Get(), 0, 4);

                set_state(l, hash_table.Get(), hash_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                set_state(l, brick_meta.Get(), meta_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                set_state(l, counters.Get(), counters_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                const std::array<uint32_t, 4> rehash_consts{
                    opt.meta_pool_cap, hash_table_cap - 1u, 0u, 0u
                };
                l->SetPipelineState(rehash_pso.Get());
                l->SetComputeRootSignature(rehash_root.Get());
                l->SetComputeRootDescriptorTable(0, gpu_slot(kRehashUavBase));
                l->SetComputeRoot32BitConstants(1, 4, rehash_consts.data(), 0);
                l->Dispatch((opt.meta_pool_cap + 255u) / 256u, 1, 1);
                uav_barrier(l);
            }

            set_state(l, hash_table.Get(), hash_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            set_state(l, brick_meta.Get(), meta_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            set_state(l, brick_lru.Get(), lru_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            set_state(l, free_slot_stack.Get(), free_slot_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            set_state(l, free_meta_stack.Get(), free_meta_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            set_state(l, counters.Get(), counters_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

            const std::array<uint32_t, 4> evict_consts{
                frame_counter,
                hash_table_cap - 1u,
                opt.meta_pool_cap,
                opt.evict_target_free_slots
            };
            l->SetPipelineState(evict_pso.Get());
            l->SetComputeRootSignature(evict_root.Get());
            l->SetComputeRootDescriptorTable(0, gpu_slot(kEvictUavBase));
            l->SetComputeRoot32BitConstants(1, 4, evict_consts.data(), 0);
            l->Dispatch(1, 1, 1);
            uav_barrier(l);
        }
        l->EndQuery(clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query_base + 1);

        // 1: Primary FP32 LOD raycast
        l->EndQuery(clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query_base + 2);
        set_state(l, coarse_lookup.res.Get(), coarse_lookup.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, hash_table.Get(), hash_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, brick_meta.Get(), meta_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, atlas_tex.Get(), atlas_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, brick_bake_frame.Get(), bake_frame_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        set_state(l, frame_tex.Get(), frame_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        set_state(l, brick_lru.Get(), lru_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        set_state(l, req_seen.Get(), req_seen_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        set_state(l, req_queue.Get(), req_queue_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        set_state(l, counters.Get(), counters_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        if (need_diag) {
            set_state(l, diag_buf.Get(), diag_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }

        if (need_diag) {
            l->SetPipelineState(render_diag_pso.Get());
            l->SetComputeRootSignature(render_diag_root.Get());
        } else {
            l->SetPipelineState(render_pso.Get());
            l->SetComputeRootSignature(render_root.Get());
        }
        l->SetComputeRootDescriptorTable(0, gpu_slot(kRenderSrvBase));
        l->SetComputeRootDescriptorTable(1, gpu_slot(kRenderUavBase));
        l->SetComputeRoot32BitConstants(2, sizeof(LodRenderConstants) / 4, &rconst, 0);
        l->Dispatch(gx, gy, 1);

        if (want_shade_pass) {
            uav_barrier(l, diag_buf.Get());
            set_state(l, diag_buf.Get(), diag_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            if (want_paint) {
                set_state(l, paint_stamps_buf.res.Get(), paint_stamps_buf.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                set_state(l, paint_bvh_buf.res.Get(), paint_bvh_buf.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                set_state(l, paint_idx_buf.res.Get(), paint_idx_buf.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            }
            if (want_shaded && !cpu_materials.empty()) {
                set_state(l, materials_buf.res.Get(), materials_buf.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            }
            if (want_shaded && cam.enable_hq_shadows) {
                set_state(l, coarse_lookup.res.Get(), coarse_lookup.state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                set_state(l, hash_table.Get(), hash_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                set_state(l, brick_meta.Get(), meta_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                set_state(l, atlas_tex.Get(), atlas_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            }
            LodShadeConstants sconst{};
            sconst.frame = rconst;
            sconst.editCount = static_cast<uint32_t>(current_scene.edits.size());
            sconst.instCount = static_cast<uint32_t>(current_scene.instructions.size());
            sconst.bvhNodeCount = current_scene.bvh_node_count;
            sconst.bvhIndicesOffset = current_scene.bvh_indices_offset;
            sconst.bvhBoundsOffset = current_scene.bvh_bounds_offset;
            sconst.unindexedCount = static_cast<uint32_t>(current_scene.unindexed_seqs.size());
            sconst.structCount = static_cast<uint32_t>(current_scene.gpu_groups.size());
            sconst.intersectCount = static_cast<uint32_t>(current_scene.intersect_seqs.size());
            sconst.tailBvhNodeCount = current_scene.tail_bvh_node_count;
            sconst.tailBvhEditCount = current_scene.tail_bvh_edit_count;
            sconst.tailBvhIndicesOffset = current_scene.tail_bvh_indices_offset;
            sconst.tailBvhBoundsOffset = current_scene.tail_bvh_bounds_offset;
            sconst.maxChainK = current_scene.max_local_k_mm;
            const uint32_t mat_cnt = static_cast<uint32_t>(std::min<size_t>(cpu_materials.size(), 65535u));
            sconst.shadeFlags = (want_shaded ? 1u : 0u) |
                                (want_paint ? 2u : 0u) |
                                ((want_shaded && cam.enable_hq_shadows) ? 4u : 0u) |
                                ((want_shaded && mat_cnt > 0u) ? 8u : 0u) |
                                (mat_cnt << 16);
            sconst.paintStampCount = static_cast<uint32_t>(paint_stamps.size());
            sconst.paintBvhNodeCount = static_cast<uint32_t>(paint_bvh_nodes.size());
            l->SetPipelineState(shade_pso.Get());
            l->SetComputeRootSignature(shade_root.Get());
            l->SetComputeRootDescriptorTable(0, gpu_slot(kShadeSrvBase));
            l->SetComputeRootDescriptorTable(1, gpu_slot(kShadeUavBase));
            l->SetComputeRoot32BitConstants(2, sizeof(LodShadeConstants) / 4, &sconst, 0);
            l->Dispatch(gx, gy, 1);
            uav_barrier(l, frame_tex.Get());
        }
        if (want_ssao) {
            if (!want_shade_pass) {
                uav_barrier(l, diag_buf.Get());
                set_state(l, diag_buf.Get(), diag_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            }
            struct {
                LodRenderConstants frame;
                float aoRadiusMm;
                float aoStrength;
                uint32_t pad0;
                uint32_t pad1;
            } ssao_c{
                rconst,
                std::clamp(cam.ssao_radius_mm, 0.5f, 64.0f),
                std::clamp(cam.ssao_strength, 0.0f, 1.5f),
                0u,
                0u
            };
            l->SetPipelineState(ssao_pso.Get());
            l->SetComputeRootSignature(ssao_root.Get());
            l->SetComputeRootDescriptorTable(0, gpu_slot(kSsaoSrvBase));
            l->SetComputeRootDescriptorTable(1, gpu_slot(kSsaoUavBase));
            l->SetComputeRoot32BitConstants(2, sizeof(ssao_c) / 4, &ssao_c, 0);
            l->Dispatch(gx, gy, 1);
            uav_barrier(l, frame_tex.Get());
        }
        if (want_path_render) {
            uav_barrier(l, diag_buf.Get());
            set_state(l, diag_buf.Get(), diag_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            transition_scene_srvs(l);
            set_state(l, matcap_tex.Get(), matcap_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            set_state(l, ibl_tex.Get(), ibl_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

            const uint32_t max_spp = std::clamp(render_env_cur.target_spp, 1u, 1024u);
            if (path_spp < max_spp) {
                const uint32_t sample_idx = path_spp;
                const uint32_t write_idx = sample_idx & 1u;
                const uint32_t prev_idx = 1u - write_idx;

                set_state(l, hdr_accum_tex[prev_idx].Get(), hdr_accum_state[prev_idx],
                          D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                set_state(l, hdr_accum_tex[write_idx].Get(), hdr_accum_state[write_idx],
                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                set_state(l, albedo_aux_tex.Get(), albedo_aux_state,
                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                set_state(l, normal_aux_tex.Get(), normal_aux_state,
                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

                LodShadeConstants sconst{};
                sconst.frame = rconst;
                sconst.editCount = static_cast<uint32_t>(current_scene.edits.size());
                sconst.instCount = static_cast<uint32_t>(current_scene.instructions.size());
                sconst.bvhNodeCount = current_scene.bvh_node_count;
                sconst.bvhIndicesOffset = current_scene.bvh_indices_offset;
                sconst.bvhBoundsOffset = current_scene.bvh_bounds_offset;
                sconst.unindexedCount = static_cast<uint32_t>(current_scene.unindexed_seqs.size());
                sconst.structCount = static_cast<uint32_t>(current_scene.gpu_groups.size());
                sconst.intersectCount = static_cast<uint32_t>(current_scene.intersect_seqs.size());
                sconst.tailBvhNodeCount = current_scene.tail_bvh_node_count;
                sconst.tailBvhEditCount = current_scene.tail_bvh_edit_count;
                sconst.tailBvhIndicesOffset = current_scene.tail_bvh_indices_offset;
                sconst.tailBvhBoundsOffset = current_scene.tail_bvh_bounds_offset;
                sconst.maxChainK = current_scene.max_local_k_mm;
                const uint32_t mat_cnt = static_cast<uint32_t>(std::min<size_t>(cpu_materials.size(), 65535u));
                sconst.shadeFlags = 1u |
                                    (!paint_stamps.empty() ? 2u : 0u) |
                                    (cam.enable_hq_shadows ? 4u : 0u) |
                                    (mat_cnt > 0u ? 8u : 0u) |
                                    (mat_cnt << 16);
                sconst.paintStampCount = static_cast<uint32_t>(paint_stamps.size());
                sconst.paintBvhNodeCount = static_cast<uint32_t>(paint_bvh_nodes.size());

                const uint32_t cb_path = upload_path_env_cb(build_render_env_gpu(sample_idx, false));
                l->SetPipelineState(path_render_pso.Get());
                l->SetComputeRootSignature(path_render_root.Get());
                l->SetComputeRootDescriptorTable(0, gpu_slot(write_idx == 0u ? kPathSrvEvenBase : kPathSrvOddBase));
                l->SetComputeRootDescriptorTable(1, gpu_slot(write_idx == 0u ? kPathUavEvenBase : kPathUavOddBase));
                l->SetComputeRoot32BitConstants(2, sizeof(LodShadeConstants) / 4, &sconst, 0);
                l->SetComputeRootConstantBufferView(3, path_env_cbs[cb_path]->GetGPUVirtualAddress());
                l->Dispatch(gx, gy, 1);

                uav_barrier(l, hdr_accum_tex[write_idx].Get());
                uav_barrier(l, albedo_aux_tex.Get());
                uav_barrier(l, normal_aux_tex.Get());

                path_last_written_idx = write_idx;
                ++path_spp;
                oidn_valid = false;
            }

            const bool use_oidn_here = oidn_valid && (render_env_cur.use_oidn != 0u);
            set_state(l, hdr_accum_tex[path_last_written_idx].Get(), hdr_accum_state[path_last_written_idx],
                      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            set_state(l, albedo_aux_tex.Get(), albedo_aux_state,
                      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            set_state(l, normal_aux_tex.Get(), normal_aux_state,
                      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            if (use_oidn_here) {
                set_state(l, oidn_hdr_tex.Get(), oidn_hdr_state,
                          D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            }
            set_state(l, frame_tex.Get(), frame_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

            const uint32_t den_sample_idx = (path_spp > 0u) ? (path_spp - 1u) : 0u;
            const uint32_t cb_den = upload_path_env_cb(build_render_env_gpu(den_sample_idx, true));
            const UINT den_srv_base = use_oidn_here
                ? UINT(kDenoiseSrvOidnBase)
                : (path_last_written_idx == 0u ? UINT(kDenoiseSrvEvenBase) : UINT(kDenoiseSrvOddBase));
            l->SetPipelineState(denoise_pso.Get());
            l->SetComputeRootSignature(denoise_root.Get());
            l->SetComputeRootDescriptorTable(0, gpu_slot(den_srv_base));
            l->SetComputeRootDescriptorTable(1, gpu_slot(kDenoiseUavBase));
            l->SetComputeRoot32BitConstants(2, sizeof(LodRenderConstants) / 4, &rconst, 0);
            l->SetComputeRootConstantBufferView(3, path_env_cbs[cb_den]->GetGPUVirtualAddress());
            l->Dispatch(gx, gy, 1);
            uav_barrier(l, frame_tex.Get());
        }
        l->EndQuery(clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query_base + 3);

        // 2: Streaming GPU pipeline (prep 4 banks -> commit 1 group -> select -> bake via ExecuteIndirect)
        l->EndQuery(clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query_base + 4);
        if (do_stream) {
            uav_barrier(l);
            set_state(l, counters.Get(), counters_state, D3D12_RESOURCE_STATE_COPY_DEST);
            set_state(l, indirect_args.Get(), indirect_state, D3D12_RESOURCE_STATE_COPY_DEST);
            l->CopyBufferRegion(counters.Get(), lod_ctr_accepted_count, init_zero.Get(), 0, 4);
            l->CopyBufferRegion(counters.Get(), lod_ctr_has_pending, init_zero.Get(), 0, 8);
            l->CopyBufferRegion(counters.Get(), lod_ctr_bank_unique_base, init_zero.Get(), 0, 16);
            l->CopyBufferRegion(indirect_args.Get(), 0, init_indirect.Get(), 0, 16);

            set_state(l, req_queue.Get(), req_queue_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            set_state(l, hash_table.Get(), hash_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            set_state(l, brick_meta.Get(), meta_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            set_state(l, free_slot_stack.Get(), free_slot_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            set_state(l, free_meta_stack.Get(), free_meta_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            set_state(l, bake_jobs.Get(), jobs_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            set_state(l, counters.Get(), counters_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            set_state(l, indirect_args.Get(), indirect_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

            l->SetPipelineState(prep_pso.Get());
            l->SetComputeRootSignature(prep_root.Get());
            l->SetComputeRootDescriptorTable(0, gpu_slot(kPrepSrvBase));
            l->SetComputeRootDescriptorTable(1, gpu_slot(kPrepUavBase));
            l->SetComputeRoot32BitConstants(2, sizeof(LodBakeConstants) / 4, &bconst, 0);
            l->Dispatch(lod_req_bank_count, 1, 1);

            uav_barrier(l, bake_jobs.Get());
            uav_barrier(l, counters.Get());

            l->SetPipelineState(commit_pso.Get());
            l->SetComputeRootSignature(prep_root.Get());
            l->SetComputeRootDescriptorTable(0, gpu_slot(kPrepSrvBase));
            l->SetComputeRootDescriptorTable(1, gpu_slot(kPrepUavBase));
            l->SetComputeRoot32BitConstants(2, sizeof(LodBakeConstants) / 4, &bconst, 0);
            l->Dispatch(1, 1, 1);

            set_state(l, indirect_args.Get(), indirect_state, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
            set_state(l, token_arena.Get(), arena_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            uav_barrier(l);

            l->SetPipelineState(active_select_pso());
            l->SetComputeRootSignature(select_root.Get());
            l->SetComputeRootDescriptorTable(0, gpu_slot(kSelectSrvBase));
            l->SetComputeRootDescriptorTable(1, gpu_slot(kSelectUavBase));
            l->SetComputeRoot32BitConstants(2, sizeof(LodBakeConstants) / 4, &bconst, 0);
            l->ExecuteIndirect(dispatch_sig.Get(), 1, indirect_args.Get(), 0, nullptr, 0);

            set_state(l, bake_jobs.Get(), jobs_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            set_state(l, token_arena.Get(), arena_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            set_state(l, atlas_tex.Get(), atlas_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            set_state(l, brick_bake_frame.Get(), bake_frame_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            set_state(l, brick_eval_band.Get(), eval_band_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            uav_barrier(l);

            l->SetPipelineState(active_bake_pso());
            l->SetComputeRootSignature(bake_root.Get());
            l->SetComputeRootDescriptorTable(0, gpu_slot(kBakeSrvBase));
            l->SetComputeRootDescriptorTable(1, gpu_slot(kBakeUavBase));
            l->SetComputeRoot32BitConstants(2, sizeof(LodBakeConstants) / 4, &bconst, 0);
            l->ExecuteIndirect(dispatch_sig.Get(), 1, indirect_args.Get(), 0, nullptr, 0);
            uav_barrier(l);
        }
        l->EndQuery(clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query_base + 5);

        // 3: Optional ErrorVsOracle verification pass
        l->EndQuery(clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query_base + 6);
        if (cam.run_error_pass) {
            if (cam.error_full_frame) {
                set_state(l, counters.Get(), counters_state, D3D12_RESOURCE_STATE_COPY_DEST);
                l->CopyBufferRegion(counters.Get(), lod_ctr_error_checked, init_zero.Get(), 0, 8);
            }
            set_state(l, diag_buf.Get(), diag_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            set_state(l, frame_tex.Get(), frame_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            set_state(l, counters.Get(), counters_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

            struct {
                LodRenderConstants frame;
                uint32_t editCount;
                uint32_t instCount;
                uint32_t bvhBoundsOffset;
                float evalBand;
            } err_consts{
                rconst,
                static_cast<uint32_t>(current_scene.edits.size()),
                static_cast<uint32_t>(current_scene.instructions.size()),
                0u,
                current_scene.global_eval_band
            };
            l->SetPipelineState(active_error_pso());
            l->SetComputeRootSignature(error_root.Get());
            l->SetComputeRootDescriptorTable(0, gpu_slot(kErrorSrvBase));
            l->SetComputeRootDescriptorTable(1, gpu_slot(kErrorUavBase));
            l->SetComputeRoot32BitConstants(2, 36, &err_consts, 0);
            if (cam.error_full_frame) {
                l->Dispatch(gx, gy, 1);
            } else {
                const UINT ex = ((frame_width + 3u) / 4u + 7u) / 8u;
                const UINT ey = ((frame_height + 3u) / 4u + 7u) / 8u;
                l->Dispatch(ex, ey, 1);
            }
            uav_barrier(l);
        }
        l->EndQuery(clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query_base + 7);

        // 4: Copy 64B counters to readback + optional swapchain present
        l->EndQuery(clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query_base + 8);
        set_state(l, counters.Get(), counters_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        l->CopyBufferRegion(rb_counters, 0, counters.Get(), 0, lod_counters_bytes);
        set_state(l, counters.Get(), counters_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        if (copy_to_swapchain && backbuffer) {
            set_state(l, frame_tex.Get(), frame_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
            transition(l, backbuffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
            l->CopyResource(backbuffer, frame_tex.Get());
            transition(l, backbuffer, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
        }
        l->EndQuery(clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, query_base + 9);
    }
};

LodFp32Renderer::LodFp32Renderer(uint32_t frame_width, uint32_t frame_height, const LodRendererOptions& options)
    : impl_(std::make_unique<Impl>(nullptr, nullptr, frame_width, frame_height, options)) {}

LodFp32Renderer::LodFp32Renderer(ID3D12Device* device, ID3D12CommandQueue* direct_queue,
                                 uint32_t frame_width, uint32_t frame_height, const LodRendererOptions& options)
    : impl_(std::make_unique<Impl>(device, direct_queue, frame_width, frame_height, options)) {}

LodFp32Renderer::~LodFp32Renderer() = default;

uint32_t LodFp32Renderer::width() const noexcept { return impl_->frame_width; }
uint32_t LodFp32Renderer::height() const noexcept { return impl_->frame_height; }

void LodFp32Renderer::set_matcap(std::span<const uint8_t> matcap_rgba) {
    impl_->upload_matcap(matcap_rgba);
}

void LodFp32Renderer::force_min_lod_level(uint32_t min_level) {
    impl_->min_level_override = std::min(min_level, 10u);
}

void LodFp32Renderer::set_paint_stamps(std::span<const PaintStampGPU> stamps) {
    impl_->poll_completed_slots();
    impl_->paint_stamps.assign(stamps.begin(), stamps.end());
    ++impl_->scene_rev;
    impl_->paint_bvh_nodes.clear();
    impl_->paint_bvh_indices.clear();
    if (impl_->paint_stamps.empty()) {
        return;
    }

    struct PaintItem {
        float lo[3], hi[3], c[3];
        uint32_t idx;
    };
    std::vector<PaintItem> items;
    items.reserve(impl_->paint_stamps.size());
    for (uint32_t i = 0; i < static_cast<uint32_t>(impl_->paint_stamps.size()); ++i) {
        const auto& s = impl_->paint_stamps[i];
        const float r = std::max(0.05f, s.radiusMm);
        PaintItem it{};
        it.lo[0] = std::min(s.ax, s.bx) - r;
        it.lo[1] = std::min(s.ay, s.by) - r;
        it.lo[2] = std::min(s.az, s.bz) - r;
        it.hi[0] = std::max(s.ax, s.bx) + r;
        it.hi[1] = std::max(s.ay, s.by) + r;
        it.hi[2] = std::max(s.az, s.bz) + r;
        it.c[0] = 0.5f * (it.lo[0] + it.hi[0]);
        it.c[1] = 0.5f * (it.lo[1] + it.hi[1]);
        it.c[2] = 0.5f * (it.lo[2] + it.hi[2]);
        it.idx = i;
        items.push_back(it);
    }

    impl_->paint_bvh_indices.resize(items.size());
    impl_->paint_bvh_nodes.reserve(items.size() * 2u);
    auto build_bvh = [&](const auto& self_fn, uint32_t begin, uint32_t count) -> uint32_t {
        const uint32_t ni = static_cast<uint32_t>(impl_->paint_bvh_nodes.size());
        impl_->paint_bvh_nodes.push_back(PaintBvhNodeGPU{});
        float b_lo[3]{items[begin].lo[0], items[begin].lo[1], items[begin].lo[2]};
        float b_hi[3]{items[begin].hi[0], items[begin].hi[1], items[begin].hi[2]};
        float c_lo[3]{items[begin].c[0], items[begin].c[1], items[begin].c[2]};
        float c_hi[3]{c_lo[0], c_lo[1], c_lo[2]};
        for (uint32_t k = 1u; k < count; ++k) {
            const auto& it = items[begin + k];
            for (int a = 0; a < 3; ++a) {
                b_lo[a] = std::min(b_lo[a], it.lo[a]);
                b_hi[a] = std::max(b_hi[a], it.hi[a]);
                c_lo[a] = std::min(c_lo[a], it.c[a]);
                c_hi[a] = std::max(c_hi[a], it.c[a]);
            }
        }
        impl_->paint_bvh_nodes[ni].loX = b_lo[0];
        impl_->paint_bvh_nodes[ni].loY = b_lo[1];
        impl_->paint_bvh_nodes[ni].loZ = b_lo[2];
        impl_->paint_bvh_nodes[ni].hiX = b_hi[0];
        impl_->paint_bvh_nodes[ni].hiY = b_hi[1];
        impl_->paint_bvh_nodes[ni].hiZ = b_hi[2];

        if (count <= 4u) {
            for (uint32_t k = 0u; k < count; ++k) {
                impl_->paint_bvh_indices[begin + k] = items[begin + k].idx;
            }
            impl_->paint_bvh_nodes[ni].leftOrFirst = begin;
            impl_->paint_bvh_nodes[ni].rightOrCount = 0x80000000u | count;
            return ni;
        }
        int axis = 0;
        if (c_hi[1] - c_lo[1] > c_hi[axis] - c_lo[axis]) axis = 1;
        if (c_hi[2] - c_lo[2] > c_hi[axis] - c_lo[axis]) axis = 2;
        const uint32_t mid = count / 2u;
        if (c_hi[axis] - c_lo[axis] > 1e-5f) {
            std::nth_element(
                items.begin() + begin,
                items.begin() + begin + mid,
                items.begin() + begin + count,
                [axis](const PaintItem& a, const PaintItem& b) { return a.c[axis] < b.c[axis]; });
        }
        const uint32_t left = self_fn(self_fn, begin, mid);
        const uint32_t right = self_fn(self_fn, begin + mid, count - mid);
        impl_->paint_bvh_nodes[ni].leftOrFirst = left;
        impl_->paint_bvh_nodes[ni].rightOrCount = right;
        return ni;
    };
    build_bvh(build_bvh, 0u, static_cast<uint32_t>(items.size()));

    bool realloced = false;
    realloced |= impl_->ensure_scene_buffer(
        impl_->paint_stamps_buf, impl_->paint_stamps.size() * sizeof(PaintStampGPU), 128u << 10);
    realloced |= impl_->ensure_scene_buffer(
        impl_->paint_bvh_buf, impl_->paint_bvh_nodes.size() * sizeof(PaintBvhNodeGPU), 128u << 10);
    realloced |= impl_->ensure_scene_buffer(
        impl_->paint_idx_buf, impl_->paint_bvh_indices.size() * sizeof(uint32_t), 64u << 10);
    if (realloced) {
        impl_->write_paint_descriptors();
    }

    const size_t total_upload = impl_->paint_stamps.size() * sizeof(PaintStampGPU) +
                                impl_->paint_bvh_nodes.size() * sizeof(PaintBvhNodeGPU) +
                                impl_->paint_bvh_indices.size() * sizeof(uint32_t) + 256u;
    auto& fs = impl_->begin_slot(total_upload);
    size_t off = 0;
    impl_->stage_copy(fs, off, impl_->paint_stamps_buf, 0,
                      impl_->paint_stamps.data(), impl_->paint_stamps.size() * sizeof(PaintStampGPU));
    impl_->stage_copy(fs, off, impl_->paint_bvh_buf, 0,
                      impl_->paint_bvh_nodes.data(), impl_->paint_bvh_nodes.size() * sizeof(PaintBvhNodeGPU));
    impl_->stage_copy(fs, off, impl_->paint_idx_buf, 0,
                      impl_->paint_bvh_indices.data(), impl_->paint_bvh_indices.size() * sizeof(uint32_t));
    impl_->transition_scene_srvs(fs.list.Get());
    impl_->end_slot(fs, 0u, false, nullptr);
}

uint32_t LodFp32Renderer::paint_stamp_count() const noexcept {
    return static_cast<uint32_t>(impl_->paint_stamps.size());
}

void LodFp32Renderer::set_materials(std::span<const MaterialGPU> materials) {
    impl_->poll_completed_slots();
    impl_->cpu_materials.assign(materials.begin(), materials.end());
    ++impl_->scene_rev;
    if (impl_->cpu_materials.empty()) {
        return;
    }
    const size_t bytes = impl_->cpu_materials.size() * sizeof(MaterialGPU);
    if (impl_->ensure_scene_buffer(impl_->materials_buf, bytes, 256u * sizeof(MaterialGPU))) {
        impl_->write_materials_descriptor();
    }
    auto& fs = impl_->begin_slot(bytes + 256u);
    size_t off = 0u;
    impl_->stage_copy(fs, off, impl_->materials_buf, 0, impl_->cpu_materials.data(), bytes);
    impl_->set_state(fs.list.Get(), impl_->materials_buf.res.Get(), impl_->materials_buf.state,
                     D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    impl_->end_slot(fs, 0u, false, nullptr);
}

uint32_t LodFp32Renderer::material_count() const noexcept {
    return static_cast<uint32_t>(impl_->cpu_materials.size());
}

void LodFp32Renderer::set_contours(std::span<const sdf_engine::ContourSegGPU> contours) {
    impl_->poll_completed_slots();
    if (impl_->cpu_contours.size() == contours.size() &&
        (contours.empty() || std::memcmp(impl_->cpu_contours.data(), contours.data(),
                                         contours.size() * sizeof(sdf_engine::ContourSegGPU)) == 0)) {
        return;
    }
    impl_->cpu_contours.assign(contours.begin(), contours.end());
    ++impl_->scene_rev;
    if (impl_->cpu_contours.empty()) {
        return;
    }
    const size_t bytes = impl_->cpu_contours.size() * sizeof(sdf_engine::ContourSegGPU);
    if (impl_->ensure_scene_buffer(impl_->contours_buf, bytes, 256u * sizeof(sdf_engine::ContourSegGPU))) {
        impl_->write_contours_descriptor();
    }
    auto& fs = impl_->begin_slot(bytes + 256u);
    size_t off = 0u;
    impl_->stage_copy(fs, off, impl_->contours_buf, 0, impl_->cpu_contours.data(), bytes);
    impl_->set_state(fs.list.Get(), impl_->contours_buf.res.Get(), impl_->contours_buf.state,
                     D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    impl_->end_slot(fs, 0u, false, nullptr);
}

uint32_t LodFp32Renderer::contour_count() const noexcept {
    return static_cast<uint32_t>(impl_->cpu_contours.size());
}

const LodSceneData& LodFp32Renderer::scene() const noexcept {
    return impl_->current_scene;
}

LodSceneStats LodFp32Renderer::set_scene(const LodSceneData& scene, BenchGpuBudget* budget) {
    const auto t_set_start = Clock::now();
    const uint32_t coarse_count = scene.coarse_grid[0] * scene.coarse_grid[1] * scene.coarse_grid[2];
    if (coarse_count == 0 || coarse_count > impl_->max_atlas_slots || coarse_count >= impl_->opt.meta_pool_cap) {
        throw std::invalid_argument(
            "Coarse LOD grid exceeds pool capacity (grid=" +
            std::to_string(scene.coarse_grid[0]) + "x" + std::to_string(scene.coarse_grid[1]) + "x" +
            std::to_string(scene.coarse_grid[2]) + "=" + std::to_string(coarse_count) +
            " k_top=" + std::to_string(scene.k_top) +
            " slots=" + std::to_string(impl_->max_atlas_slots) +
            " meta_cap=" + std::to_string(impl_->opt.meta_pool_cap) +
            " dom=[" + std::to_string(scene.domain_bounds.lower[0]) + "," +
            std::to_string(scene.domain_bounds.lower[1]) + "," +
            std::to_string(scene.domain_bounds.lower[2]) + "]..[" +
            std::to_string(scene.domain_bounds.upper[0]) + "," +
            std::to_string(scene.domain_bounds.upper[1]) + "," +
            std::to_string(scene.domain_bounds.upper[2]) + "] edits=" +
            std::to_string(scene.edits.size()) + ")");
    }
    impl_->flush_queue();
    for (auto& s : impl_->frame_slots) {
        impl_->consume_completed_slot(s);
    }
    impl_->pending_full_rebuild = false;
    impl_->current_scene = scene;
    impl_->recompute_complex_edit_count();
    impl_->has_scene = true;
    ++impl_->scene_rev;
    impl_->frame_counter += 8u; // Invalidate gReqSeen frame stamp cleanly without buffer clear

    std::vector<uint32_t> coarse_lkp(coarse_count);
    std::vector<BrickMetaGPU> coarse_metas(coarse_count);
    std::vector<LodBakeJobGPU> coarse_jobs(coarse_count);

    for (uint32_t z = 0; z < scene.coarse_grid[2]; ++z) {
        for (uint32_t y = 0; y < scene.coarse_grid[1]; ++y) {
            for (uint32_t x = 0; x < scene.coarse_grid[0]; ++x) {
                const uint32_t idx = (z * scene.coarse_grid[1] + y) * scene.coarse_grid[0] + x;
                const int32_t bx = scene.coarse_first[0] + int32_t(x);
                const int32_t by = scene.coarse_first[1] + int32_t(y);
                const int32_t bz = scene.coarse_first[2] + int32_t(z);
                const uint32_t ux = static_cast<uint32_t>(bx + int32_t(lod_coord_bias)) & 0xffffu;
                const uint32_t uy = static_cast<uint32_t>(by + int32_t(lod_coord_bias)) & 0xffffu;
                const uint32_t uz = static_cast<uint32_t>(bz + int32_t(lod_coord_bias)) & 0xffffu;

                coarse_lkp[idx] = idx;
                BrickMetaGPU& m = coarse_metas[idx];
                m.key_lo = ux | (uy << 16);
                m.key_hi = uz | ((scene.k_top & 0xfu) << 16);
                m.slot_state_sign = (idx & 0x1fffffu) | (lod_sign_may_contain << 21) | (1u << 23) |
                                    (lod_state_locked << 24) | (1u << 27);
                m.minmax_packed = 0u;

                LodBakeJobGPU& j = coarse_jobs[idx];
                j.brick_x = bx;
                j.brick_y = by;
                j.brick_z = bz;
                j.level = scene.k_top;
                j.meta_idx = idx;
                j.atlas_slot = idx;
                j.prog_offset = 0;
                j.prog_count = 0;
                j.eval_band = 0.0f;
                j.pad0 = 0;
                j.pad1 = 0;
                j.pad2 = 0;
            }
        }
    }

    impl_->ensure_scene_buffers_for(scene, true);
    impl_->coarse_lkp_cpu = coarse_lkp;
    impl_->base_coarse_count = coarse_count;
    impl_->coarse_scattered = false;

    std::array<uint32_t, 64> init_ctrs{};
    init_ctrs[lod_ctr_free_slot_top / 4] = impl_->max_atlas_slots - coarse_count;
    init_ctrs[lod_ctr_free_meta_top / 4] = impl_->opt.meta_pool_cap - coarse_count;

    const size_t first_batch = std::min<size_t>(2048u, coarse_count);
    const size_t total_scene_upload =
        coarse_lkp.size() * 4u +
        scene.edits.size() * sizeof(sdf_engine::Edit) +
        scene.instructions.size() * sizeof(sdf::BrickInstruction) +
        scene.bvh_bytes.size() +
        scene.all_edit_bounds.size() * sizeof(sdf::Bounds3) +
        scene.edit_to_seq.size() * 4u +
        scene.unindexed_seqs.size() * 4u +
        scene.gpu_groups.size() * sizeof(LodGroupGPU) +
        scene.intersect_seqs.size() * 8u +
        scene.tail_bvh_bytes.size() +
        scene.tail_edit_to_seq.size() * 4u +
        scene.seq_to_group.size() * 4u +
        coarse_metas.size() * sizeof(BrickMetaGPU) +
        lod_counters_bytes +
        first_batch * sizeof(LodBakeJobGPU) + 4096u;

    const LodBakeConstants bake_consts = make_bake_constants(scene, impl_->opt, impl_->frame_counter);
    double total_coarse_ms = 0.0;
    Clock::time_point coarse_ready_tp = t_set_start;

    // Single combined upload + reset + first 2048-brick coarse bake batch (zero per-buffer flush_queue stalls)
    {
        auto& fs = impl_->begin_slot(total_scene_upload);
        auto* l = fs.list.Get();
        size_t off = 0;

        impl_->stage_copy(fs, off, impl_->coarse_lookup, 0, coarse_lkp.data(), coarse_lkp.size() * 4u);
        impl_->stage_copy(fs, off, impl_->edits_buf, 0, scene.edits.data(), scene.edits.size() * sizeof(sdf_engine::Edit));
        impl_->stage_copy(fs, off, impl_->instructions_buf, 0, scene.instructions.data(), scene.instructions.size() * sizeof(sdf::BrickInstruction));
        impl_->stage_copy(fs, off, impl_->bvh_buf, 0, scene.bvh_bytes.data(), scene.bvh_bytes.size());
        impl_->stage_copy(fs, off, impl_->all_bounds_buf, 0, scene.all_edit_bounds.data(), scene.all_edit_bounds.size() * sizeof(sdf::Bounds3));
        impl_->stage_copy(fs, off, impl_->edit_to_seq_buf, 0, scene.edit_to_seq.data(), scene.edit_to_seq.size() * 4u);
        impl_->stage_copy(fs, off, impl_->unindexed_buf, 0, scene.unindexed_seqs.data(), scene.unindexed_seqs.size() * 4u);
        impl_->stage_copy(fs, off, impl_->struct_seqs_buf, 0, scene.gpu_groups.data(), scene.gpu_groups.size() * sizeof(LodGroupGPU));
        impl_->stage_copy(fs, off, impl_->intersect_seqs_buf, 0, scene.intersect_seqs.data(), scene.intersect_seqs.size() * 8u);
        impl_->stage_copy(fs, off, impl_->tail_bvh_buf, 0, scene.tail_bvh_bytes.data(), scene.tail_bvh_bytes.size());
        impl_->stage_copy(fs, off, impl_->tail_edit_to_seq_buf, 0, scene.tail_edit_to_seq.data(), scene.tail_edit_to_seq.size() * 4u);
        impl_->stage_copy(fs, off, impl_->seq_to_group_buf, 0, scene.seq_to_group.data(), scene.seq_to_group.size() * 4u);
        impl_->transition_scene_srvs(l);

        l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, fs.query_base + 0);
        impl_->set_state(l, impl_->hash_table.Get(), impl_->hash_state, D3D12_RESOURCE_STATE_COPY_DEST);
        impl_->set_state(l, impl_->brick_meta.Get(), impl_->meta_state, D3D12_RESOURCE_STATE_COPY_DEST);
        impl_->set_state(l, impl_->brick_lru.Get(), impl_->lru_state, D3D12_RESOURCE_STATE_COPY_DEST);
        impl_->set_state(l, impl_->brick_bake_frame.Get(), impl_->bake_frame_state, D3D12_RESOURCE_STATE_COPY_DEST);
        impl_->set_state(l, impl_->brick_eval_band.Get(), impl_->eval_band_state, D3D12_RESOURCE_STATE_COPY_DEST);
        impl_->set_state(l, impl_->free_slot_stack.Get(), impl_->free_slot_state, D3D12_RESOURCE_STATE_COPY_DEST);
        impl_->set_state(l, impl_->free_meta_stack.Get(), impl_->free_meta_state, D3D12_RESOURCE_STATE_COPY_DEST);
        impl_->set_state(l, impl_->counters.Get(), impl_->counters_state, D3D12_RESOURCE_STATE_COPY_DEST);
        impl_->set_state(l, impl_->bake_jobs.Get(), impl_->jobs_state, D3D12_RESOURCE_STATE_COPY_DEST);

        l->CopyBufferRegion(impl_->hash_table.Get(), 0, impl_->init_hash_empty.Get(), 0, size_t(impl_->hash_table_cap) * 4);
        l->CopyBufferRegion(impl_->brick_meta.Get(), 0, impl_->init_zero.Get(), 0, size_t(impl_->opt.meta_pool_cap) * sizeof(BrickMetaGPU));
        const size_t cm_off = impl_->stage_write(fs, off, coarse_metas.data(), coarse_metas.size() * sizeof(BrickMetaGPU));
        l->CopyBufferRegion(impl_->brick_meta.Get(), 0, fs.upload_buf.Get(), cm_off, coarse_metas.size() * sizeof(BrickMetaGPU));
        l->CopyBufferRegion(impl_->brick_lru.Get(), 0, impl_->init_zero.Get(), 0, size_t(impl_->opt.meta_pool_cap) * 4);
        l->CopyBufferRegion(impl_->brick_bake_frame.Get(), 0, impl_->init_zero.Get(), 0, size_t(impl_->opt.meta_pool_cap) * 4);
        l->CopyBufferRegion(impl_->brick_eval_band.Get(), 0, impl_->init_zero.Get(), 0, size_t(impl_->opt.meta_pool_cap) * 4);
        l->CopyBufferRegion(impl_->free_slot_stack.Get(), 0, impl_->init_slot_stack.Get(), 0, size_t(impl_->max_atlas_slots) * 4);
        l->CopyBufferRegion(impl_->free_meta_stack.Get(), 0, impl_->init_meta_stack.Get(), 0, size_t(impl_->opt.meta_pool_cap) * 4);
        const size_t ctr_off = impl_->stage_write(fs, off, init_ctrs.data(), lod_counters_bytes);
        l->CopyBufferRegion(impl_->counters.Get(), 0, fs.upload_buf.Get(), ctr_off, lod_counters_bytes);

        const size_t job_off = impl_->stage_write(fs, off, coarse_jobs.data(), first_batch * sizeof(LodBakeJobGPU));
        l->CopyBufferRegion(impl_->bake_jobs.Get(), 0, fs.upload_buf.Get(), job_off, first_batch * sizeof(LodBakeJobGPU));

        ID3D12DescriptorHeap* heaps[] = {impl_->heap.Get()};
        l->SetDescriptorHeaps(1, heaps);

        impl_->set_state(l, impl_->bake_jobs.Get(), impl_->jobs_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        impl_->set_state(l, impl_->token_arena.Get(), impl_->arena_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        impl_->set_state(l, impl_->counters.Get(), impl_->counters_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        l->SetPipelineState(impl_->active_select_pso());
        l->SetComputeRootSignature(impl_->select_root.Get());
        l->SetComputeRootDescriptorTable(0, impl_->gpu_slot(kSelectSrvBase));
        l->SetComputeRootDescriptorTable(1, impl_->gpu_slot(kSelectUavBase));
        l->SetComputeRoot32BitConstants(2, sizeof(LodBakeConstants) / 4, &bake_consts, 0);
        l->Dispatch(UINT(first_batch), 1, 1);

        impl_->set_state(l, impl_->bake_jobs.Get(), impl_->jobs_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        impl_->set_state(l, impl_->token_arena.Get(), impl_->arena_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        impl_->set_state(l, impl_->atlas_tex.Get(), impl_->atlas_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        impl_->set_state(l, impl_->brick_meta.Get(), impl_->meta_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        impl_->set_state(l, impl_->brick_lru.Get(), impl_->lru_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        impl_->set_state(l, impl_->brick_bake_frame.Get(), impl_->bake_frame_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        impl_->set_state(l, impl_->brick_eval_band.Get(), impl_->eval_band_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        impl_->set_state(l, impl_->free_slot_stack.Get(), impl_->free_slot_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        uav_barrier(l, impl_->counters.Get());

        l->SetPipelineState(impl_->active_bake_pso());
        l->SetComputeRootSignature(impl_->bake_root.Get());
        l->SetComputeRootDescriptorTable(0, impl_->gpu_slot(kBakeSrvBase));
        l->SetComputeRootDescriptorTable(1, impl_->gpu_slot(kBakeUavBase));
        l->SetComputeRoot32BitConstants(2, sizeof(LodBakeConstants) / 4, &bake_consts, 0);
        l->Dispatch(UINT(first_batch), 1, 1);

        uav_barrier(l);
        if (coarse_count <= 2048u) {
            impl_->set_state(l, impl_->counters.Get(), impl_->counters_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
            l->CopyBufferRegion(fs.counters_rb.Get(), 0, impl_->counters.Get(), 0, lod_counters_bytes);
            impl_->set_state(l, impl_->counters.Get(), impl_->counters_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, fs.query_base + 1);

        const auto ms = impl_->end_slot(fs, 1, coarse_count <= 2048u, budget,
                                         coarse_count <= 2048u ? &coarse_ready_tp : nullptr);
        total_coarse_ms += ms[0];
    }

    // Subsequent coarse batches if coarse_count > 2048
    for (uint32_t offset = 2048u; offset < coarse_count; offset += 2048u) {
        const uint32_t batch = std::min(2048u, coarse_count - offset);
        const bool is_last = (offset + batch >= coarse_count);
        auto& fs = impl_->begin_slot(size_t(batch) * sizeof(LodBakeJobGPU) + 256u);
        auto* l = fs.list.Get();
        size_t off = 0;
        ID3D12DescriptorHeap* heaps[] = {impl_->heap.Get()};
        l->SetDescriptorHeaps(1, heaps);

        l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, fs.query_base + 0);

        impl_->set_state(l, impl_->bake_jobs.Get(), impl_->jobs_state, D3D12_RESOURCE_STATE_COPY_DEST);
        impl_->set_state(l, impl_->counters.Get(), impl_->counters_state, D3D12_RESOURCE_STATE_COPY_DEST);
        const size_t joff = impl_->stage_write(fs, off, coarse_jobs.data() + offset, size_t(batch) * sizeof(LodBakeJobGPU));
        l->CopyBufferRegion(impl_->bake_jobs.Get(), 0, fs.upload_buf.Get(), joff, size_t(batch) * sizeof(LodBakeJobGPU));
        l->CopyBufferRegion(impl_->counters.Get(), lod_ctr_arena_head, impl_->init_zero.Get(), 0, 4);

        impl_->set_state(l, impl_->bake_jobs.Get(), impl_->jobs_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        impl_->set_state(l, impl_->token_arena.Get(), impl_->arena_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        impl_->set_state(l, impl_->counters.Get(), impl_->counters_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        l->SetPipelineState(impl_->active_select_pso());
        l->SetComputeRootSignature(impl_->select_root.Get());
        l->SetComputeRootDescriptorTable(0, impl_->gpu_slot(kSelectSrvBase));
        l->SetComputeRootDescriptorTable(1, impl_->gpu_slot(kSelectUavBase));
        l->SetComputeRoot32BitConstants(2, sizeof(LodBakeConstants) / 4, &bake_consts, 0);
        l->Dispatch(batch, 1, 1);

        impl_->set_state(l, impl_->bake_jobs.Get(), impl_->jobs_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        impl_->set_state(l, impl_->token_arena.Get(), impl_->arena_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        impl_->set_state(l, impl_->atlas_tex.Get(), impl_->atlas_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        impl_->set_state(l, impl_->brick_meta.Get(), impl_->meta_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        impl_->set_state(l, impl_->brick_lru.Get(), impl_->lru_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        impl_->set_state(l, impl_->brick_bake_frame.Get(), impl_->bake_frame_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        impl_->set_state(l, impl_->brick_eval_band.Get(), impl_->eval_band_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        impl_->set_state(l, impl_->free_slot_stack.Get(), impl_->free_slot_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        uav_barrier(l, impl_->counters.Get());

        l->SetPipelineState(impl_->active_bake_pso());
        l->SetComputeRootSignature(impl_->bake_root.Get());
        l->SetComputeRootDescriptorTable(0, impl_->gpu_slot(kBakeSrvBase));
        l->SetComputeRootDescriptorTable(1, impl_->gpu_slot(kBakeUavBase));
        l->SetComputeRoot32BitConstants(2, sizeof(LodBakeConstants) / 4, &bake_consts, 0);
        l->Dispatch(batch, 1, 1);

        uav_barrier(l);
        if (is_last) {
            impl_->set_state(l, impl_->counters.Get(), impl_->counters_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
            l->CopyBufferRegion(fs.counters_rb.Get(), 0, impl_->counters.Get(), 0, lod_counters_bytes);
            impl_->set_state(l, impl_->counters.Get(), impl_->counters_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, fs.query_base + 1);

        const auto ms = impl_->end_slot(fs, 1, is_last, budget, is_last ? &coarse_ready_tp : nullptr);
        total_coarse_ms += ms[0];
    }

    const uint32_t last_slot = (impl_->slot_cursor + uint32_t(impl_->frame_slots.size()) - 1u) %
                               uint32_t(impl_->frame_slots.size());
    const auto rb = impl_->decode_counters(impl_->frame_slots[last_slot].counters_rb.Get());
    impl_->latest_ring_stats = rb;

    LodSceneStats stats{};
    stats.coarse_bake_gpu_ms = total_coarse_ms;
    stats.coarse_wall_ms = std::chrono::duration<double, std::milli>(coarse_ready_tp - t_set_start).count();
    stats.coarse_bricks = coarse_count;
    stats.k_top = scene.k_top;
    stats.select_overflow = rb.select_overflow;
    return stats;
}

LodStepStats LodFp32Renderer::render_step(const LodCameraParams& cam,
                                          bool diagnostic,
                                          bool copy_to_swapchain,
                                          IDXGISwapChain3* swapchain,
                                          BenchGpuBudget* budget) {
    if (!impl_->has_scene) throw std::logic_error("LodFp32Renderer::set_scene must be called before render_step");

    ++impl_->frame_counter;
    impl_->poll_completed_slots();
    if ((cam.debug_mode & 0xffu) == lod_debug_path_render) {
        impl_->check_and_update_path_state(cam);
    }
    ComPtr<ID3D12Resource> backbuffer;
    if (copy_to_swapchain) {
        if (!swapchain) throw std::invalid_argument("copy_to_swapchain requires IDXGISwapChain3");
        check(swapchain->GetBuffer(swapchain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&backbuffer)), "GetBackBuffer(LOD)");
    }

    const auto slot_rb = impl_->counters_ring[impl_->ring_cursor].Get();
    impl_->ring_cursor = (impl_->ring_cursor + 1u) % 3u;

    const auto ms = impl_->submit_timed(5, [&](ID3D12GraphicsCommandList* l) {
        impl_->record_render_commands(l, 0u, slot_rb, cam, diagnostic, copy_to_swapchain, backbuffer.Get());
    }, budget);

    if (copy_to_swapchain) {
        check(swapchain->Present(0, 0), "Present(LOD)");
    }

    LodStepStats st = impl_->decode_counters(slot_rb);
    st.evict_gpu_ms = ms[0];
    st.render_gpu_ms = ms[1];
    st.stream_gpu_ms = ms[2];
    st.error_gpu_ms = cam.run_error_pass ? ms[3] : 0.0;
    st.present_gpu_ms = copy_to_swapchain ? ms[4] : 0.0;
    st.path_spp = impl_->path_spp;
    st.oidn_applied = impl_->oidn_valid && (impl_->render_env_cur.use_oidn != 0u);
    impl_->latest_ring_stats = st;
    return st;
}

LodStepStats LodFp32Renderer::render_step_async(const LodCameraParams& cam,
                                                bool diagnostic,
                                                bool copy_to_swapchain,
                                                IDXGISwapChain3* swapchain,
                                                BenchGpuBudget* budget) {
    if (!impl_->has_scene) throw std::logic_error("LodFp32Renderer::set_scene must be called before render_step_async");

    ++impl_->frame_counter;
    impl_->poll_completed_slots();
    if ((cam.debug_mode & 0xffu) == lod_debug_path_render) {
        impl_->check_and_update_path_state(cam);
    }
    ComPtr<ID3D12Resource> backbuffer;
    if (copy_to_swapchain) {
        if (!swapchain) throw std::invalid_argument("copy_to_swapchain requires IDXGISwapChain3");
        check(swapchain->GetBuffer(swapchain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&backbuffer)), "GetBackBuffer(LOD async)");
    }

    auto& fs = impl_->begin_slot(0);
    impl_->record_render_commands(fs.list.Get(), fs.query_base, fs.counters_rb.Get(),
                                  cam, diagnostic, copy_to_swapchain, backbuffer.Get());
    impl_->end_slot(fs, 5, false, budget, nullptr, true);

    if (copy_to_swapchain) {
        check(swapchain->Present(0, 0), "PresentAsync(LOD)");
    }
    auto st = impl_->latest_ring_stats;
    st.path_spp = impl_->path_spp;
    st.oidn_applied = impl_->oidn_valid && (impl_->render_env_cur.use_oidn != 0u);
    return st;
}

void LodFp32Renderer::present_async(IDXGISwapChain3* swapchain) {
    if (!swapchain) throw std::invalid_argument("LodFp32Renderer::present_async requires IDXGISwapChain3");
    ComPtr<ID3D12Resource> backbuffer;
    check(swapchain->GetBuffer(swapchain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&backbuffer)), "GetBackBuffer(LOD present_async)");

    auto& fs = impl_->begin_slot(0);
    auto* l = fs.list.Get();
    l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, fs.query_base + 0);
    impl_->set_state(l, impl_->frame_tex.Get(), impl_->frame_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
    transition(l, backbuffer.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
    l->CopyResource(backbuffer.Get(), impl_->frame_tex.Get());
    transition(l, backbuffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
    l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, fs.query_base + 1);
    impl_->end_slot(fs, 1, false, nullptr, nullptr, false);
    check(swapchain->Present(0, 0), "PresentAsync(LOD separate)");
}

void LodFp32Renderer::wait_idle() {
    impl_->flush_queue();
    for (auto& s : impl_->frame_slots) {
        impl_->consume_completed_slot(s);
    }
}

ID3D12Resource* LodFp32Renderer::output_texture() const noexcept {
    return impl_->frame_tex.Get();
}

ID3D12Resource* LodFp32Renderer::diag_buffer() const noexcept {
    return impl_->diag_buf.Get();
}

uint64_t LodFp32Renderer::output_generation() const noexcept {
    return impl_->output_generation;
}

void LodFp32Renderer::transition_output_for_ui_read(ID3D12GraphicsCommandList* cmd_list) {
    if (!cmd_list || !impl_->frame_tex) return;
    impl_->set_state(cmd_list, impl_->frame_tex.Get(), impl_->frame_state,
                     D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
}

void LodFp32Renderer::transition_diag_for_ui_read(ID3D12GraphicsCommandList* cmd_list) {
    if (!cmd_list || !impl_->diag_buf) return;
    impl_->set_state(cmd_list, impl_->diag_buf.Get(), impl_->diag_state,
                     D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
}

const LodCameraParams& LodFp32Renderer::last_rendered_camera() const noexcept {
    return impl_->last_render_cam;
}

uint32_t LodFp32Renderer::last_rendered_width() const noexcept {
    return impl_->last_render_w;
}

uint32_t LodFp32Renderer::last_rendered_height() const noexcept {
    return impl_->last_render_h;
}

uint32_t LodFp32Renderer::converge(const LodCameraParams& cam, uint32_t max_steps,
                                   LodStepStats* out_last_stats, BenchGpuBudget* budget) {
    uint32_t steps = 0;
    LodStepStats st{};
    for (; steps < max_steps; ++steps) {
        st = render_step(cam, false, false, nullptr, budget);
        if (st.has_pending == 0u && st.accepted_bakes == 0u) {
            ++steps;
            break;
        }
    }
    if (steps > 0u) {
        const double prev_inv = impl_->latest_ring_stats.last_invalidate_gpu_ms;
        const double prev_bake = impl_->latest_ring_stats.last_bake_gpu_ms;
        const uint32_t prev_ovf = impl_->latest_ring_stats.select_overflow;
        impl_->latest_ring_stats = st;
        if (impl_->latest_ring_stats.last_invalidate_gpu_ms <= 0.0 && prev_inv > 0.0) {
            impl_->latest_ring_stats.last_invalidate_gpu_ms = prev_inv;
        }
        if (impl_->latest_ring_stats.last_bake_gpu_ms <= 0.0 && prev_bake > 0.0) {
            impl_->latest_ring_stats.last_bake_gpu_ms = prev_bake;
        }
        if (prev_ovf != 0u) {
            impl_->latest_ring_stats.select_overflow |= prev_ovf;
        }
    }
    if (out_last_stats) *out_last_stats = st;
    return steps;
}

LodStepStats LodFp32Renderer::run_error_sweep_16(const LodCameraParams& cam, BenchGpuBudget* budget) {
    if (!impl_->has_scene) throw std::logic_error("LodFp32Renderer::set_scene required before run_error_sweep_16");
    impl_->submit_timed(0, [&](ID3D12GraphicsCommandList* l) {
        impl_->set_state(l, impl_->counters.Get(), impl_->counters_state, D3D12_RESOURCE_STATE_COPY_DEST);
        l->CopyBufferRegion(impl_->counters.Get(), lod_ctr_error_checked, impl_->init_zero.Get(), 0, 8);
        impl_->set_state(l, impl_->counters.Get(), impl_->counters_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }, nullptr);

    const UINT gx = ((impl_->frame_width + 3u) / 4u + 7u) / 8u;
    const UINT gy = ((impl_->frame_height + 3u) / 4u + 7u) / 8u;
    LodCameraParams c = cam;
    c.error_full_frame = false;
    LodRenderConstants rconst = impl_->make_render_constants(c);

    double total_err_ms = 0.0;
    for (uint32_t phase = 0; phase < 16u; ++phase) {
        rconst.frameIndex = phase;
        const auto ms = impl_->submit_timed(1, [&](ID3D12GraphicsCommandList* l) {
            ID3D12DescriptorHeap* heaps[] = {impl_->heap.Get()};
            l->SetDescriptorHeaps(1, heaps);
            impl_->set_state(l, impl_->diag_buf.Get(), impl_->diag_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            impl_->set_state(l, impl_->frame_tex.Get(), impl_->frame_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            impl_->set_state(l, impl_->counters.Get(), impl_->counters_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

            struct {
                LodRenderConstants frame;
                uint32_t editCount;
                uint32_t instCount;
                uint32_t bvhBoundsOffset;
                float evalBand;
            } err_consts{
                rconst,
                static_cast<uint32_t>(impl_->current_scene.edits.size()),
                static_cast<uint32_t>(impl_->current_scene.instructions.size()),
                0u,
                impl_->current_scene.global_eval_band
            };
            l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
            l->SetPipelineState(impl_->active_error_pso());
            l->SetComputeRootSignature(impl_->error_root.Get());
            l->SetComputeRootDescriptorTable(0, impl_->gpu_slot(kErrorSrvBase));
            l->SetComputeRootDescriptorTable(1, impl_->gpu_slot(kErrorUavBase));
            l->SetComputeRoot32BitConstants(2, 36, &err_consts, 0);
            if (cam.error_full_frame) {
                l->Dispatch(gx, gy, 1);
            } else {
                const UINT ex = ((impl_->frame_width + 3u) / 4u + 7u) / 8u;
                const UINT ey = ((impl_->frame_height + 3u) / 4u + 7u) / 8u;
                l->Dispatch(ex, ey, 1);
            }
            uav_barrier(l);
            l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);
        }, budget);
        total_err_ms += ms[0];
    }

    auto st = read_latest_counters_blocking();
    st.error_gpu_ms = total_err_ms;
    impl_->latest_ring_stats.error_checked = st.error_checked;
    impl_->latest_ring_stats.error_within_half = st.error_within_half;
    impl_->latest_ring_stats.error_gpu_ms = st.error_gpu_ms;
    impl_->latest_ring_stats.free_slots = st.free_slots;
    impl_->latest_ring_stats.free_meta = st.free_meta;
    impl_->latest_ring_stats.tombstones = st.tombstones;
    impl_->latest_ring_stats.has_pending = st.has_pending;
    if (st.select_overflow != 0u) {
        impl_->latest_ring_stats.select_overflow = st.select_overflow;
    }
    return st;
}

LodStepStats LodFp32Renderer::read_latest_counters_blocking() {
    impl_->submit_timed(0, [&](ID3D12GraphicsCommandList* l) {
        impl_->set_state(l, impl_->counters.Get(), impl_->counters_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        l->CopyBufferRegion(impl_->counters_blocking_rb.Get(), 0, impl_->counters.Get(), 0, lod_counters_bytes);
        impl_->set_state(l, impl_->counters.Get(), impl_->counters_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }, nullptr);
    return impl_->decode_counters(impl_->counters_blocking_rb.Get());
}

LodStepStats LodFp32Renderer::latest_stats(bool poll_gpu, uint32_t* out_in_flight_renders) {
    uint32_t in_flight = 0u;
    if (poll_gpu) {
        in_flight = impl_->poll_completed_slots();
    } else if (impl_->fence) {
        const UINT64 completed = impl_->fence->GetCompletedValue();
        for (const auto& fs : impl_->frame_slots) {
            if (fs.has_render_counters && fs.fence_val > completed) {
                ++in_flight;
            }
        }
    }
    if (out_in_flight_renders) *out_in_flight_renders = in_flight;
    auto st = impl_->latest_ring_stats;
    st.path_spp = impl_->path_spp;
    st.oidn_applied = impl_->oidn_valid && (impl_->render_env_cur.use_oidn != 0u);
    return st;
}

bool LodFp32Renderer::consume_pending_full_rebuild() noexcept {
    const bool v = impl_->pending_full_rebuild;
    impl_->pending_full_rebuild = false;
    return v;
}

void LodFp32Renderer::readback_frame(std::vector<uint8_t>* out_rgba, std::vector<LodDiagPixel>* out_diag) {
    if (!out_rgba && !out_diag) return;
    if (out_rgba && !impl_->frame_readback) {
        const auto desc = impl_->frame_tex->GetDesc();
        UINT64 bytes = 0;
        impl_->device->GetCopyableFootprints(&desc, 0, 1, 0, &impl_->frame_fp, nullptr, nullptr, &bytes);
        impl_->frame_rb_cap = size_t(bytes);
        impl_->frame_readback = buffer(impl_->device.Get(), bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    }
    if (out_diag && !impl_->diag_readback) {
        impl_->diag_readback = buffer(impl_->device.Get(), size_t(impl_->frame_width) * impl_->frame_height * 16u,
                                      D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    }

    impl_->submit_timed(0, [&](ID3D12GraphicsCommandList* l) {
        if (out_rgba) {
            impl_->set_state(l, impl_->frame_tex.Get(), impl_->frame_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
            D3D12_TEXTURE_COPY_LOCATION dl{impl_->frame_readback.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, impl_->frame_fp};
            D3D12_TEXTURE_COPY_LOCATION sl{impl_->frame_tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
            l->CopyTextureRegion(&dl, 0, 0, 0, &sl, nullptr);
        }
        if (out_diag) {
            impl_->set_state(l, impl_->diag_buf.Get(), impl_->diag_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
            l->CopyBufferRegion(impl_->diag_readback.Get(), 0, impl_->diag_buf.Get(), 0,
                                size_t(impl_->frame_width) * impl_->frame_height * 16u);
            impl_->set_state(l, impl_->diag_buf.Get(), impl_->diag_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
    }, nullptr);

    if (out_rgba) {
        out_rgba->resize(size_t(impl_->frame_width) * impl_->frame_height * 4u);
        void* mapped = nullptr;
        const D3D12_RANGE r{0, impl_->frame_rb_cap};
        check(impl_->frame_readback->Map(0, &r, &mapped), "Map(LOD frame rb)");
        const auto* src = static_cast<const uint8_t*>(mapped) + impl_->frame_fp.Offset;
        for (uint32_t y = 0; y < impl_->frame_height; ++y) {
            std::memcpy(out_rgba->data() + size_t(y) * impl_->frame_width * 4u,
                        src + size_t(y) * impl_->frame_fp.Footprint.RowPitch,
                        size_t(impl_->frame_width) * 4u);
        }
        const D3D12_RANGE empty{0, 0};
        impl_->frame_readback->Unmap(0, &empty);
    }

    if (out_diag) {
        const size_t n = size_t(impl_->frame_width) * impl_->frame_height;
        out_diag->resize(n);
        void* mapped = nullptr;
        const D3D12_RANGE r{0, n * 16u};
        check(impl_->diag_readback->Map(0, &r, &mapped), "Map(LOD diag rb)");
        std::memcpy(out_diag->data(), mapped, n * sizeof(LodDiagPixel));
        const D3D12_RANGE empty{0, 0};
        impl_->diag_readback->Unmap(0, &empty);
    }
}

void LodFp32Renderer::resize(uint32_t width, uint32_t height) {
    if (width == 0u || height == 0u) {
        throw std::invalid_argument("LodFp32Renderer::resize requires non-zero dimensions");
    }
    if (width == impl_->frame_width && height == impl_->frame_height) return;
    impl_->flush_queue();
    impl_->frame_width = width;
    impl_->frame_height = height;

    D3D12_RESOURCE_DESC fd{};
    fd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    fd.Width = width;
    fd.Height = height;
    fd.DepthOrArraySize = 1;
    fd.MipLevels = 1;
    fd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    fd.SampleDesc.Count = 1;
    fd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    impl_->frame_tex = resource(impl_->device.Get(), fd, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    impl_->frame_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    ++impl_->output_generation;

    impl_->diag_buf = buffer(impl_->device.Get(), size_t(width) * height * 16u, D3D12_HEAP_TYPE_DEFAULT,
                             D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    impl_->diag_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;

    impl_->frame_readback.Reset();
    impl_->diag_readback.Reset();

    D3D12_UNORDERED_ACCESS_VIEW_DESC frame_uav{};
    frame_uav.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    frame_uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    const auto diag_srv = make_raw_srv_desc(width * height * 4u);
    const auto diag_uav = make_raw_uav_desc(width * height * 4u);

    impl_->device->CreateUnorderedAccessView(impl_->frame_tex.Get(), nullptr, &frame_uav, impl_->cpu_slot(kRenderUavBase + 0));
    impl_->device->CreateUnorderedAccessView(impl_->diag_buf.Get(), nullptr, &diag_uav, impl_->cpu_slot(kRenderUavBase + 5));
    impl_->device->CreateShaderResourceView(impl_->diag_buf.Get(), &diag_srv, impl_->cpu_slot(kErrorSrvBase + 0));
    impl_->device->CreateUnorderedAccessView(impl_->frame_tex.Get(), nullptr, &frame_uav, impl_->cpu_slot(kErrorUavBase + 0));
    impl_->device->CreateShaderResourceView(impl_->diag_buf.Get(), &diag_srv, impl_->cpu_slot(kShadeSrvBase + 0));
    impl_->device->CreateUnorderedAccessView(impl_->frame_tex.Get(), nullptr, &frame_uav, impl_->cpu_slot(kShadeUavBase + 0));
    impl_->device->CreateShaderResourceView(impl_->diag_buf.Get(), &diag_srv, impl_->cpu_slot(kSsaoSrvBase + 0));
    impl_->device->CreateUnorderedAccessView(impl_->frame_tex.Get(), nullptr, &frame_uav, impl_->cpu_slot(kSsaoUavBase + 0));
    impl_->device->CreateUnorderedAccessView(impl_->diag_buf.Get(), nullptr, &diag_uav,
                                             impl_->clear_cpu_heap->GetCPUDescriptorHandleForHeapStart());
    impl_->diag_needs_clear = true;
    if (impl_->path_tex_w != 0u) {
        impl_->ensure_path_textures(width, height);
    } else {
        impl_->write_path_diag_and_frame();
    }
}

void LodFp32Renderer::present(IDXGISwapChain3* swapchain, double* out_present_ms, BenchGpuBudget* budget) {
    if (!swapchain) throw std::invalid_argument("LodFp32Renderer::present requires IDXGISwapChain3");
    ComPtr<ID3D12Resource> backbuffer;
    check(swapchain->GetBuffer(swapchain->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&backbuffer)), "GetBackBuffer(LOD)");

    const auto ms = impl_->submit_timed(1, [&](ID3D12GraphicsCommandList* l) {
        l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
        impl_->set_state(l, impl_->frame_tex.Get(), impl_->frame_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        transition(l, backbuffer.Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
        l->CopyResource(backbuffer.Get(), impl_->frame_tex.Get());
        transition(l, backbuffer.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
        l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);
    }, budget);
    check(swapchain->Present(0, 0), "Present(LOD)");
    if (out_present_ms) *out_present_ms = ms[0];
}

void LodFp32Renderer::test_only_read_hash_and_meta(std::vector<uint32_t>* out_hash,
                                                   std::vector<BrickMetaGPU>* out_meta,
                                                   std::vector<LodBakeJobGPU>* out_jobs,
                                                   std::vector<uint32_t>* out_arena) {
    const size_t hb = size_t(impl_->hash_table_cap) * 4;
    const size_t mb = size_t(impl_->opt.meta_pool_cap) * sizeof(BrickMetaGPU);
    auto hrb = out_hash ? buffer(impl_->device.Get(), hb, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST) : nullptr;
    auto mrb = out_meta ? buffer(impl_->device.Get(), mb, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST) : nullptr;
    auto jrb = out_jobs ? buffer(impl_->device.Get(), size_t(lod_max_bake_per_frame) * sizeof(LodBakeJobGPU), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST) : nullptr;
    auto arb = out_arena ? buffer(impl_->device.Get(), 65536 * 4, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST) : nullptr;

    impl_->submit_timed(0, [&](ID3D12GraphicsCommandList* l) {
        if (hrb) {
            impl_->set_state(l, impl_->hash_table.Get(), impl_->hash_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
            l->CopyBufferRegion(hrb.Get(), 0, impl_->hash_table.Get(), 0, hb);
        }
        if (mrb) {
            impl_->set_state(l, impl_->brick_meta.Get(), impl_->meta_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
            l->CopyBufferRegion(mrb.Get(), 0, impl_->brick_meta.Get(), 0, mb);
        }
        if (jrb) {
            impl_->set_state(l, impl_->bake_jobs.Get(), impl_->jobs_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
            l->CopyBufferRegion(jrb.Get(), 0, impl_->bake_jobs.Get(), 0, size_t(lod_max_bake_per_frame) * sizeof(LodBakeJobGPU));
        }
        if (arb) {
            impl_->set_state(l, impl_->token_arena.Get(), impl_->arena_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
            l->CopyBufferRegion(arb.Get(), 0, impl_->token_arena.Get(), 0, 65536 * 4);
        }
    }, nullptr);

    auto map_copy = [](ID3D12Resource* r, void* dst, size_t bytes) {
        void* m = nullptr;
        const D3D12_RANGE range{0, bytes};
        check(r->Map(0, &range, &m), "Map(test rb)");
        std::memcpy(dst, m, bytes);
        const D3D12_RANGE empty{0, 0};
        r->Unmap(0, &empty);
    };
    if (out_hash) { out_hash->resize(impl_->hash_table_cap); map_copy(hrb.Get(), out_hash->data(), hb); }
    if (out_meta) { out_meta->resize(impl_->opt.meta_pool_cap); map_copy(mrb.Get(), out_meta->data(), mb); }
    if (out_jobs) { out_jobs->resize(lod_max_bake_per_frame); map_copy(jrb.Get(), out_jobs->data(), size_t(lod_max_bake_per_frame) * sizeof(LodBakeJobGPU)); }
    if (out_arena) { out_arena->resize(65536); map_copy(arb.Get(), out_arena->data(), 65536 * 4); }
}

void LodFp32Renderer::test_only_evict_subset_level_lt(uint32_t max_level_keep_checkerboard) {
    // Drops 50% checkerboard fine bricks cleanly for seam-fallback verification without modifying GPU pipeline.
    std::vector<uint32_t> h;
    std::vector<BrickMetaGPU> m;
    test_only_read_hash_and_meta(&h, &m);
    for (uint32_t i = 0; i < impl_->opt.meta_pool_cap; ++i) {
        const uint32_t s = m[i].slot_state_sign;
        if (((s >> 24) & 7u) != lod_state_valid || ((s >> 27) & 1u) != 0u) continue;
        const uint32_t lev = (m[i].key_hi >> 16) & 0xfu;
        if (lev < max_level_keep_checkerboard) {
            const int32_t bx = int32_t(m[i].key_lo & 0xffffu) - int32_t(lod_coord_bias);
            const int32_t by = int32_t(m[i].key_lo >> 16) - int32_t(lod_coord_bias);
            const int32_t bz = int32_t(m[i].key_hi & 0xffffu) - int32_t(lod_coord_bias);
            if (((bx ^ by ^ bz) & 1) != 0) {
                // Mark meta FREE so lookup treats it as missing and triggers parent fallback
                m[i].slot_state_sign = (lod_no_slot) | (lod_state_free << 24);
            }
        }
    }
    auto m_up = buffer(impl_->device.Get(), m.size() * sizeof(BrickMetaGPU), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    upload(m_up.Get(), m.data(), m.size() * sizeof(BrickMetaGPU));
    impl_->submit_timed(0, [&](ID3D12GraphicsCommandList* l) {
        impl_->set_state(l, impl_->brick_meta.Get(), impl_->meta_state, D3D12_RESOURCE_STATE_COPY_DEST);
        l->CopyBufferRegion(impl_->brick_meta.Get(), 0, m_up.Get(), 0, m.size() * sizeof(BrickMetaGPU));
        impl_->set_state(l, impl_->brick_meta.Get(), impl_->meta_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }, nullptr);
}

void LodFp32Renderer::test_only_force_hash_lookup_batch(std::span<const BrickMetaGPU> seeded_entries) {
    // Seeds a small batch directly into gReqQueue and triggers prep + select + bake through the production path.
    if (seeded_entries.empty()) return;
    const uint32_t cnt = static_cast<uint32_t>(std::min<size_t>(seeded_entries.size(), lod_max_raw_requests));
    std::vector<LodRequestGPU> reqs(cnt);
    for (uint32_t i = 0; i < cnt; ++i) {
        reqs[i].key_lo = seeded_entries[i].key_lo;
        reqs[i].key_hi = seeded_entries[i].key_hi;
        reqs[i].priority = cnt - i;
        reqs[i].parent_meta = 0;
    }
    auto r_up = buffer(impl_->device.Get(), std::max<size_t>(256, reqs.size() * sizeof(LodRequestGPU)),
                       D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    upload(r_up.Get(), reqs.data(), reqs.size() * sizeof(LodRequestGPU));
    auto c_up = buffer(impl_->device.Get(), 256, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    upload(c_up.Get(), &cnt, 4);

    const LodBakeConstants bconst = make_bake_constants(impl_->current_scene, impl_->opt, impl_->frame_counter);
    impl_->submit_timed(0, [&](ID3D12GraphicsCommandList* l) {
        ID3D12DescriptorHeap* heaps[] = {impl_->heap.Get()};
        l->SetDescriptorHeaps(1, heaps);
        impl_->set_state(l, impl_->req_queue.Get(), impl_->req_queue_state, D3D12_RESOURCE_STATE_COPY_DEST);
        impl_->set_state(l, impl_->counters.Get(), impl_->counters_state, D3D12_RESOURCE_STATE_COPY_DEST);
        impl_->set_state(l, impl_->indirect_args.Get(), impl_->indirect_state, D3D12_RESOURCE_STATE_COPY_DEST);
        l->CopyBufferRegion(impl_->req_queue.Get(), 0, r_up.Get(), 0, reqs.size() * sizeof(LodRequestGPU));
        l->CopyBufferRegion(impl_->counters.Get(), lod_ctr_req_count, c_up.Get(), 0, 4);
        l->CopyBufferRegion(impl_->counters.Get(), lod_ctr_accepted_count, impl_->init_zero.Get(), 0, 4);
        l->CopyBufferRegion(impl_->counters.Get(), lod_ctr_has_pending, impl_->init_zero.Get(), 0, 8);
        l->CopyBufferRegion(impl_->counters.Get(), lod_ctr_bank_unique_base, impl_->init_zero.Get(), 0, 16);
        l->CopyBufferRegion(impl_->indirect_args.Get(), 0, impl_->init_indirect.Get(), 0, 16);

        impl_->set_state(l, impl_->req_queue.Get(), impl_->req_queue_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        impl_->set_state(l, impl_->hash_table.Get(), impl_->hash_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        impl_->set_state(l, impl_->brick_meta.Get(), impl_->meta_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        impl_->set_state(l, impl_->free_slot_stack.Get(), impl_->free_slot_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        impl_->set_state(l, impl_->free_meta_stack.Get(), impl_->free_meta_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        impl_->set_state(l, impl_->bake_jobs.Get(), impl_->jobs_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        impl_->set_state(l, impl_->counters.Get(), impl_->counters_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        impl_->set_state(l, impl_->indirect_args.Get(), impl_->indirect_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        l->SetPipelineState(impl_->prep_pso.Get());
        l->SetComputeRootSignature(impl_->prep_root.Get());
        l->SetComputeRootDescriptorTable(0, impl_->gpu_slot(kPrepSrvBase));
        l->SetComputeRootDescriptorTable(1, impl_->gpu_slot(kPrepUavBase));
        l->SetComputeRoot32BitConstants(2, sizeof(LodBakeConstants) / 4, &bconst, 0);
        l->Dispatch(lod_req_bank_count, 1, 1);

        uav_barrier(l, impl_->bake_jobs.Get());
        uav_barrier(l, impl_->counters.Get());

        l->SetPipelineState(impl_->commit_pso.Get());
        l->SetComputeRootSignature(impl_->prep_root.Get());
        l->SetComputeRootDescriptorTable(0, impl_->gpu_slot(kPrepSrvBase));
        l->SetComputeRootDescriptorTable(1, impl_->gpu_slot(kPrepUavBase));
        l->SetComputeRoot32BitConstants(2, sizeof(LodBakeConstants) / 4, &bconst, 0);
        l->Dispatch(1, 1, 1);

        impl_->set_state(l, impl_->indirect_args.Get(), impl_->indirect_state, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
        impl_->set_state(l, impl_->token_arena.Get(), impl_->arena_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        uav_barrier(l, impl_->bake_jobs.Get());
        uav_barrier(l, impl_->counters.Get());

        l->SetPipelineState(impl_->active_select_pso());
        l->SetComputeRootSignature(impl_->select_root.Get());
        l->SetComputeRootDescriptorTable(0, impl_->gpu_slot(kSelectSrvBase));
        l->SetComputeRootDescriptorTable(1, impl_->gpu_slot(kSelectUavBase));
        l->SetComputeRoot32BitConstants(2, sizeof(LodBakeConstants) / 4, &bconst, 0);
        l->ExecuteIndirect(impl_->dispatch_sig.Get(), 1, impl_->indirect_args.Get(), 0, nullptr, 0);

        impl_->set_state(l, impl_->bake_jobs.Get(), impl_->jobs_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        impl_->set_state(l, impl_->token_arena.Get(), impl_->arena_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        impl_->set_state(l, impl_->atlas_tex.Get(), impl_->atlas_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        impl_->set_state(l, impl_->brick_bake_frame.Get(), impl_->bake_frame_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        impl_->set_state(l, impl_->brick_eval_band.Get(), impl_->eval_band_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        uav_barrier(l, impl_->counters.Get());
        uav_barrier(l, impl_->brick_meta.Get());

        l->SetPipelineState(impl_->active_bake_pso());
        l->SetComputeRootSignature(impl_->bake_root.Get());
        l->SetComputeRootDescriptorTable(0, impl_->gpu_slot(kBakeSrvBase));
        l->SetComputeRootDescriptorTable(1, impl_->gpu_slot(kBakeUavBase));
        l->SetComputeRoot32BitConstants(2, sizeof(LodBakeConstants) / 4, &bconst, 0);
        l->ExecuteIndirect(impl_->dispatch_sig.Get(), 1, impl_->indirect_args.Get(), 0, nullptr, 0);
        uav_barrier(l);
    }, nullptr);
}

namespace {

bool coarse_grid_contains_box(const LodSceneData& sc, const sdf::Bounds3& b) noexcept {
    const float D_top = 7.0f * lod_base_spacing_mm * static_cast<float>(1u << sc.k_top);
    for (int a = 0; a < 3; ++a) {
        const float lo = static_cast<float>(sc.coarse_first[a]) * D_top;
        const float hi = static_cast<float>(sc.coarse_first[a] + int32_t(sc.coarse_grid[a])) * D_top;
        if (b.lower[a] < lo || b.upper[a] > hi) return false;
    }
    return true;
}

uint32_t estimate_dirty_coarse_bricks(const LodSceneData& sc, const sdf::DirtyRegion& dirty) {
    const uint32_t gx = sc.coarse_grid[0];
    const uint32_t gy = sc.coarse_grid[1];
    const uint32_t gz = sc.coarse_grid[2];
    const uint32_t total = gx * gy * gz;
    if (total == 0 || dirty.full_dirty()) return total;

    const float D_top = 7.0f * lod_base_spacing_mm * static_cast<float>(1u << sc.k_top);
    const float pad = (sc.eval_band[sc.k_top] + sc.max_local_k_mm) * 1.0033f + 1e-3f;
    std::vector<uint8_t> seen(total, 0u);
    uint32_t count = 0;
    for (const auto& box : dirty.boxes()) {
        const int x0 = std::max(0, int(std::floor((box.lower[0] - pad) / D_top)) - sc.coarse_first[0]);
        const int y0 = std::max(0, int(std::floor((box.lower[1] - pad) / D_top)) - sc.coarse_first[1]);
        const int z0 = std::max(0, int(std::floor((box.lower[2] - pad) / D_top)) - sc.coarse_first[2]);
        const int x1 = std::min(int(gx) - 1, int(std::floor((box.upper[0] + pad) / D_top)) - sc.coarse_first[0]);
        const int y1 = std::min(int(gy) - 1, int(std::floor((box.upper[1] + pad) / D_top)) - sc.coarse_first[1]);
        const int z1 = std::min(int(gz) - 1, int(std::floor((box.upper[2] + pad) / D_top)) - sc.coarse_first[2]);
        for (int z = z0; z <= z1; ++z) {
            for (int y = y0; y <= y1; ++y) {
                for (int x = x0; x <= x1; ++x) {
                    const uint32_t idx = (uint32_t(z) * gy + uint32_t(y)) * gx + uint32_t(x);
                    if (!seen[idx]) {
                        seen[idx] = 1u;
                        ++count;
                    }
                }
            }
        }
    }
    return count;
}

bool recompute_group_bounds(LodSceneData& sc, uint32_t gid) {
    auto& g = sc.gpu_groups[gid];
    bool has = false;
    sdf::Bounds3 acc{};
    g.flags &= ~2u;
    for (const uint32_t cseq : sc.group_child_seqs[gid]) {
        const auto& ins = sc.instructions[cseq];
        if (ins.kind == sdf::BrickInstructionKind::Begin) {
            const auto& cg = sc.gpu_groups[sc.seq_to_group[cseq]];
            if (cg.flags & 2u) g.flags |= 2u;
            if (cg.loX <= cg.hiX) {
                const sdf::Bounds3 cb{{cg.loX, cg.loY, cg.loZ}, {cg.hiX, cg.hiY, cg.hiZ}};
                if (!has) { acc = cb; has = true; }
                else {
                    for (int a = 0; a < 3; ++a) {
                        acc.lower[a] = std::min(acc.lower[a], cb.lower[a]);
                        acc.upper[a] = std::max(acc.upper[a], cb.upper[a]);
                    }
                }
            }
        } else if (ins.kind == sdf::BrickInstructionKind::Edit) {
            const uint32_t ei = ins.edit_index;
            if (ei < sc.edit_to_seqs.size() && sc.seq_to_bvh_leaf[cseq] != UINT32_MAX) {
                const auto& eb = sc.all_edit_bounds[ei];
                if (!has) { acc = eb; has = true; }
                else {
                    for (int a = 0; a < 3; ++a) {
                        acc.lower[a] = std::min(acc.lower[a], eb.lower[a]);
                        acc.upper[a] = std::max(acc.upper[a], eb.upper[a]);
                    }
                }
            } else {
                g.flags |= 2u;
            }
        }
    }
    if (has) {
        g.flags &= ~8u;
        g.loX = acc.lower[0]; g.loY = acc.lower[1]; g.loZ = acc.lower[2];
        g.hiX = acc.upper[0]; g.hiY = acc.upper[1]; g.hiZ = acc.upper[2];
    } else {
        g.flags |= 8u;
        g.loX = 1.0f; g.hiX = -1.0f;
        g.loY = 1.0f; g.hiY = -1.0f;
        g.loZ = 1.0f; g.hiZ = -1.0f;
    }
    return has;
}

template <class Fn>
void for_each_contiguous_span(std::vector<uint32_t>& indices, Fn&& fn) {
    if (indices.empty()) return;
    std::sort(indices.begin(), indices.end());
    indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
    for (size_t i = 0; i < indices.size();) {
        const size_t first = i++;
        while (i < indices.size() && indices[i] == indices[i - 1] + 1u) ++i;
        fn(indices[first], static_cast<uint32_t>(i - first));
    }
}

} // namespace

LodIncrementalStats LodFp32Renderer::apply_scene_dirty(const LodSceneData& updated_scene,
                                                       const sdf::DirtyRegion& dirty,
                                                       bool wait_for_gpu,
                                                       BenchGpuBudget* budget) {
    const auto t0 = Clock::now();
    LodIncrementalStats stats{};
    impl_->poll_completed_slots();
    if (!impl_->has_scene ||
        impl_->pending_full_rebuild ||
        updated_scene.k_top != impl_->current_scene.k_top ||
        dirty.full_dirty() ||
        dirty.dirty_volume_ratio(impl_->current_scene.domain_bounds) > 0.80f ||
        estimate_dirty_coarse_bricks(updated_scene, dirty) > 1536u) {
        impl_->pending_full_rebuild = false;
        const auto sc = set_scene(updated_scene, budget);
        stats.fell_back_to_full = true;
        stats.bake_gpu_ms = sc.coarse_bake_gpu_ms;
        stats.dirty_jobs = sc.coarse_bricks;
        stats.select_overflow = sc.select_overflow;
        stats.total_wall_ms = elapsed_ms(t0);
        return stats;
    }

    if (updated_scene.coarse_first != impl_->current_scene.coarse_first ||
        updated_scene.coarse_grid != impl_->current_scene.coarse_grid) {
        if (!impl_->expand_coarse_grid_preserve_cache(updated_scene, budget)) {
            const auto sc = set_scene(updated_scene, budget);
            stats.fell_back_to_full = true;
            stats.bake_gpu_ms = sc.coarse_bake_gpu_ms;
            stats.dirty_jobs = sc.coarse_bricks;
            stats.select_overflow = sc.select_overflow;
            stats.total_wall_ms = elapsed_ms(t0);
            return stats;
        }
    }

    if (dirty.empty()) {
        const bool had_tail = (impl_->current_scene.tail_bvh_node_count != 0u) ||
                              (updated_scene.tail_bvh_node_count != 0u) ||
                              (updated_scene.bvh_bytes.size() != impl_->current_scene.bvh_bytes.size()) ||
                              (updated_scene.edits.size() != impl_->current_scene.edits.size());
        impl_->current_scene = updated_scene;
        impl_->recompute_complex_edit_count();
        if (had_tail) {
            impl_->ensure_scene_buffers_for(impl_->current_scene, false);
            const size_t up_bytes =
                impl_->current_scene.edits.size() * sizeof(sdf_engine::Edit) +
                impl_->current_scene.instructions.size() * sizeof(sdf::BrickInstruction) +
                impl_->current_scene.bvh_bytes.size() +
                impl_->current_scene.all_edit_bounds.size() * sizeof(sdf::Bounds3) +
                impl_->current_scene.edit_to_seq.size() * 4u +
                impl_->current_scene.unindexed_seqs.size() * 4u +
                impl_->current_scene.gpu_groups.size() * sizeof(LodGroupGPU) +
                impl_->current_scene.intersect_seqs.size() * 8u +
                impl_->current_scene.seq_to_group.size() * 4u + 1024u;
            auto& fs = impl_->begin_slot(up_bytes);
            size_t off = 0;
            impl_->stage_copy(fs, off, impl_->edits_buf, 0, impl_->current_scene.edits.data(),
                              impl_->current_scene.edits.size() * sizeof(sdf_engine::Edit));
            impl_->stage_copy(fs, off, impl_->instructions_buf, 0, impl_->current_scene.instructions.data(),
                              impl_->current_scene.instructions.size() * sizeof(sdf::BrickInstruction));
            impl_->stage_copy(fs, off, impl_->bvh_buf, 0, impl_->current_scene.bvh_bytes.data(),
                              impl_->current_scene.bvh_bytes.size());
            impl_->stage_copy(fs, off, impl_->all_bounds_buf, 0, impl_->current_scene.all_edit_bounds.data(),
                              impl_->current_scene.all_edit_bounds.size() * sizeof(sdf::Bounds3));
            impl_->stage_copy(fs, off, impl_->edit_to_seq_buf, 0, impl_->current_scene.edit_to_seq.data(),
                              impl_->current_scene.edit_to_seq.size() * 4u);
            impl_->stage_copy(fs, off, impl_->unindexed_buf, 0, impl_->current_scene.unindexed_seqs.data(),
                              impl_->current_scene.unindexed_seqs.size() * 4u);
            impl_->stage_copy(fs, off, impl_->struct_seqs_buf, 0, impl_->current_scene.gpu_groups.data(),
                              impl_->current_scene.gpu_groups.size() * sizeof(LodGroupGPU));
            impl_->stage_copy(fs, off, impl_->intersect_seqs_buf, 0, impl_->current_scene.intersect_seqs.data(),
                              impl_->current_scene.intersect_seqs.size() * 8u);
            impl_->stage_copy(fs, off, impl_->seq_to_group_buf, 0, impl_->current_scene.seq_to_group.data(),
                              impl_->current_scene.seq_to_group.size() * 4u);
            impl_->transition_scene_srvs(fs.list.Get());
            impl_->end_slot(fs, 0, wait_for_gpu, budget);
        }
        stats.total_wall_ms = elapsed_ms(t0);
        return stats;
    }

    impl_->current_scene = updated_scene;
    impl_->recompute_complex_edit_count();
    impl_->ensure_scene_buffers_for(impl_->current_scene, false);

    const size_t need_bytes =
        impl_->current_scene.edits.size() * sizeof(sdf_engine::Edit) +
        impl_->current_scene.instructions.size() * sizeof(sdf::BrickInstruction) +
        impl_->current_scene.bvh_bytes.size() +
        impl_->current_scene.all_edit_bounds.size() * sizeof(sdf::Bounds3) +
        impl_->current_scene.edit_to_seq.size() * 4u +
        impl_->current_scene.unindexed_seqs.size() * 4u +
        impl_->current_scene.gpu_groups.size() * sizeof(LodGroupGPU) +
        impl_->current_scene.intersect_seqs.size() * 8u +
        impl_->current_scene.tail_bvh_bytes.size() +
        impl_->current_scene.tail_edit_to_seq.size() * 4u +
        impl_->current_scene.seq_to_group.size() * 4u + 1024u;

    const auto cpu_done = Clock::now();
    stats = impl_->run_dirty_invalidate_and_bake(
        impl_->current_scene, dirty, need_bytes,
        [&](Impl::FrameSlot& fs, size_t& off) {
            impl_->stage_copy(fs, off, impl_->edits_buf, 0, impl_->current_scene.edits.data(),
                              impl_->current_scene.edits.size() * sizeof(sdf_engine::Edit));
            impl_->stage_copy(fs, off, impl_->instructions_buf, 0, impl_->current_scene.instructions.data(),
                              impl_->current_scene.instructions.size() * sizeof(sdf::BrickInstruction));
            impl_->stage_copy(fs, off, impl_->bvh_buf, 0, impl_->current_scene.bvh_bytes.data(),
                              impl_->current_scene.bvh_bytes.size());
            impl_->stage_copy(fs, off, impl_->all_bounds_buf, 0, impl_->current_scene.all_edit_bounds.data(),
                              impl_->current_scene.all_edit_bounds.size() * sizeof(sdf::Bounds3));
            impl_->stage_copy(fs, off, impl_->edit_to_seq_buf, 0, impl_->current_scene.edit_to_seq.data(),
                              impl_->current_scene.edit_to_seq.size() * 4u);
            impl_->stage_copy(fs, off, impl_->unindexed_buf, 0, impl_->current_scene.unindexed_seqs.data(),
                              impl_->current_scene.unindexed_seqs.size() * 4u);
            impl_->stage_copy(fs, off, impl_->struct_seqs_buf, 0, impl_->current_scene.gpu_groups.data(),
                              impl_->current_scene.gpu_groups.size() * sizeof(LodGroupGPU));
            impl_->stage_copy(fs, off, impl_->intersect_seqs_buf, 0, impl_->current_scene.intersect_seqs.data(),
                              impl_->current_scene.intersect_seqs.size() * 8u);
            impl_->stage_copy(fs, off, impl_->tail_bvh_buf, 0, impl_->current_scene.tail_bvh_bytes.data(),
                              impl_->current_scene.tail_bvh_bytes.size());
            impl_->stage_copy(fs, off, impl_->tail_edit_to_seq_buf, 0, impl_->current_scene.tail_edit_to_seq.data(),
                              impl_->current_scene.tail_edit_to_seq.size() * 4u);
            impl_->stage_copy(fs, off, impl_->seq_to_group_buf, 0, impl_->current_scene.seq_to_group.data(),
                              impl_->current_scene.seq_to_group.size() * 4u);
        },
        wait_for_gpu, budget, t0);
    if ((stats.select_overflow & (16u | 32u)) != 0u) {
        const auto full_st = set_scene(updated_scene, budget);
        stats.fell_back_to_full = true;
        stats.bake_gpu_ms += full_st.coarse_bake_gpu_ms;
        stats.dirty_jobs = full_st.coarse_bricks;
        stats.select_overflow = full_st.select_overflow;
        stats.total_wall_ms = elapsed_ms(t0);
        return stats;
    }
    stats.cpu_ms = std::chrono::duration<double, std::milli>(cpu_done - t0).count();
    return stats;
}

LodIncrementalStats LodFp32Renderer::append_edits_tail(const LodSceneData& updated_scene,
                                                       const LodTailUpdate& tail,
                                                       const sdf::DirtyRegion& dirty,
                                                       bool wait_for_gpu,
                                                       BenchGpuBudget* budget) {
    const auto t0 = Clock::now();
    LodIncrementalStats stats{};
    impl_->poll_completed_slots();
    if (!impl_->has_scene ||
        impl_->pending_full_rebuild ||
        updated_scene.k_top != impl_->current_scene.k_top ||
        dirty.full_dirty() ||
        dirty.dirty_volume_ratio(impl_->current_scene.domain_bounds) > 0.80f ||
        estimate_dirty_coarse_bricks(updated_scene, dirty) > 1536u) {
        return apply_scene_dirty(updated_scene, dirty, wait_for_gpu, budget);
    }

    if (updated_scene.coarse_first != impl_->current_scene.coarse_first ||
        updated_scene.coarse_grid != impl_->current_scene.coarse_grid) {
        if (!impl_->expand_coarse_grid_preserve_cache(updated_scene, budget)) {
            return apply_scene_dirty(updated_scene, dirty, wait_for_gpu, budget);
        }
    }

    const bool reallocated = impl_->ensure_scene_buffers_for(updated_scene, false);
    impl_->current_scene = updated_scene;
    impl_->recompute_complex_edit_count();

    const uint32_t e0 = reallocated ? 0u : std::min<uint32_t>(tail.base_edit_offset, static_cast<uint32_t>(updated_scene.edits.size()));
    const uint32_t i0 = reallocated ? 0u : std::min<uint32_t>(tail.base_inst_offset, static_cast<uint32_t>(updated_scene.instructions.size()));
    const uint32_t g0 = reallocated ? 0u : std::min<uint32_t>(tail.base_group_offset, static_cast<uint32_t>(updated_scene.gpu_groups.size()));

    const size_t e_cnt = updated_scene.edits.size() - e0;
    const size_t i_cnt = updated_scene.instructions.size() - i0;
    const size_t g_cnt = updated_scene.gpu_groups.size() - g0;

    size_t need_bytes =
        e_cnt * (sizeof(sdf_engine::Edit) + sizeof(sdf::Bounds3)) +
        i_cnt * (sizeof(sdf::BrickInstruction) + 4u) +
        g_cnt * sizeof(LodGroupGPU) +
        updated_scene.tail_bvh_bytes.size() +
        updated_scene.tail_edit_to_seq.size() * 4u + 1024u;
    if (reallocated) {
        need_bytes += updated_scene.bvh_bytes.size() +
                      updated_scene.edit_to_seq.size() * 4u +
                      updated_scene.unindexed_seqs.size() * 4u +
                      updated_scene.intersect_seqs.size() * 8u;
    }

    const auto cpu_done = Clock::now();
    stats = impl_->run_dirty_invalidate_and_bake(
        impl_->current_scene, dirty, need_bytes,
        [&](Impl::FrameSlot& fs, size_t& off) {
            if (reallocated) {
                impl_->stage_copy(fs, off, impl_->bvh_buf, 0, impl_->current_scene.bvh_bytes.data(),
                                  impl_->current_scene.bvh_bytes.size());
                impl_->stage_copy(fs, off, impl_->edit_to_seq_buf, 0, impl_->current_scene.edit_to_seq.data(),
                                  impl_->current_scene.edit_to_seq.size() * 4u);
                impl_->stage_copy(fs, off, impl_->unindexed_buf, 0, impl_->current_scene.unindexed_seqs.data(),
                                  impl_->current_scene.unindexed_seqs.size() * 4u);
                impl_->stage_copy(fs, off, impl_->intersect_seqs_buf, 0, impl_->current_scene.intersect_seqs.data(),
                                  impl_->current_scene.intersect_seqs.size() * 8u);
            }
            if (e_cnt > 0) {
                impl_->stage_copy(fs, off, impl_->edits_buf, size_t(e0) * sizeof(sdf_engine::Edit),
                                  impl_->current_scene.edits.data() + e0, e_cnt * sizeof(sdf_engine::Edit));
                impl_->stage_copy(fs, off, impl_->all_bounds_buf, size_t(e0) * sizeof(sdf::Bounds3),
                                  impl_->current_scene.all_edit_bounds.data() + e0, e_cnt * sizeof(sdf::Bounds3));
            }
            if (i_cnt > 0) {
                impl_->stage_copy(fs, off, impl_->instructions_buf, size_t(i0) * sizeof(sdf::BrickInstruction),
                                  impl_->current_scene.instructions.data() + i0, i_cnt * sizeof(sdf::BrickInstruction));
                impl_->stage_copy(fs, off, impl_->seq_to_group_buf, size_t(i0) * 4u,
                                  impl_->current_scene.seq_to_group.data() + i0, i_cnt * 4u);
            }
            if (g_cnt > 0) {
                impl_->stage_copy(fs, off, impl_->struct_seqs_buf, size_t(g0) * sizeof(LodGroupGPU),
                                  impl_->current_scene.gpu_groups.data() + g0, g_cnt * sizeof(LodGroupGPU));
            }
            if (!impl_->current_scene.tail_bvh_bytes.empty()) {
                impl_->stage_copy(fs, off, impl_->tail_bvh_buf, 0,
                                  impl_->current_scene.tail_bvh_bytes.data(), impl_->current_scene.tail_bvh_bytes.size());
            }
            if (!impl_->current_scene.tail_edit_to_seq.empty()) {
                impl_->stage_copy(fs, off, impl_->tail_edit_to_seq_buf, 0,
                                  impl_->current_scene.tail_edit_to_seq.data(), impl_->current_scene.tail_edit_to_seq.size() * 4u);
            }
        },
        wait_for_gpu, budget, t0,
        tail.mark_subcell_hint,
        tail.seed_dirty.empty() ? nullptr : &tail.seed_dirty,
        tail.stroke_min_radius_mm,
        tail.seed_target_level);

    if ((stats.select_overflow & (16u | 32u)) != 0u) {
        const auto full_st = set_scene(updated_scene, budget);
        stats.fell_back_to_full = true;
        stats.bake_gpu_ms += full_st.coarse_bake_gpu_ms;
        stats.dirty_jobs = full_st.coarse_bricks;
        stats.select_overflow = full_st.select_overflow;
        stats.total_wall_ms = elapsed_ms(t0);
        return stats;
    }
    stats.cpu_ms = std::chrono::duration<double, std::milli>(cpu_done - t0).count();
    return stats;
}

LodIncrementalStats LodFp32Renderer::update_edits_incremental(
    std::span<const std::pair<uint32_t, sdf_engine::Edit>> patches,
    bool wait_for_gpu,
    BenchGpuBudget* budget) {
    const auto t0 = Clock::now();
    LodIncrementalStats stats{};
    if (!impl_->has_scene) throw std::logic_error("LodFp32Renderer::set_scene required before update_edits_incremental");
    impl_->poll_completed_slots();
    if (impl_->pending_full_rebuild) {
        impl_->pending_full_rebuild = false;
        auto full_scene = impl_->current_scene;
        for (const auto& [ei, new_edit] : patches) {
            if (ei >= full_scene.edits.size()) throw std::out_of_range("Incremental edit index out of range");
            full_scene.edits[ei] = new_edit;
        }
        const auto rebuilt = build_lod_scene_data(full_scene.edits, full_scene.instructions, full_scene.config);
        const auto full_st = set_scene(rebuilt, budget);
        stats.fell_back_to_full = true;
        stats.bake_gpu_ms = full_st.coarse_bake_gpu_ms;
        stats.dirty_jobs = full_st.coarse_bricks;
        stats.select_overflow = full_st.select_overflow;
        stats.total_wall_ms = elapsed_ms(t0);
        return stats;
    }
    if (patches.empty()) {
        stats.total_wall_ms = elapsed_ms(t0);
        return stats;
    }
    ++impl_->scene_rev;

    auto& sc = impl_->current_scene;
    bool geometry_unchanged = true;
    for (const auto& [ei, new_edit] : patches) {
        if (ei >= sc.edits.size()) throw std::out_of_range("Incremental edit index out of range");
        if (!sdf_engine::edits_geometry_equal(sc.edits[ei], new_edit)) {
            geometry_unchanged = false;
            break;
        }
    }
    if (geometry_unchanged) {
        std::vector<uint32_t> color_edit_indices;
        color_edit_indices.reserve(patches.size());
        for (const auto& [ei, new_edit] : patches) {
            sc.edits[ei] = new_edit;
            color_edit_indices.push_back(ei);
        }
        std::sort(color_edit_indices.begin(), color_edit_indices.end());
        color_edit_indices.erase(std::unique(color_edit_indices.begin(), color_edit_indices.end()),
                                 color_edit_indices.end());
        auto& fs = impl_->begin_slot(color_edit_indices.size() * sizeof(sdf_engine::Edit) + 256u);
        size_t off = 0;
        for (size_t i = 0; i < color_edit_indices.size();) {
            const uint32_t first = color_edit_indices[i];
            uint32_t last = first;
            while (i + 1u < color_edit_indices.size() && color_edit_indices[i + 1u] == last + 1u) {
                ++i;
                last = color_edit_indices[i];
            }
            const uint32_t count = (last - first) + 1u;
            impl_->stage_copy(fs, off, impl_->edits_buf, size_t(first) * sizeof(sdf_engine::Edit),
                              sc.edits.data() + first, size_t(count) * sizeof(sdf_engine::Edit));
            ++i;
        }
        impl_->transition_scene_srvs(fs.list.Get());
        impl_->end_slot(fs, 0u, wait_for_gpu, budget);
        stats.total_wall_ms = elapsed_ms(t0);
        return stats;
    }

    sdf::DirtyRegion dirty;
    bool need_rebuild = false;
    bool blend_changed = false;

    std::vector<uint32_t> dirty_edit_indices;
    std::vector<uint32_t> dirty_bvh_nodes;
    std::vector<uint32_t> dirty_bvh_leaves;
    std::vector<uint32_t> dirty_group_indices;
    dirty_edit_indices.reserve(patches.size());

    // First validate all patches before mutating cached BVH/scene state
    struct ValidatedPatch {
        uint32_t edit_idx;
        sdf_engine::Edit new_edit;
        std::optional<sdf::Bounds3> old_infl;
        std::optional<sdf::Bounds3> new_infl;
    };
    std::vector<ValidatedPatch> vpatches;
    vpatches.reserve(patches.size());

    for (const auto& [ei, new_edit] : patches) {
        if (ei >= sc.edits.size()) throw std::out_of_range("Incremental edit index out of range");
        const auto& old_edit = sc.edits[ei];
        const auto old_infl = sdf::edit_influence_bounds0(old_edit);
        const auto new_infl = sdf::edit_influence_bounds0(new_edit);
        if (old_edit.blend_radius_k != new_edit.blend_radius_k) blend_changed = true;
        if (old_edit.op == sdf_engine::Operation::Intersect ||
            new_edit.op == sdf_engine::Operation::Intersect ||
            !old_infl || !new_infl ||
            !coarse_grid_contains_box(sc, *new_infl) ||
            ei >= sc.edit_to_seqs.size() || sc.edit_to_seqs[ei].empty()) {
            need_rebuild = true;
            break;
        }
        for (const uint32_t seq : sc.edit_to_seqs[ei]) {
            if (seq >= sc.seq_to_bvh_leaf.size() || sc.seq_to_bvh_leaf[seq] == UINT32_MAX) {
                need_rebuild = true;
                break;
            }
        }
        if (need_rebuild) break;
        vpatches.push_back({ei, new_edit, old_infl, new_infl});
    }

    if (need_rebuild) {
        std::vector<sdf_engine::Edit> new_edits = sc.edits;
        for (const auto& [ei, ne] : patches) {
            if (ei >= new_edits.size()) throw std::out_of_range("Incremental edit index out of range");
            new_edits[ei] = ne;
        }
        const auto rebuilt = build_lod_scene_data(new_edits, sc.instructions, sc.config);
        sdf::DirtyRegion full;
        full.mark_full_dirty();
        return apply_scene_dirty(rebuilt, full, wait_for_gpu, budget);
    }

    auto ancestor_end_k_for_seq = [&](uint32_t seq) -> float {
        float sum = 0.0f;
        uint32_t g = sc.seq_to_group[seq];
        while (g != UINT32_MAX) {
            sum += std::max(0.0f, sc.gpu_groups[g].end_k);
            g = sc.gpu_groups[g].parent_idx;
        }
        return sum;
    };
    auto ancestor_end_k_above = [&](uint32_t gid) -> float {
        float sum = 0.0f;
        uint32_t p = sc.gpu_groups[gid].parent_idx;
        while (p != UINT32_MAX) {
            sum += std::max(0.0f, sc.gpu_groups[p].end_k);
            p = sc.gpu_groups[p].parent_idx;
        }
        return sum;
    };
    auto expand_box = [](const sdf::Bounds3& b, float pad) -> sdf::Bounds3 {
        if (!(pad > 0.0f)) return b;
        constexpr float inf = std::numeric_limits<float>::infinity();
        sdf::Bounds3 out = b;
        for (int a = 0; a < 3; ++a) {
            out.lower[a] = std::nextafter(out.lower[a] - pad, -inf);
            out.upper[a] = std::nextafter(out.upper[a] + pad, inf);
        }
        return out;
    };

    for (const auto& vp : vpatches) {
        const uint32_t ei = vp.edit_idx;
        float max_anc_k = 0.0f;
        for (const uint32_t seq : sc.edit_to_seqs[ei]) {
            max_anc_k = std::max(max_anc_k, ancestor_end_k_for_seq(seq));
        }
        dirty.add_edit_change(expand_box(*vp.old_infl, max_anc_k), expand_box(*vp.new_infl, max_anc_k), false);
        const bool was_cx = Impl::is_complex_bake_edit(sc.edits[ei]);
        const bool now_cx = Impl::is_complex_bake_edit(vp.new_edit);
        if (!was_cx && now_cx) ++impl_->complex_edit_count;
        else if (was_cx && !now_cx && impl_->complex_edit_count > 0u) --impl_->complex_edit_count;
        sc.edits[ei] = vp.new_edit;
        sc.all_edit_bounds[ei] = *vp.new_infl;
        dirty_edit_indices.push_back(ei);

        for (const uint32_t seq : sc.edit_to_seqs[ei]) {
            const uint32_t leaf = sc.seq_to_bvh_leaf[seq];
            auto changed_nodes = sc.bvh.refit(leaf, *vp.new_infl);
            dirty_bvh_nodes.insert(dirty_bvh_nodes.end(), changed_nodes.begin(), changed_nodes.end());
            dirty_bvh_leaves.push_back(leaf);

            uint32_t gid = sc.seq_to_group[seq];
            while (gid != UINT32_MAX) {
                const auto& prev_g = sc.gpu_groups[gid];
                const bool prev_finite = prev_g.loX <= prev_g.hiX;
                const sdf::Bounds3 prev_box{{prev_g.loX, prev_g.loY, prev_g.loZ}, {prev_g.hiX, prev_g.hiY, prev_g.hiZ}};
                recompute_group_bounds(sc, gid);
                const auto& cur_g = sc.gpu_groups[gid];
                const float group_pad = std::max(0.0f, cur_g.end_k) + ancestor_end_k_above(gid);
                if ((cur_g.flags & (1u | 4u)) != 0u || cur_g.end_k > 0.0f) {
                    if (prev_finite) dirty.add_box(expand_box(prev_box, group_pad));
                    if (cur_g.loX <= cur_g.hiX) {
                        const sdf::Bounds3 cur_box{{cur_g.loX, cur_g.loY, cur_g.loZ}, {cur_g.hiX, cur_g.hiY, cur_g.hiZ}};
                        dirty.add_box(expand_box(cur_box, group_pad));
                    }
                }
                dirty_group_indices.push_back(gid);
                gid = cur_g.parent_idx;
            }
        }
    }

    // Recompute domain_bounds (used for volume ratio check) and global_eval_band if any k changed.
    if (!sc.all_edit_bounds.empty()) {
        bool have = false;
        sdf::Bounds3 dom{{0, 0, 0}, {0, 0, 0}};
        for (size_t i = 0; i < sc.all_edit_bounds.size(); ++i) {
            const auto& b = sc.all_edit_bounds[i];
            if (b.upper[0] > 1e19f || b.lower[0] < -1e19f) continue;
            if (!have) { dom = b; have = true; }
            else {
                for (int a = 0; a < 3; ++a) {
                    dom.lower[a] = std::min(dom.lower[a], b.lower[a]);
                    dom.upper[a] = std::max(dom.upper[a], b.upper[a]);
                }
            }
        }
        if (have) sc.domain_bounds = dom;
    }
    if (blend_changed) {
        float g_w = lod_base_spacing_mm;
        for (auto it = sc.instructions.rbegin(); it != sc.instructions.rend(); ++it) {
            const float k = it->kind == sdf::BrickInstructionKind::Edit
                ? sc.edits[it->edit_index].blend_radius_k
                : (it->kind == sdf::BrickInstructionKind::End ? it->k : 0.0f);
            if (k > 0.0f) {
                g_w = std::nextafter(static_cast<float>(static_cast<double>(g_w) + static_cast<double>(k)),
                                     std::numeric_limits<float>::infinity());
            }
        }
        sc.global_eval_band = g_w;
        float max_edit_k = 0.0f;
        for (const auto& e : sc.edits) {
            max_edit_k = std::max(max_edit_k, std::max(0.0f, e.blend_radius_k));
        }
        float max_chain_k = 0.0f;
        for (size_t gi = 0; gi < sc.gpu_groups.size(); ++gi) {
            float chain = 0.0f;
            uint32_t cur = static_cast<uint32_t>(gi);
            while (cur != UINT32_MAX) {
                chain += std::max(0.0f, sc.gpu_groups[cur].end_k);
                cur = sc.gpu_groups[cur].parent_idx;
            }
            max_chain_k = std::max(max_chain_k, chain);
        }
        sc.max_local_k_mm = max_edit_k + max_chain_k;
    }

    if (dirty.full_dirty() ||
        dirty.dirty_volume_ratio(sc.domain_bounds) > 0.80f ||
        estimate_dirty_coarse_bricks(sc, dirty) > 1536u) {
        const auto rebuilt = build_lod_scene_data(sc.edits, sc.instructions, sc.config);
        const auto full_st = set_scene(rebuilt, budget);
        stats.fell_back_to_full = true;
        stats.bake_gpu_ms = full_st.coarse_bake_gpu_ms;
        stats.dirty_jobs = full_st.coarse_bricks;
        stats.select_overflow = full_st.select_overflow;
        stats.total_wall_ms = elapsed_ms(t0);
        return stats;
    }

    // Keep CPU packed BVH bytes mirrored cleanly
    const auto layout = sdf::edit_bvh_layout(sc.bvh);
    const auto& bvh_nodes = sc.bvh.nodes();
    const auto& bvh_bounds = sc.bvh.edit_bounds();
    for_each_contiguous_span(dirty_bvh_nodes, [&](uint32_t first, uint32_t count) {
        std::memcpy(sc.bvh_bytes.data() + size_t(first) * sizeof(sdf::EditBVHNode),
                    bvh_nodes.data() + first, size_t(count) * sizeof(sdf::EditBVHNode));
    });
    for_each_contiguous_span(dirty_bvh_leaves, [&](uint32_t first, uint32_t count) {
        std::memcpy(sc.bvh_bytes.data() + layout.bounds_offset + size_t(first) * sizeof(sdf::Bounds3),
                    bvh_bounds.data() + first, size_t(count) * sizeof(sdf::Bounds3));
    });

    const size_t patch_bytes =
        dirty_edit_indices.size() * (sizeof(sdf_engine::Edit) + sizeof(sdf::Bounds3)) +
        dirty_bvh_nodes.size() * sizeof(sdf::EditBVHNode) +
        dirty_bvh_leaves.size() * sizeof(sdf::Bounds3) +
        dirty_group_indices.size() * sizeof(LodGroupGPU) + 1024u;

    const auto cpu_done = Clock::now();
    stats = impl_->run_dirty_invalidate_and_bake(
        sc, dirty, patch_bytes,
        [&](Impl::FrameSlot& fs, size_t& off) {
            std::vector<uint32_t> eb_copy = dirty_edit_indices;
            for_each_contiguous_span(dirty_edit_indices, [&](uint32_t first, uint32_t count) {
                impl_->stage_copy(fs, off, impl_->edits_buf, size_t(first) * sizeof(sdf_engine::Edit),
                                  sc.edits.data() + first, size_t(count) * sizeof(sdf_engine::Edit));
            });
            for_each_contiguous_span(eb_copy, [&](uint32_t first, uint32_t count) {
                impl_->stage_copy(fs, off, impl_->all_bounds_buf, size_t(first) * sizeof(sdf::Bounds3),
                                  sc.all_edit_bounds.data() + first, size_t(count) * sizeof(sdf::Bounds3));
            });
            for_each_contiguous_span(dirty_bvh_nodes, [&](uint32_t first, uint32_t count) {
                impl_->stage_copy(fs, off, impl_->bvh_buf, size_t(first) * sizeof(sdf::EditBVHNode),
                                  bvh_nodes.data() + first, size_t(count) * sizeof(sdf::EditBVHNode));
            });
            for_each_contiguous_span(dirty_bvh_leaves, [&](uint32_t first, uint32_t count) {
                impl_->stage_copy(fs, off, impl_->bvh_buf, layout.bounds_offset + size_t(first) * sizeof(sdf::Bounds3),
                                  bvh_bounds.data() + first, size_t(count) * sizeof(sdf::Bounds3));
            });
            for_each_contiguous_span(dirty_group_indices, [&](uint32_t first, uint32_t count) {
                impl_->stage_copy(fs, off, impl_->struct_seqs_buf, size_t(first) * sizeof(LodGroupGPU),
                                  sc.gpu_groups.data() + first, size_t(count) * sizeof(LodGroupGPU));
            });
        },
        wait_for_gpu, budget, t0);
    if ((stats.select_overflow & (16u | 32u)) != 0u) {
        const auto rebuilt = build_lod_scene_data(sc.edits, sc.instructions, sc.config);
        const auto full_st = set_scene(rebuilt, budget);
        stats.fell_back_to_full = true;
        stats.bake_gpu_ms += full_st.coarse_bake_gpu_ms;
        stats.dirty_jobs = full_st.coarse_bricks;
        stats.select_overflow = full_st.select_overflow;
        stats.total_wall_ms = elapsed_ms(t0);
        return stats;
    }
    stats.cpu_ms = std::chrono::duration<double, std::milli>(cpu_done - t0).count();
    return stats;
}

std::vector<LodFp32Renderer::LodBrickDigest> LodFp32Renderer::test_only_hash_k4_bricks(
    uint32_t min_level, BenchGpuBudget* budget) {
    if (!impl_->has_scene) return {};
    impl_->flush_queue();

    const uint32_t max_out = impl_->opt.meta_pool_cap;
    const size_t digests_bytes = size_t(max_out) * 16u;
    auto digests_def = buffer(impl_->device.Get(), digests_bytes, D3D12_HEAP_TYPE_DEFAULT,
                              D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    auto count_def = buffer(impl_->device.Get(), 256u, D3D12_HEAP_TYPE_DEFAULT,
                            D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    auto digests_rb = buffer(impl_->device.Get(), digests_bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    auto count_rb = buffer(impl_->device.Get(), 256u, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);

    const auto d_uav = make_struct_uav_desc(max_out, 16u);
    const auto c_uav = make_raw_uav_desc(64u);
    impl_->device->CreateUnorderedAccessView(digests_def.Get(), nullptr, &d_uav, impl_->cpu_slot(kHashK4UavBase + 0));
    impl_->device->CreateUnorderedAccessView(count_def.Get(), nullptr, &c_uav, impl_->cpu_slot(kHashK4UavBase + 1));

    struct HashVerifyConstants {
        uint32_t metaPoolCap;
        uint32_t slotShiftX;
        uint32_t slotMaskX;
        uint32_t slotShiftY;
        uint32_t slotMaskY;
        uint32_t minLevel;
        uint32_t maxOutCount;
        uint32_t pad0;
    } hconst{
        max_out,
        impl_->opt.slot_shift_x,
        (1u << impl_->opt.slot_shift_x) - 1u,
        impl_->opt.slot_shift_y,
        (1u << impl_->opt.slot_shift_y) - 1u,
        min_level,
        max_out,
        0u
    };

    impl_->submit_timed(1, [&](ID3D12GraphicsCommandList* l) {
        ID3D12DescriptorHeap* heaps[] = {impl_->heap.Get()};
        l->SetDescriptorHeaps(1, heaps);

        l->CopyBufferRegion(count_def.Get(), 0, impl_->init_zero.Get(), 0, 16u);
        transition(l, count_def.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        impl_->set_state(l, impl_->brick_meta.Get(), impl_->meta_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        impl_->set_state(l, impl_->atlas_tex.Get(), impl_->atlas_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);

        l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
        l->SetPipelineState(impl_->hash_k4_pso.Get());
        l->SetComputeRootSignature(impl_->hash_k4_root.Get());
        l->SetComputeRootDescriptorTable(0, impl_->gpu_slot(kHashK4SrvBase));
        l->SetComputeRootDescriptorTable(1, impl_->gpu_slot(kHashK4UavBase));
        l->SetComputeRoot32BitConstants(2, sizeof(hconst) / 4, &hconst, 0);
        l->Dispatch(max_out, 1, 1);
        uav_barrier(l);
        l->EndQuery(impl_->clock.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);

        transition(l, count_def.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        transition(l, digests_def.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        l->CopyBufferRegion(count_rb.Get(), 0, count_def.Get(), 0, 16u);
        l->CopyBufferRegion(digests_rb.Get(), 0, digests_def.Get(), 0, digests_bytes);
    }, budget);

    uint32_t out_count = 0u;
    {
        void* mapped = nullptr;
        const D3D12_RANGE r{0, 4u};
        check(count_rb->Map(0, &r, &mapped), "Map(k4 count rb)");
        std::memcpy(&out_count, mapped, 4u);
        const D3D12_RANGE empty{0, 0};
        count_rb->Unmap(0, &empty);
    }
    out_count = std::min(out_count, max_out);

    std::vector<LodBrickDigest> out(out_count);
    if (out_count > 0u) {
        void* mapped = nullptr;
        const D3D12_RANGE r{0, size_t(out_count) * sizeof(LodBrickDigest)};
        check(digests_rb->Map(0, &r, &mapped), "Map(k4 digests rb)");
        std::memcpy(out.data(), mapped, size_t(out_count) * sizeof(LodBrickDigest));
        const D3D12_RANGE empty{0, 0};
        digests_rb->Unmap(0, &empty);
    }
    std::sort(out.begin(), out.end(), [](const LodBrickDigest& a, const LodBrickDigest& b) {
        if (a.key_hi != b.key_hi) return a.key_hi < b.key_hi;
        return a.key_lo < b.key_lo;
    });
    return out;
}

void LodFp32Renderer::set_render_env(const sdf_engine::RenderEnvDesc& env) {
    const bool need_reset = (env.reset_accum != 0u) || !Impl::same_path_accum_env(impl_->render_env_cur, env);
    impl_->render_env_cur = env;
    impl_->render_env_cur.reset_accum = 0u;
    if (need_reset) {
        impl_->path_spp = 0u;
        impl_->oidn_valid = false;
        impl_->oidn_spp_tag = 0u;
        impl_->last_path_env = impl_->render_env_cur;
        impl_->latest_ring_stats.path_spp = 0u;
        impl_->latest_ring_stats.oidn_applied = false;
    }
}

const sdf_engine::RenderEnvDesc& LodFp32Renderer::render_env() const noexcept {
    return impl_->render_env_cur;
}

void LodFp32Renderer::reset_path_accumulation() noexcept {
    impl_->path_spp = 0u;
    impl_->oidn_valid = false;
    impl_->oidn_spp_tag = 0u;
    impl_->render_env_cur.reset_accum = 0u;
    impl_->latest_ring_stats.path_spp = 0u;
    impl_->latest_ring_stats.oidn_applied = false;
}

uint32_t LodFp32Renderer::path_sample_count() const noexcept {
    return impl_->path_spp;
}

void LodFp32Renderer::set_ibl_texture(uint32_t width, uint32_t height, std::span<const float> rgba32f) {
    if (width == 0u || height == 0u || rgba32f.size() != size_t(width) * size_t(height) * 4u) {
        throw std::invalid_argument("LodFp32Renderer::set_ibl_texture invalid dimensions or span size");
    }
    impl_->flush_queue();
    impl_->ensure_path_pipelines();
    for (auto& s : impl_->frame_slots) {
        impl_->consume_completed_slot(s);
    }

    D3D12_RESOURCE_DESC idesc{};
    idesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    idesc.Width = width;
    idesc.Height = height;
    idesc.DepthOrArraySize = 1;
    idesc.MipLevels = 1;
    idesc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    idesc.SampleDesc.Count = 1;

    impl_->ibl_tex = resource(impl_->device.Get(), idesc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
    impl_->ibl_state = D3D12_RESOURCE_STATE_COPY_DEST;

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT64 up_bytes = 0;
    impl_->device->GetCopyableFootprints(&idesc, 0, 1, 0, &fp, nullptr, nullptr, &up_bytes);
    auto up = buffer(impl_->device.Get(), up_bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    void* mapped = nullptr;
    const D3D12_RANGE empty{0, 0};
    check(up->Map(0, &empty, &mapped), "Map(ibl upload)");
    auto* dst = static_cast<uint8_t*>(mapped) + fp.Offset;
    const size_t row_bytes = size_t(width) * 16u;
    const auto* src = reinterpret_cast<const uint8_t*>(rgba32f.data());
    for (uint32_t y = 0; y < height; ++y) {
        std::memcpy(dst + size_t(y) * fp.Footprint.RowPitch, src + size_t(y) * row_bytes, row_bytes);
    }
    up->Unmap(0, nullptr);

    check(impl_->allocator->Reset(), "Reset(ibl upload alloc)");
    check(impl_->list->Reset(impl_->allocator.Get(), nullptr), "Reset(ibl upload list)");
    D3D12_TEXTURE_COPY_LOCATION dl{impl_->ibl_tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
    D3D12_TEXTURE_COPY_LOCATION sl{up.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, fp};
    impl_->list->CopyTextureRegion(&dl, 0, 0, 0, &sl, nullptr);
    impl_->set_state(impl_->list.Get(), impl_->ibl_tex.Get(), impl_->ibl_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    check(impl_->list->Close(), "Close(ibl upload list)");
    ID3D12CommandList* lists[] = {impl_->list.Get()};
    impl_->queue->ExecuteCommandLists(1, lists);
    impl_->flush_queue();

    D3D12_SHADER_RESOURCE_VIEW_DESC ibl_srv{};
    ibl_srv.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    ibl_srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    ibl_srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    ibl_srv.Texture2D.MipLevels = 1;
    impl_->device->CreateShaderResourceView(impl_->ibl_tex.Get(), &ibl_srv, impl_->cpu_slot(kPathSrvEvenBase + 21));
    impl_->device->CreateShaderResourceView(impl_->ibl_tex.Get(), &ibl_srv, impl_->cpu_slot(kPathSrvOddBase + 21));

    impl_->ibl_w = width;
    impl_->ibl_h = height;
    impl_->has_ibl_tex = true;
    impl_->default_ibl_uploaded = true;
    ++impl_->scene_rev;
}

bool LodFp32Renderer::readback_path_aux_buffers(uint32_t& out_w, uint32_t& out_h,
                                                 std::vector<float>& out_color_rgb32f,
                                                 std::vector<float>& out_albedo_rgb32f,
                                                 std::vector<float>& out_normal_rgb32f) {
    if (impl_->path_spp == 0u || impl_->path_tex_w == 0u || impl_->path_tex_h == 0u) {
        return false;
    }
    const uint32_t w = impl_->path_tex_w;
    const uint32_t h = impl_->path_tex_h;
    auto& hdr_tex = impl_->hdr_accum_tex[impl_->path_last_written_idx];
    if (!hdr_tex || !impl_->albedo_aux_tex || !impl_->normal_aux_tex) {
        return false;
    }

    impl_->flush_queue();
    impl_->ensure_path_pipelines();
    for (auto& s : impl_->frame_slots) {
        impl_->consume_completed_slot(s);
    }

    const auto tdesc = hdr_tex->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT64 rb_bytes = 0;
    impl_->device->GetCopyableFootprints(&tdesc, 0, 1, 0, &fp, nullptr, nullptr, &rb_bytes);

    auto rb_col = buffer(impl_->device.Get(), rb_bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    auto rb_alb = buffer(impl_->device.Get(), rb_bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    auto rb_nrm = buffer(impl_->device.Get(), rb_bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);

    impl_->submit_timed(0, [&](ID3D12GraphicsCommandList* l) {
        impl_->set_state(l, hdr_tex.Get(), impl_->hdr_accum_state[impl_->path_last_written_idx], D3D12_RESOURCE_STATE_COPY_SOURCE);
        impl_->set_state(l, impl_->albedo_aux_tex.Get(), impl_->albedo_aux_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
        impl_->set_state(l, impl_->normal_aux_tex.Get(), impl_->normal_aux_state, D3D12_RESOURCE_STATE_COPY_SOURCE);

        auto copy_tex = [&](ID3D12Resource* dst_rb, ID3D12Resource* src_tex) {
            D3D12_TEXTURE_COPY_LOCATION dl{dst_rb, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, fp};
            D3D12_TEXTURE_COPY_LOCATION sl{src_tex, D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
            l->CopyTextureRegion(&dl, 0, 0, 0, &sl, nullptr);
        };
        copy_tex(rb_col.Get(), hdr_tex.Get());
        copy_tex(rb_alb.Get(), impl_->albedo_aux_tex.Get());
        copy_tex(rb_nrm.Get(), impl_->normal_aux_tex.Get());

        impl_->set_state(l, hdr_tex.Get(), impl_->hdr_accum_state[impl_->path_last_written_idx], D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        impl_->set_state(l, impl_->albedo_aux_tex.Get(), impl_->albedo_aux_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        impl_->set_state(l, impl_->normal_aux_tex.Get(), impl_->normal_aux_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }, nullptr);

    auto extract_rgb32f = [&](ID3D12Resource* rb, std::vector<float>& dst) {
        dst.resize(size_t(w) * size_t(h) * 3u);
        void* mapped = nullptr;
        const D3D12_RANGE rr{0, size_t(rb_bytes)};
        check(rb->Map(0, &rr, &mapped), "Map(path aux rb)");
        const auto* base = static_cast<const uint8_t*>(mapped) + fp.Offset;
        for (uint32_t y = 0; y < h; ++y) {
            const auto* row = reinterpret_cast<const float*>(base + size_t(y) * fp.Footprint.RowPitch);
            float* out_row = dst.data() + size_t(y) * size_t(w) * 3u;
            for (uint32_t x = 0; x < w; ++x) {
                out_row[x * 3u + 0u] = row[x * 4u + 0u];
                out_row[x * 3u + 1u] = row[x * 4u + 1u];
                out_row[x * 3u + 2u] = row[x * 4u + 2u];
            }
        }
        const D3D12_RANGE empty{0, 0};
        rb->Unmap(0, &empty);
    };

    out_w = w;
    out_h = h;
    extract_rgb32f(rb_col.Get(), out_color_rgb32f);
    extract_rgb32f(rb_alb.Get(), out_albedo_rgb32f);
    extract_rgb32f(rb_nrm.Get(), out_normal_rgb32f);
    return true;
}

bool LodFp32Renderer::upload_oidn_denoised(uint32_t width, uint32_t height, std::span<const float> rgb32f, uint32_t spp_tag) {
    if (width == 0u || height == 0u ||
        width != impl_->path_tex_w || height != impl_->path_tex_h ||
        rgb32f.size() != size_t(width) * size_t(height) * 3u ||
        !impl_->oidn_hdr_tex ||
        impl_->path_spp == 0u ||
        impl_->path_spp != spp_tag) {
        return false;
    }

    impl_->flush_queue();
    impl_->ensure_path_pipelines();
    for (auto& s : impl_->frame_slots) {
        impl_->consume_completed_slot(s);
    }

    const auto tdesc = impl_->oidn_hdr_tex->GetDesc();
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp{};
    UINT64 up_bytes = 0;
    impl_->device->GetCopyableFootprints(&tdesc, 0, 1, 0, &fp, nullptr, nullptr, &up_bytes);
    auto up = buffer(impl_->device.Get(), up_bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    void* mapped = nullptr;
    const D3D12_RANGE empty{0, 0};
    check(up->Map(0, &empty, &mapped), "Map(oidn hdr upload)");
    auto* base = static_cast<uint8_t*>(mapped) + fp.Offset;
    for (uint32_t y = 0; y < height; ++y) {
        float* row = reinterpret_cast<float*>(base + size_t(y) * fp.Footprint.RowPitch);
        const float* in_row = rgb32f.data() + size_t(y) * size_t(width) * 3u;
        for (uint32_t x = 0; x < width; ++x) {
            row[x * 4u + 0u] = in_row[x * 3u + 0u];
            row[x * 4u + 1u] = in_row[x * 3u + 1u];
            row[x * 4u + 2u] = in_row[x * 3u + 2u];
            row[x * 4u + 3u] = 1.0f;
        }
    }
    up->Unmap(0, nullptr);

    impl_->oidn_valid = true;
    impl_->oidn_spp_tag = spp_tag;

    impl_->submit_timed(0, [&](ID3D12GraphicsCommandList* l) {
        impl_->set_state(l, impl_->oidn_hdr_tex.Get(), impl_->oidn_hdr_state, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_TEXTURE_COPY_LOCATION dl{impl_->oidn_hdr_tex.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, {}};
        D3D12_TEXTURE_COPY_LOCATION sl{up.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, fp};
        l->CopyTextureRegion(&dl, 0, 0, 0, &sl, nullptr);

        impl_->set_state(l, impl_->oidn_hdr_tex.Get(), impl_->oidn_hdr_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        impl_->set_state(l, impl_->albedo_aux_tex.Get(), impl_->albedo_aux_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        impl_->set_state(l, impl_->normal_aux_tex.Get(), impl_->normal_aux_state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        impl_->set_state(l, impl_->frame_tex.Get(), impl_->frame_state, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        ID3D12DescriptorHeap* heaps[] = {impl_->heap.Get()};
        l->SetDescriptorHeaps(1, heaps);

        const uint32_t den_sample_idx = (impl_->path_spp > 0u) ? (impl_->path_spp - 1u) : 0u;
        const uint32_t cb_den = impl_->upload_path_env_cb(impl_->build_render_env_gpu(den_sample_idx, true));
        LodRenderConstants rconst = impl_->make_render_constants(impl_->last_render_cam);
        rconst.flags = (rconst.flags & ~lod_debug_mask) | lod_debug_shaded;
        const UINT gx = (impl_->frame_width + 7u) / 8u;
        const UINT gy = (impl_->frame_height + 7u) / 8u;

        l->SetPipelineState(impl_->denoise_pso.Get());
        l->SetComputeRootSignature(impl_->denoise_root.Get());
        l->SetComputeRootDescriptorTable(0, impl_->gpu_slot(kDenoiseSrvOidnBase));
        l->SetComputeRootDescriptorTable(1, impl_->gpu_slot(kDenoiseUavBase));
        l->SetComputeRoot32BitConstants(2, sizeof(LodRenderConstants) / 4, &rconst, 0);
        l->SetComputeRootConstantBufferView(3, impl_->path_env_cbs[cb_den]->GetGPUVirtualAddress());
        l->Dispatch(gx, gy, 1);
        uav_barrier(l, impl_->frame_tex.Get());
    }, nullptr);

    impl_->latest_ring_stats.path_spp = impl_->path_spp;
    impl_->latest_ring_stats.oidn_applied = (impl_->render_env_cur.use_oidn != 0u);
    ++impl_->frame_counter;
    return true;
}

} // namespace sdf_lod
