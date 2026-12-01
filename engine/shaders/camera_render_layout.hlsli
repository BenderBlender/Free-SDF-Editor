#ifndef SDF_CAMERA_RENDER_LAYOUT_HLSLI
#define SDF_CAMERA_RENDER_LAYOUT_HLSLI
#ifdef __cplusplus
#include <cstddef>
#include <cstdint>
using uint = std::uint32_t;
#endif

static const uint camera_render_scene_magic = 0x354e4353u;
static const uint camera_render_scene_version = 1u;
static const uint camera_render_scene_words = 32u;
static const uint camera_render_scene_bytes = 128u;
static const uint camera_render_job_bytes = 32u;
static const uint camera_render_summary_bytes = 12u;
static const uint camera_render_ray_bytes = 32u;
static const uint camera_render_display_words = 13u;
static const uint camera_render_missing_job = 0xffffffffu;
static const uint camera_render_input_cap = 4u * 1024u * 1024u;
static const uint camera_render_atlas_cap = 2u * 1024u * 1024u;
static const uint camera_render_output_cap = 2u * 1024u * 1024u;
static const uint camera_trace_threads = 8u;
static const uint camera_wide_trace_threads = 32u;
static const uint camera_continuation_words = 32u;
static const uint camera_viewport_group_cap = 64u;

// Header offsets — номера uint32, не byte addresses таблиц.
static const uint camera_scene_off_magic = 0u;
static const uint camera_scene_off_version = 1u;
static const uint camera_scene_off_bytes = 2u;
static const uint camera_scene_off_job_count = 3u;
static const uint camera_scene_off_lookup_count = 4u;
static const uint camera_scene_off_jobs = 5u;
static const uint camera_scene_off_lookup = 6u;
static const uint camera_scene_off_summaries = 7u;
static const uint camera_scene_off_first_brick = 8u;
static const uint camera_scene_off_grid_extent = 11u;
static const uint camera_scene_off_lower = 14u;
static const uint camera_scene_off_upper = 17u;
static const uint camera_scene_off_atlas_extent = 20u;
static const uint camera_scene_off_reserved = 23u;

struct CameraRenderConstants {
    uint first_ray;
    uint ray_count;
    uint input_bytes;
    uint scene_bytes;
    uint ray_offset;
    uint display_offset;
    uint width;
    uint height;
    uint tau_power;
    uint output_words;
    uint output_ray_origin;
};
static const uint camera_render_constant_words = 11u;
#ifdef __cplusplus
static_assert(sizeof(CameraRenderConstants) == 44);
static_assert(sizeof(CameraRenderConstants) == camera_render_constant_words * sizeof(uint));
static_assert(offsetof(CameraRenderConstants, output_ray_origin) == 40);
#endif

inline bool camera_render_output_origin_valid(uint origin, uint ray_count, bool viewport) {
    // Последний маркер плитки равен origin + ray_count. Ноль зарезервирован.
    return viewport ? ray_count <= 0xffffffffu - origin : origin == 0;
}

inline uint camera_render_viewport_marker(uint origin, uint local_ray) {
    // Вызов после проверки диапазона плитки и local_ray < ray_count.
    return origin + local_ray + 1u;
}

static const uint camera_frame_magic = 0x354d5246u;
static const uint camera_frame_version = 1u;
static const uint camera_frame_words = 96u;
static const uint camera_viewport_words = 4u;
#ifdef SDF_CAMERA_VIEWPORT
static const uint camera_output_stride = camera_viewport_words;
#else
static const uint camera_output_stride = camera_frame_words;
#endif
static const uint camera_frame_off_magic = 0u;
static const uint camera_frame_off_version = 1u;
static const uint camera_frame_off_status = 2u;
static const uint camera_frame_off_stage = 3u;
static const uint camera_frame_off_reason = 4u;
static const uint camera_frame_off_detail = 5u;
static const uint camera_frame_off_ray = 6u;
static const uint camera_frame_off_job = 7u;
static const uint camera_frame_off_bricks = 8u;
static const uint camera_frame_off_cells = 9u;
static const uint camera_frame_off_visited = 10u;
static const uint camera_frame_off_depth = 11u;
static const uint camera_frame_off_flags = 12u;
static const uint camera_frame_off_enclosure_valid = 13u;
static const uint camera_frame_off_cell_lower = 14u;
static const uint camera_frame_off_u = 17u;
static const uint camera_frame_off_time = 21u;
static const uint camera_frame_off_local_position = 25u;
static const uint camera_frame_off_position = 37u;
static const uint camera_frame_off_entry = 49u;
static const uint camera_frame_off_exit = 56u;
static const uint camera_frame_off_provenance = 63u;
static const uint camera_frame_off_provenance_u = 64u;
static const uint camera_frame_off_rgba = 66u;
static const uint camera_frame_off_view_depth = 67u;
static const uint camera_frame_off_normal = 68u;
static const uint camera_frame_off_representative = 71u;
static const uint camera_frame_off_nodes = 74u;
static const uint camera_frame_off_reserved = 82u;

static const uint camera_render_miss = 0u;
static const uint camera_render_hit = 1u;
static const uint camera_render_coincident = 2u;
static const uint camera_render_unresolved = 3u;
static const uint camera_render_invalid = 4u;
static const uint camera_render_stage_none = 0u;
static const uint camera_render_stage_dda = 1u;
static const uint camera_render_stage_lookup = 2u;
static const uint camera_render_stage_cell = 3u;
static const uint camera_render_stage_shade = 4u;
static const uint camera_render_child_entry = 30u;
static const uint camera_render_child_exit = 31u;
static const uint camera_render_counter_overflow = 32u;
static const uint camera_render_region_quotient = 33u;
static const uint camera_render_lookup_missing = 1u;
static const uint camera_render_lookup_metadata = 2u;
static const uint camera_render_snapshot_binding = 3u;
static const uint camera_render_raw_code = 4u;
static const uint camera_render_normal_uncertain = 1u;
static const uint camera_render_normal_singular = 2u;
static const uint camera_render_shade_arithmetic = 3u;
static const uint camera_render_flag_written = 1u << 0;
static const uint camera_render_flag_cell = 1u << 1;
static const uint camera_render_flag_nodes = 1u << 2;
static const uint camera_render_flag_time = 1u << 3;
static const uint camera_render_flag_regular = 1u << 4;
static const uint camera_render_flag_uncertain = 1u << 5;
static const uint camera_render_flag_singular = 1u << 6;
static const uint camera_render_flag_shade = 1u << 7;
static const uint camera_render_flag_representative = 1u << 8;
#ifdef __cplusplus
// Валидатор умножает стороны кадра после проверки каждой из них.
static_assert((camera_render_output_cap / 4) / camera_frame_words <= 65535);
#endif
#endif
