// sdf_types.h — Shared types for SDF engine (CPU/GPU)
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include "sdf_primitive_type.h"
#include "sdf_operation_type.h"
#include "sdf_transform.h"

namespace sdf_engine {

// Битовые флаги материала внутри Edit::_pad[2] (биты 16..31).
inline constexpr uint32_t SDF_MAT_HAS_COLOR    = 1u << 16;
inline constexpr uint32_t SDF_MAT_HAS_PBR      = 1u << 17;
inline constexpr uint32_t SDF_MAT_HAS_PALETTE  = 1u << 18;
inline constexpr uint32_t SDF_MAT_AFFECT_COLOR = 1u << 19;
inline constexpr uint32_t SDF_EDIT_SHELL_SHIFT = 20u;
inline constexpr uint32_t SDF_EDIT_SHELL_MASK  = 0xfff00000u;

inline uint32_t pack_shell_half_u12(float h) noexcept {
    if (!(h > 0.0f)) return 0u;
    float min_h = 0.0f;
    float max_h = 0.0f;
    const uint32_t min_bits = 0x38010000u;
    const uint32_t max_bits = 0x47ff0000u;
    std::memcpy(&min_h, &min_bits, sizeof(min_h));
    std::memcpy(&max_h, &max_bits, sizeof(max_h));
    if (h < min_h) h = min_h;
    if (h > max_h) h = max_h;
    uint32_t bits = 0u;
    std::memcpy(&bits, &h, sizeof(bits));
    uint32_t rounded = (bits + 0x00008000u) >> 16u;
    if (rounded < 0x3801u) rounded = 0x3801u;
    if (rounded > 0x47ffu) rounded = 0x47ffu;
    return rounded - 0x3800u;
}

inline float unpack_shell_half_u12(uint32_t pad2) noexcept {
    const uint32_t u = (pad2 >> SDF_EDIT_SHELL_SHIFT) & 0x0fffu;
    if (u == 0u) return 0.0f;
    const uint32_t bits = (u + 0x3800u) << 16u;
    float f = 0.0f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

struct EditMaterial {
    std::array<uint8_t, 3> rgb{200, 200, 200};
    uint8_t palette_idx = 0;
    float rough = 0.35f;
    float metal = 0.0f;
    float emit = 0.0f;
    float ior = 1.5f;
    uint16_t material_id = 0;
    bool has_color = false;
    bool has_pbr = false;
    bool has_palette = false;
    bool affect_color = true;
};

enum class MaterialShaderType : uint32_t {
    StandardPBR = 0,
    Clearcoat = 1,
    Glass = 2,
    Subsurface = 3,
    AnisoMetal = 4,
    Emissive = 5,
    CloudMatte = 6,
    ToonMatCap = 7,
    COUNT
};

enum class MaterialProcMode : uint32_t {
    None = 0,
    NoiseFBM = 1,
    Checker = 2,
    Stripes = 3,
    Voronoi = 4,
    WoodGrain = 5,
    MarbleVein = 6,
    COUNT
};

inline constexpr uint32_t SDF_MFLAG_TRIPLANAR       = 1u << 0;
inline constexpr uint32_t SDF_MFLAG_EDGE_WEAR       = 1u << 1;
inline constexpr uint32_t SDF_MFLAG_CAVITY          = 1u << 2;
inline constexpr uint32_t SDF_MFLAG_BUMP            = 1u << 3;
inline constexpr uint32_t SDF_MFLAG_DUAL_COLOR      = 1u << 4;
inline constexpr uint32_t SDF_MFLAG_ALBEDO_OVERRIDE = 1u << 5;

struct MaterialShaderDesc {
    MaterialShaderType shader_type = MaterialShaderType::StandardPBR;
    MaterialProcMode proc_mode = MaterialProcMode::None;
    uint32_t flags = SDF_MFLAG_TRIPLANAR;
    float ior = 1.5f;

    float roughness = 0.35f;
    float metallic = 0.0f;
    float emission = 0.0f;
    float coat_weight = 0.0f;

    float coat_roughness = 0.08f;
    float sss_radius = 2.0f;
    float proc_scale = 0.2f;
    float proc_strength = 0.35f;

    float proc_detail = 3.0f;
    float bump_strength = 0.15f;
    float edge_wear = 0.0f;
    float cavity_strength = 0.0f;

    std::array<float, 3> secondary_rgb{0.18f, 0.20f, 0.24f};
    float sec_rough_delta = 0.15f;

    std::array<float, 3> tint_rgb{0.85f, 0.96f, 0.98f};
    float spec_tint = 0.0f;

    std::array<float, 3> proc_offset{0.0f, 0.0f, 0.0f};
    float proc_warp = 0.0f;

    std::array<float, 3> albedo_rgb{0.78f, 0.78f, 0.78f};
    float albedo_override = 0.0f;
};

// Wave 2 (P-034.2): Progressive Path-Traced HDR Render environment & post-process settings
struct RenderEnvDesc {
    uint32_t env_mode = 0u;        // 0=Procedural Sky+Sun, 1=HDRI IBL, 2=Studio Gradient
    uint32_t max_bounces = 4u;     // 1..6
    uint32_t target_spp = 64u;     // 1..512
    uint32_t use_oidn = 1u;        // 1=Intel OIDN 1.x when converged (+GPU Bilateral real-time)
    uint32_t tone_map_aces = 1u;   // 1=ACES Filmic, 0=Reinhard
    uint32_t enable_ground = 1u;   // 1=Studio ground plane under scene bounds
    uint32_t auto_ground_z = 1u;   // 1=Auto from scene bounds min axis, 0=manual ground_z_mm
    uint32_t ground_axis = 0u;     // 0=Z-up (legacy engine API tests), 1=Y-up (SDF-Studio world space)
    uint32_t reset_accum = 0u;

    float sun_elevation_deg = 42.0f;
    float sun_azimuth_deg = 38.0f;
    float sun_angular_deg = 2.8f;
    float sun_intensity = 3.2f;
    std::array<float, 3> sun_color{1.0f, 0.94f, 0.86f};

    float sky_intensity = 1.15f;
    std::array<float, 3> sky_zenith{0.26f, 0.46f, 0.86f};
    std::array<float, 3> sky_horizon{0.74f, 0.84f, 0.95f};

    float ibl_rotation_deg = 0.0f;
    float ibl_intensity = 1.25f;

    float ground_z_mm = -20.0f;
    float ground_rough = 0.42f;
    std::array<float, 3> ground_albedo{0.22f, 0.24f, 0.28f};

    float exposure_ev = 0.0f;
    float gamma = 2.2f;
    float vignette = 0.18f;
    float bloom_intensity = 0.10f;
    float bounce_gi = 1.0f;
    float aperture_mm = 0.0f;
    float focus_dist_mm = 80.0f;
    float denoise_strength = 0.65f;
};

// Wave 3 (P-034.3): Oriented 2D contour segment for single-edit Contour2D primitive (Even-Odd parity SDF)
struct ContourSegGPU {
    float ax = 0.0f;
    float ay = 0.0f;
    float bx = 0.0f;
    float by = 0.0f;
};
static_assert(sizeof(ContourSegGPU) == 16);
static_assert(std::is_trivially_copyable_v<ContourSegGPU> && std::is_standard_layout_v<ContourSegGPU>);

// Edit: one primitive operation in the scene
// Preliminary layout (refined in S3)
struct Edit {
    PrimitiveType type;     // 4 bytes
    Operation op;           // 4 bytes
    BlendMode blend;        // 4 bytes
    float blend_radius_k;   // 4 bytes (mm)

    Transform transform;    // 64 bytes

    float params[8];        // primitive-specific (radii, heights, etc.)

    uint32_t group_id;      // for BVH and culling
    uint32_t _pad[3];       // [0]: rgba/palIdx, [1]: rough|metal|emit|ior (u8x4), [2]: matId(u16)|flags(u16)
};
static_assert(sizeof(Edit) == 128, "Edit should be 128 bytes (cache-friendly)");
static_assert(std::is_trivially_copyable_v<Edit> && std::is_standard_layout_v<Edit>);
static_assert(offsetof(Edit, type) == 0 && offsetof(Edit, op) == 4 && offsetof(Edit, blend) == 8);
static_assert(offsetof(Edit, blend_radius_k) == 12 && offsetof(Edit, transform) == 16);
static_assert(offsetof(Edit, params) == 80 && offsetof(Edit, group_id) == 112);
static_assert(offsetof(Edit, _pad) == 116);

inline void set_edit_shell_half(Edit& e, float half_thickness) noexcept {
    const uint32_t u = pack_shell_half_u12(half_thickness);
    e._pad[2] = (e._pad[2] & ~SDF_EDIT_SHELL_MASK) | (u << SDF_EDIT_SHELL_SHIFT);
}

inline void pack_edit_material(Edit& e, const EditMaterial& m) noexcept {
    if (!m.has_color && !m.has_pbr && !m.has_palette && m.material_id == 0u) {
        e._pad[0] = 0u;
        e._pad[1] = 0u;
        e._pad[2] &= SDF_EDIT_SHELL_MASK;
        return;
    }
    e._pad[0] = static_cast<uint32_t>(m.rgb[0]) |
                (static_cast<uint32_t>(m.rgb[1]) << 8) |
                (static_cast<uint32_t>(m.rgb[2]) << 16) |
                (static_cast<uint32_t>(m.palette_idx) << 24);
    const auto q8 = [](float x, float lo, float hi) noexcept -> uint32_t {
        const float t = (hi > lo) ? ((x - lo) / (hi - lo)) : 0.0f;
        const int v = static_cast<int>(std::lround(std::clamp(t, 0.0f, 1.0f) * 255.0f));
        return static_cast<uint32_t>(std::clamp(v, 0, 255));
    };
    e._pad[1] = q8(m.rough, 0.0f, 1.0f) |
                (q8(m.metal, 0.0f, 1.0f) << 8) |
                (q8(m.emit, 0.0f, 4.0f) << 16) |
                (q8(m.ior, 1.0f, 3.0f) << 24);
    uint32_t flags = 0u;
    if (m.has_color) flags |= SDF_MAT_HAS_COLOR;
    if (m.has_pbr) flags |= SDF_MAT_HAS_PBR;
    if (m.has_palette) flags |= SDF_MAT_HAS_PALETTE;
    if (m.affect_color) flags |= SDF_MAT_AFFECT_COLOR;
    e._pad[2] = (e._pad[2] & SDF_EDIT_SHELL_MASK) | static_cast<uint32_t>(m.material_id) | flags;
}

inline EditMaterial unpack_edit_material(const Edit& e) noexcept {
    EditMaterial m{};
    m.rgb = {
        static_cast<uint8_t>(e._pad[0] & 0xffu),
        static_cast<uint8_t>((e._pad[0] >> 8) & 0xffu),
        static_cast<uint8_t>((e._pad[0] >> 16) & 0xffu),
    };
    m.palette_idx = static_cast<uint8_t>((e._pad[0] >> 24) & 0xffu);
    m.rough = static_cast<float>(e._pad[1] & 0xffu) / 255.0f;
    m.metal = static_cast<float>((e._pad[1] >> 8) & 0xffu) / 255.0f;
    m.emit = (static_cast<float>((e._pad[1] >> 16) & 0xffu) / 255.0f) * 4.0f;
    m.ior = 1.0f + (static_cast<float>((e._pad[1] >> 24) & 0xffu) / 255.0f) * 2.0f;
    m.material_id = static_cast<uint16_t>(e._pad[2] & 0xffffu);
    m.has_color = (e._pad[2] & SDF_MAT_HAS_COLOR) != 0u;
    m.has_pbr = (e._pad[2] & SDF_MAT_HAS_PBR) != 0u;
    m.has_palette = (e._pad[2] & SDF_MAT_HAS_PALETTE) != 0u;
    m.affect_color = (e._pad[2] & SDF_MAT_AFFECT_COLOR) != 0u;
    return m;
}

inline bool edits_geometry_equal(const Edit& a, const Edit& b) noexcept {
    return std::memcmp(&a, &b, offsetof(Edit, _pad)) == 0 &&
           ((a._pad[2] ^ b._pad[2]) & SDF_EDIT_SHELL_MASK) == 0u;
}

// Чисто поверхностная краска (Dream/Spray Paint): не влияет на геометрию SDF и не перепекает кирпичи.
struct PaintStamp {
    float ax = 0.0f;
    float ay = 0.0f;
    float az = 0.0f;
    float radius_mm = 1.0f;

    float bx = 0.0f;
    float by = 0.0f;
    float bz = 0.0f;
    float softness = 0.35f; // кромка аэрографии [0.02..1.0]

    uint32_t rgba_packed = 0xffc8c8c8u; // R | (G<<8) | (B<<16) | (opacity_u8<<24)
    uint32_t pbr_packed = 0x00000059u;  // rough_u8 | (metal_u8<<8) | (affect_pbr_bit<<16)
    uint32_t pad0 = 0u;
    uint32_t pad1 = 0u;
};
static_assert(sizeof(PaintStamp) == 48, "PaintStamp must match HLSL PaintStampGPU (48B)");
static_assert(std::is_trivially_copyable_v<PaintStamp> && std::is_standard_layout_v<PaintStamp>);

inline PaintStamp make_paint_stamp(std::array<float, 3> p0,
                                   std::array<float, 3> p1,
                                   float radius_mm,
                                   float softness,
                                   std::array<uint8_t, 3> rgb,
                                   float opacity,
                                   float rough = 0.35f,
                                   float metal = 0.0f,
                                   bool affect_pbr = true) noexcept {
    const auto q8 = [](float x) noexcept -> uint32_t {
        const int v = static_cast<int>(std::lround(std::clamp(x, 0.0f, 1.0f) * 255.0f));
        return static_cast<uint32_t>(std::clamp(v, 0, 255));
    };
    PaintStamp st{};
    st.ax = p0[0]; st.ay = p0[1]; st.az = p0[2];
    st.radius_mm = std::max(0.05f, radius_mm);
    st.bx = p1[0]; st.by = p1[1]; st.bz = p1[2];
    st.softness = std::clamp(softness, 0.02f, 1.0f);
    st.rgba_packed = uint32_t(rgb[0]) | (uint32_t(rgb[1]) << 8) |
                     (uint32_t(rgb[2]) << 16) | (q8(opacity) << 24);
    st.pbr_packed = q8(rough) | (q8(metal) << 8) | (affect_pbr ? (1u << 16) : 0u);
    return st;
}

} // namespace sdf_engine
