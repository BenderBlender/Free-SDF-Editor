#ifndef SDF_RENDER_FP32_COMMON_HLSLI
#define SDF_RENDER_FP32_COMMON_HLSLI

#ifdef __cplusplus
#include <cstddef>
#include <cstdint>
namespace sdf_fp32 {
using uint = std::uint32_t;
#else
#endif

static const uint render_fp32_missing_job = 0xffffffffu;
static const uint render_fp32_sign_may_contain = 0u;
static const uint render_fp32_sign_positive = 1u;
static const uint render_fp32_sign_negative = 2u;

static const uint render_fp32_status_miss = 0u;
static const uint render_fp32_status_hit = 1u;
static const uint render_fp32_status_solid_face = 2u;

static const uint render_fp32_flag_solid_void = 1u << 4;
static const uint render_fp32_debug_mask = 0x0fu;
static const uint render_fp32_debug_clay = 0u;
static const uint render_fp32_debug_bricks = 1u;

struct BrickSummaryConstants {
    uint jobCount;
    uint jobsByteOffset;
    uint summariesByteOffset;
    uint reserved;
};

struct RenderFp32Constants {
    uint width;
    uint height;
    uint orthoMode;
    float spacing;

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

    int firstBrickX;
    int firstBrickY;
    int firstBrickZ;
    float band;

    uint gridExtentX;
    uint gridExtentY;
    uint gridExtentZ;
    uint jobCount;

    uint jobsOffset;
    uint lookupOffset;
    uint summariesOffset;
    uint flags;
};

static const uint render_fp32_summary_constants_words = 4u;
static const uint render_fp32_constants_words = 32u;
static const uint render_fp32_diag_bytes = 16u;

#ifdef __cplusplus
static_assert(sizeof(BrickSummaryConstants) == render_fp32_summary_constants_words * 4);
static_assert(sizeof(RenderFp32Constants) == render_fp32_constants_words * 4);
static_assert(offsetof(RenderFp32Constants, flags) == 124);
} // namespace sdf_fp32
#endif

#endif
