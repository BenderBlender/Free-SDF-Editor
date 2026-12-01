#ifndef SDF_BRICK_CACHE_LOD_COMMON_HLSLI
#define SDF_BRICK_CACHE_LOD_COMMON_HLSLI

#ifdef __cplusplus
#include <cstddef>
#include <cstdint>
namespace sdf_lod {
using uint = std::uint32_t;
using uint2 = std::array<std::uint32_t, 2>;
using uint4 = std::array<std::uint32_t, 4>;
#else
#endif

static const uint lod_brick_side = 8u;
static const uint lod_brick_cells = 7u;
static const uint lod_brick_voxels = 512u;
static const uint lod_level_count = 11u;
static const float lod_base_spacing_mm = 0.0125f;
static const uint lod_coord_bias = 32768u;

static const uint lod_hash_empty = 0xffffffffu;
static const uint lod_hash_tombstone = 0xfffffffeu;
static const uint lod_no_slot = 0x1fffffu;

static const uint lod_state_free = 0u;
static const uint lod_state_locked = 1u;
static const uint lod_state_valid = 2u;
static const uint lod_state_dirty = 3u;

static const uint lod_sign_may_contain = 0u;
static const uint lod_sign_positive = 1u;
static const uint lod_sign_negative = 2u;

static const uint lod_debug_clay = 0u;
static const uint lod_debug_bricks = 1u;
static const uint lod_debug_levels = 2u;
static const uint lod_debug_steps = 3u;
static const uint lod_debug_error = 4u;
static const uint lod_debug_normals = 5u;
static const uint lod_debug_frame_bricks = 6u;
static const uint lod_debug_shaded = 7u;
static const uint lod_debug_path_render = 8u;
static const uint lod_debug_mask = 7u;

static const uint lod_mat_has_color = 1u << 16;
static const uint lod_mat_has_pbr = 1u << 17;
static const uint lod_mat_has_palette = 1u << 18;
static const uint lod_mat_affect_color = 1u << 19;
static const uint lod_edit_shell_mask = 0xfff00000u;

static const uint lod_shader_standard_pbr = 0u;
static const uint lod_shader_clearcoat = 1u;
static const uint lod_shader_glass = 2u;
static const uint lod_shader_subsurface = 3u;
static const uint lod_shader_aniso_metal = 4u;
static const uint lod_shader_emissive = 5u;
static const uint lod_shader_cloud_matte = 6u;
static const uint lod_shader_toon_matcap = 7u;

static const uint lod_proc_none = 0u;
static const uint lod_proc_noise_fbm = 1u;
static const uint lod_proc_checker = 2u;
static const uint lod_proc_stripes = 3u;
static const uint lod_proc_voronoi = 4u;
static const uint lod_proc_wood = 5u;
static const uint lod_proc_marble = 6u;

static const uint lod_mflag_triplanar = 1u << 0;
static const uint lod_mflag_edge_wear = 1u << 1;
static const uint lod_mflag_cavity = 1u << 2;
static const uint lod_mflag_bump = 1u << 3;
static const uint lod_mflag_dual_color = 1u << 4;
static const uint lod_mflag_albedo_override = 1u << 5;

static const uint lod_flag_solid_void = 8u;
static const uint lod_flag_freeze_stream = 16u;
static const uint lod_flag_error_full = 32u;
static const uint lod_flag_path_render = 64u;

inline uint lod_pack_level_layout(uint minLodLevel, uint slotShiftX, uint slotShiftY) {
    return (minLodLevel & 0xfu) | ((slotShiftX & 0xffu) << 8) | ((slotShiftY & 0xffu) << 16);
}
inline uint lod_unpack_min_level(uint v) { return v & 0xfu; }
inline uint lod_unpack_slot_shift_x(uint v) { return (v >> 8) & 0xffu; }
inline uint lod_unpack_slot_shift_y(uint v) { return (v >> 16) & 0xffu; }

static const uint lod_max_raw_requests = 1024u;
static const uint lod_max_bake_per_frame = 4096u;
static const uint lod_max_sync_jobs_cap = 16384u;
static const uint lod_stream_stage_base = 16384u;
static const uint lod_hash_max_probe = 128u;
static const uint lod_req_bank_count = 4u;
static const uint lod_req_bucket_cap = 1024u;
static const uint lod_req_queue_total = lod_req_bank_count * 11u * lod_req_bucket_cap;
static const uint lod_req_seen_mask = 0x7ffffu; // 524288 slots (2 MB)

// Counters layout inside gLodCounters RWByteAddressBuffer (byte offsets)
static const uint lod_ctr_req_count = 0u;
static const uint lod_ctr_free_slot_top = 4u;
static const uint lod_ctr_free_meta_top = 8u;
static const uint lod_ctr_arena_head = 12u;
static const uint lod_ctr_accepted_count = 16u;
static const uint lod_ctr_tombstone_count = 20u;
static const uint lod_ctr_occupied_count = 24u;
static const uint lod_ctr_evict_cursor = 28u;
static const uint lod_ctr_has_pending = 32u;
static const uint lod_ctr_select_overflow = 36u;
static const uint lod_ctr_error_checked = 40u;
static const uint lod_ctr_error_within_half = 44u;
static const uint lod_ctr_bank_unique_base = 48u; // 4 banks * 4B = 16B (bytes 48..63)
static const uint lod_ctr_level_counts_base = 64u; // 4 banks * 11 levels * 4B = 176B (bytes 64..239)
static const uint lod_ctr_last_bake_frame = 240u;
static const uint lod_counters_bytes = 256u;

static const uint lod_meta_has_child_hint_bit = 1u << 28;

struct BrickMetaGPU {
    uint key_lo;
    uint key_hi;
    uint slot_state_sign;
    uint minmax_packed;
};

struct LodRequestGPU {
    uint key_lo;
    uint key_hi;
    uint priority;
    uint parent_meta;
};

struct LodBakeJobGPU {
    int brick_x;
    int brick_y;
    int brick_z;
    uint level;

    uint meta_idx;
    uint atlas_slot;
    uint prog_offset;
    uint prog_count;

    float eval_band;
    uint pad0;
    uint pad1;
    uint pad2;
};

struct LodGroupGPU {
    uint begin_seq;
    uint end_seq;
    uint parent_idx;
    uint flags; // bit0: is_intersect, bit1: unbounded, bit2: keep_empty_blend

    float loX;
    float loY;
    float loZ;
    float end_k;

    float hiX;
    float hiY;
    float hiZ;
    uint pad0;
};

struct LodRenderConstants {
    uint width;
    uint height;
    uint orthoMode;
    uint frameIndex;

    float eyeX;
    float eyeY;
    float eyeZ;
    float nearT;

    float rightX;
    float rightY;
    float rightZ;
    float farT;

    float upX;
    float upY;
    float upZ;
    float projScaleX;

    float forwardX;
    float forwardY;
    float forwardZ;
    float projScaleY;

    int coarseFirstX;
    int coarseFirstY;
    int coarseFirstZ;
    uint kTop;

    uint coarseGridX;
    uint coarseGridY;
    uint coarseGridZ;
    uint minLodLevel;

    uint hashMask;
    uint flags;
    float lodScale;
    uint reqQueueCap;
};

struct LodBakeConstants {
    uint editCount;
    uint instCount;
    uint bvhNodeCount;
    uint bvhIndicesOffset;

    uint bvhBoundsOffset;
    uint unindexedCount;
    uint structCount;
    uint hashMask;

    uint slotShiftX;
    uint slotMaskX;
    uint slotShiftY;
    uint slotMaskY;

    uint frameIndex;
    uint maxBakePerFrame;
    uint maxEvalBudget;
    uint maxProgramArena;

    // Evaluation band W_k for levels 0..11 packed into 3 float4s (12 uint32)
    float evalBand0;
    float evalBand1;
    float evalBand2;
    float evalBand3;

    float evalBand4;
    float evalBand5;
    float evalBand6;
    float evalBand7;

    float evalBand8;
    float evalBand9;
    float evalBand10;
    uint intersectCount;

    uint tailBvhNodeCount;
    uint tailBvhEditCount;
    uint tailBvhIndicesOffset;
    uint tailBvhBoundsOffset;
};

struct LodInvalidateConstants {
    uint coarseCount;
    uint metaPoolCap;
    uint dirtyBoxCount;
    uint hashMask;

    uint passMode;    // 0 = coarse pinned [< coarseCount], 1 = fine unpinned [>= coarseCount]
    uint maxSyncJobs; // max jobs buffered in gBakeJobs (e.g. 2048)
    uint slotReserve; // keep minimum free slots reserved before recycling unpinned no-slot bricks
    uint pad0;
};

struct PaintStampGPU {
    float ax, ay, az, radiusMm;
    float bx, by, bz, softness;
    uint rgbaPacked;
    uint pbrPacked;
    uint pad0;
    uint pad1;
};

struct PaintBvhNodeGPU {
    float loX, loY, loZ;
    uint leftOrFirst;  // leaf if count > 0 (start index in gPaintIdx), else left child
    float hiX, hiY, hiZ;
    uint rightOrCount; // leaf count > 0 => leaf, else right child
};

struct LodShadeConstants {
    LodRenderConstants frame; // 32 DWORDs

    uint editCount;
    uint instCount;
    uint bvhNodeCount;
    uint bvhIndicesOffset;

    uint bvhBoundsOffset;
    uint unindexedCount;
    uint structCount;
    uint intersectCount;

    uint tailBvhNodeCount;
    uint tailBvhEditCount;
    uint tailBvhIndicesOffset;
    uint tailBvhBoundsOffset;

    float maxChainK;
    uint shadeFlags; // bit 0=PBR+CSG mats, bit 1=PaintBVH stamps, bit 2=HQ Soderlund Shadows, bit 3=RichShaders, hi16=materialCount
    uint paintStampCount;
    uint paintBvhNodeCount;
};

struct MaterialGPU {
    uint shader_type;
    uint proc_mode;
    uint flags;
    float ior;

    float roughness;
    float metallic;
    float emission;
    float coat_weight;

    float coat_roughness;
    float sss_radius;
    float proc_scale;
    float proc_strength;

    float proc_detail;
    float bump_strength;
    float edge_wear;
    float cavity_strength;

    float sec_r;
    float sec_g;
    float sec_b;
    float sec_rough_delta;

    float tint_r;
    float tint_g;
    float tint_b;
    float spec_tint;

    float proc_offset_x;
    float proc_offset_y;
    float proc_offset_z;
    float proc_warp;

    float albedo_r;
    float albedo_g;
    float albedo_b;
    float albedo_override;
};

struct RenderEnvGPU {
    uint envMode;          // 0=Sky+Sun, 1=HDRI IBL, 2=Studio Gradient
    uint sampleIndex;      // 0..N progressive sample
    uint maxBounces;       // 1..6
    uint flags;            // bit0=ACES, bit1=Ground, bit2=HasIBL, bit3=HasOIDN, bit4=SubpixelJitter

    float sunDirX;
    float sunDirY;
    float sunDirZ;
    float sunCosHalfAngle;

    float sunColorR;
    float sunColorG;
    float sunColorB;
    float sunIntensity;

    float skyZenithR;
    float skyZenithG;
    float skyZenithB;
    float skyIntensity;

    float skyHorizonR;
    float skyHorizonG;
    float skyHorizonB;
    float iblRotationRad;

    float iblIntensity;
    float iblWidth;
    float iblHeight;
    float groundZ;

    float groundAlbedoR;
    float groundAlbedoG;
    float groundAlbedoB;
    float groundRough;

    float exposureScale;
    float invGamma;
    float vignette;
    float bloomIntensity;

    float bounceGi;
    float apertureMm;
    float focusDistMm;
    float denoiseStrength;
};

#ifdef __cplusplus
static_assert(sizeof(BrickMetaGPU) == 16);
static_assert(sizeof(LodRequestGPU) == 16);
static_assert(sizeof(LodBakeJobGPU) == 48);
static_assert(sizeof(LodGroupGPU) == 48);
static_assert(sizeof(PaintStampGPU) == 48);
static_assert(sizeof(PaintBvhNodeGPU) == 32);
static_assert(sizeof(LodRenderConstants) == 128);
static_assert(sizeof(LodBakeConstants) == 128);
static_assert(sizeof(LodInvalidateConstants) == 32);
static_assert(sizeof(LodShadeConstants) == 192);
static_assert(sizeof(MaterialGPU) == 128);
static_assert(sizeof(RenderEnvGPU) == 144);
} // namespace sdf_lod
#endif

#endif
