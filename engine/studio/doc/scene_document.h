#pragma once

#include "rig/creature_rig.h"

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace sdf_studio::doc {

struct ExtraField {
    std::string key;
    std::string value;
    bool is_array_or_object = false; // сохраняет сырые структуры (render/asset/nested) при неизвестном типе
};

struct TransformTrs {
    std::array<float, 3> t{0.0f, 0.0f, 0.0f};
    // Row-wise groups in text represent column basis vectors [col0.xyz, col1.xyz, col2.xyz] per MagicaCSG .mcsg.
    std::array<float, 9> r{1.0f, 0.0f, 0.0f,
                           0.0f, 1.0f, 0.0f,
                           0.0f, 0.0f, 1.0f};
    std::array<float, 3> s{1.0f, 1.0f, 1.0f};
};

struct MaterialDef {
    float ior = 1.5f;
    float rough = 0.35f;
    float metal = 0.0f;
    float emit = 0.0f;
    // Wave 1 (P-034.1): Rich Real-Time Shaders + Post-CSG Procedural Surface
    uint32_t shader_type = 0u; // sdf_engine::MaterialShaderType (0..7)
    uint32_t proc_mode = 0u;   // sdf_engine::MaterialProcMode (0..6)
    uint32_t flags = 1u;       // bit0=Triplanar, bit1=Wear, bit2=Cavity, bit3=Bump, bit4=DualColor, bit5=AlbedoOverride
    float coat_weight = 0.0f;
    float coat_rough = 0.08f;
    float sss_radius = 2.0f;
    float proc_scale = 0.2f;
    float proc_strength = 0.35f;
    float proc_detail = 3.0f;
    float bump_strength = 0.15f;
    float edge_wear = 0.0f;
    float cavity_strength = 0.0f;
    float sec_rough_delta = 0.15f;
    float spec_tint = 0.0f;
    float proc_warp = 0.0f;
    float albedo_override = 0.0f;
    std::array<float, 3> secondary_rgb{0.18f, 0.20f, 0.24f};
    std::array<float, 3> tint_rgb{0.85f, 0.96f, 0.98f};
    std::array<float, 3> proc_offset{0.0f, 0.0f, 0.0f};
    std::array<float, 3> albedo_rgb{0.78f, 0.78f, 0.78f};
    std::string name;
    std::vector<ExtraField> extra_fields;
};

struct StrokeSampleNode {
    std::array<float, 3> p{0.0f, 0.0f, 0.0f};
    float r = 1.0f;
};

constexpr uint32_t kMaxArrayInstancesPerNode = 128u;
constexpr uint32_t kMaxCurvePoints = 64u;

enum class ArrayMode : uint8_t {
    None = 0,
    Grid3D,
    Radial,
    Path
};

enum class ArrayBlendOp : uint8_t {
    Union = 0,
    SmoothUnion,
    ChamferUnion,
    Subtract,
    SmoothSubtract
};

struct ArraySpec {
    bool enabled = true;
    ArrayMode mode = ArrayMode::Grid3D;

    // Grid3D (покрывает Horizontal {N,1,1}, Vertical {1,N,1}, 2D и 3D сетку + 1D 3D-векторный шаг)
    std::array<uint32_t, 3> count{3u, 1u, 1u};
    std::array<float, 3> spacing_mm{20.0f, 0.0f, 0.0f};
    bool centered = false;
    bool local_space = true;
    bool vector_step = false; // true -> k-й элемент смещается на k * spacing_mm (по диагонали)

    // Radial (Circular / Spiral)
    uint8_t radial_axis = 2u; // 0=X, 1=Y, 2=Z
    uint32_t radial_count = 6u;
    float radial_radius_mm = 30.0f;
    float radial_start_deg = 0.0f;
    float radial_arc_deg = 360.0f;
    float radial_axial_step_mm = 0.0f;
    bool radial_align_tangent = true;

    // Path (Trajectory)
    uint32_t path_object_id = 0u;
    uint32_t path_op_id = 0u;
    uint32_t path_count = 8u;
    float path_spacing_mm = 0.0f; // >0 -> шаг по длине дуги (ограничен kMaxArrayInstancesPerNode)
    float path_start_u = 0.0f;
    float path_end_u = 1.0f;
    bool path_align_tangent = true;
    float path_twist_deg = 0.0f;
    bool path_closed = false;

    // Blend & step scaling
    ArrayBlendOp blend_op = ArrayBlendOp::Union;
    float blend_k_mm = 0.0f;
    float per_step_scale = 1.0f;

    bool is_active() const noexcept { return enabled && mode != ArrayMode::None; }
};

enum class CurveInterpMode : uint8_t {
    BezierCubic = 0,
    PipePath,
    CatmullRom,
    Polyline
};

enum class TubeSizeMode : uint8_t {
    Variable = 0,
    Uniform,
    LinearTaper
};

enum class TubeSectionKind : uint8_t {
    Circle = 0,
    Ellipse,
    Rhombus,
    NGon,
    Custom2D
};

enum class TubeRibStyle : uint8_t {
    SmoothWave = 0,
    BellowsTrap,
    SharpFin,
    CustomProfile
};

enum class TubeStructMode : uint8_t {
    Solid = 0,
    CoilSpring,
    WireBundle,
    Loft = 3
};

inline constexpr uint32_t kMaxLoftStations = 16u;
inline constexpr uint32_t kMaxLoftVerts = 32u;

struct TubeLoftStation {
    float u = 0.0f;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    float roll_rad = 0.0f;
    float round_v = 0.0f;
    std::vector<std::array<float, 3>> verts; // normalized 2D coords [x, y, fillet_r]
};

enum class TubeFittingKind : uint8_t {
    Collar = 0,
    Flange,
    HexNut,
    FerruleSleeve,
    ThimbleEye,
    Turnbuckle
};

enum class PipeJointKind : uint8_t {
    None = 0,
    SocketBell,
    CouplingCollar,
    ElbowFitting,
    UnionHexNut,
    FlangeBolted,
    TeeStub
};

enum class GearKind : uint8_t {
    SpurHelical = 0,
    InternalRing,
    Rack,
    Herringbone
};

enum class GearProfile : uint8_t {
    Involute = 0,
    Trapezoid
};

struct GearParams {
    uint8_t teeth = 16u;
    GearKind kind = GearKind::SpurHelical;
    GearProfile profile = GearProfile::Involute;
    float pitch_radius_mm = 10.0f;
    float tooth_height_mm = 2.4f;
    float pressure_angle_deg = 20.0f;
    float bevel_mm = 0.25f;
    float helix_angle_deg = 0.0f;
    float bore_radius_mm = 3.0f;
    float tooth_round_norm = 0.12f;
    float add_ratio = 0.4444f;
    float thickness_mm = 5.0f;
    bool has_hub = false;
    float hub_radius_mm = 4.5f;
    float hub_thickness_mm = 8.0f;
    float keyway_width_mm = 0.0f;
    float keyway_depth_mm = 0.0f;
    bool has_web_recess = false;
    float web_inner_r_mm = 4.2f;
    float web_outer_r_mm = 7.4f;
    float web_depth_mm = 1.2f;
    uint8_t lighten_holes = 0u;
    float lighten_hole_r_mm = 1.3f;
    int32_t hub_material = -1;
};

enum class KitbashScalePolicy : uint8_t {
    Free = 0,
    UniformOnly = 1
};

enum class KitbashPivotKind : uint8_t {
    BaseCenter = 0,
    BoundsCenter = 1,
    MountPlane = 2
};

struct KitbashMeta {
    std::string id;
    std::string name;
    std::string category_path;
    std::vector<std::string> tags;
    std::string description;
    float default_scale = 1.0f;
    KitbashScalePolicy scale_policy = KitbashScalePolicy::Free;
    KitbashPivotKind pivot_kind = KitbashPivotKind::BaseCenter;
    std::array<float, 3> mount_axis{0.0f, 0.0f, 1.0f};
    bool is_builtin = false;
};

struct CurvePointNode {
    std::array<float, 3> pos{0.0f, 0.0f, 0.0f};
    float radius_mm = 6.0f;
    bool has_handles = false;
    std::array<float, 3> handle_in{0.0f, 0.0f, 0.0f};
    std::array<float, 3> handle_out{0.0f, 0.0f, 0.0f};
    bool smooth_corner = true;
};

struct TubeProfileParams {
    float taper_start = 1.0f;
    float taper_end = 1.0f;
    float taper_len_start_u = 0.0f;
    float taper_len_end_u = 0.0f;
    float bulge_amp_mm = 0.0f;
    float bulge_pos_u = 0.5f;
    float bulge_width_u = 0.25f;
};

struct TubeCorrugationParams {
    bool enabled = false;
    TubeRibStyle style = TubeRibStyle::BellowsTrap;
    float period_mm = 4.0f;
    float amp_mm = 1.2f;
    float crest_duty = 0.45f;
    bool smooth_joints = true;
    float phase_rad = 0.0f;
};

struct TubeFittingSpec {
    TubeFittingKind kind = TubeFittingKind::Collar;
    float u = 0.0f;
    float width_mm = 6.0f;
    float radius_add_mm = 2.5f;
    float chamfer_mm = 0.6f;
    int32_t material_override = -1;
};

struct CsgOpNode {
    uint32_t id = 0; // уникальный стабильный ID внутри документа
    std::string type = "cube";
    std::string subtype;
    std::string op;      // "", "none", "torus", "revolve"
    std::string mode;    // "", "sub", "union", "intersect", "inset"
    std::string name;

    TransformTrs transform{};
    std::array<uint8_t, 3> rgb{200, 200, 200};
    bool has_rgb = false;
    bool has_paint_cut = false;
    bool paint_cut = false;

    float blend = 0.0f;
    bool has_blend = false;
    bool blend_chamfer = false;
    uint8_t blend_style = 0; // 0=Smooth (default when blend>0), 1=Chamfer, 2=InvertedRound

    float bevel = 0.0f;
    bool has_bevel = false;
    bool bevel_in_mm = false;
    float bevel_pct = 0.0f;
    bool has_bevel_pct = false;
    float round_pct = 0.0f;
    bool has_round_pct = false;
    float round_v = 0.0f;
    bool has_round_v = false;
    bool round_in_mm = false;
    float hole_pct = 0.0f;
    bool has_hole_pct = false;
    float hole_v = 0.0f;
    bool has_hole_v = false;
    bool hole_in_mm = false;
    float cone_pct = 0.0f;
    bool has_cone_pct = false;
    float cone_v = 0.0f;
    bool has_cone_v = false;
    bool cone_in_mm = false;
    bool cone_iso = false; // 45-degree cone slope mode
    float shell_pct = 0.0f;
    bool has_shell_pct = false;
    float shell_v = 0.0f;
    bool has_shell_v = false;
    bool shell_in_mm = false;
    float star_pct = 0.0f;
    bool has_star_pct = false;
    float edge_chamfer_pct = 0.0f;
    bool has_edge_chamfer = false;
    bool edge_chamfer_in_mm = false;
    float top_w_pct = 0.0f;
    bool has_top_w = false;
    float top_v_pct = 0.0f;
    bool has_top_v = false;
    bool jt_curved = false;
    bool has_curved = false;
    float power = 0.0f;
    bool has_power = false;
    int32_t n_sides = 0;
    bool has_n_sides = false;
    uint32_t half_mask = 0; // bitmask: 1=X, 2=Y, 4=Z (local <= 0 clip)
    bool has_half = false;
    int32_t m_flag = 0;
    bool has_m_flag = false;
    uint32_t lm_mask = 0; // local symmetry axes around shape local center (1=X,2=Y,4=Z)
    bool has_lm = false;

    // Wave C: Kaleidoscope, Planar Slice / Crop, and Pure Spray Paint parameters
    uint32_t k_count = 1;  // 1..16 (1 = off)
    uint32_t k_axis = 2;   // 0=X, 1=Y, 2=Z
    bool k_dihedral = false;
    bool slice_enabled = false;
    std::array<float, 3> slice_normal{0.0f, 0.0f, 1.0f};
    float slice_offset = 0.0f;
    bool slice_flip = false;
    float paint_opacity = 0.85f;
    float paint_softness = 0.35f;
    float paint_rough = 0.35f;
    float paint_metal = 0.0f;
    bool has_paint_pbr = false;

    // Вложенная группа ("type": "group", "sub_n": N) и мазок ("type": "stroke")
    uint32_t sub_n_raw = 0;
    bool closed = false;
    bool has_closed = false;
    std::vector<CsgOpNode> children;
    std::vector<StrokeSampleNode> stroke_samples;

    // P-032: Массив, 2D/3D настраиваемые многоточечные трубки и Rhombus/jt
    bool has_array = false;
    ArraySpec array{};

    bool curve_is_3d = true;
    CurveInterpMode curve_mode = CurveInterpMode::BezierCubic;
    float pipe_fillet_mm = 12.0f;
    TubeSizeMode tube_size_mode = TubeSizeMode::Variable;
    TubeSectionKind tube_section = TubeSectionKind::Circle;
    float tube_section_aspect = 1.0f;
    uint8_t tube_section_sides = 6u;
    float tube_section_round = 0.15f;
    float tube_section_wall_mm = 0.0f;
    std::vector<std::array<float, 3>> tube_section_verts;
    std::vector<std::vector<std::array<float, 3>>> tube_section_holes;
    TubeStructMode tube_struct_mode = TubeStructMode::Solid;
    std::vector<std::array<float, 3>> tube_segment_profile;
    float tube_coil_pitch_mm = 8.0f;
    float tube_coil_wire_r_mm = 1.8f;
    bool tube_coil_flat_ends = false;
    uint8_t tube_bundle_count = 7u;
    uint8_t tube_bundle_layout = 1u;
    float tube_bundle_twist_mm = 60.0f;
    float tube_bundle_gap_mm = 0.35f;
    float tube_bundle_sub_twist_mm = -22.0f;
    float tube_bundle_sub_gap_mm = 0.12f;
    std::vector<TubeLoftStation> tube_loft_stations;
    uint8_t tube_cap_start = 0u; // 0=round, 1=flat
    uint8_t tube_cap_end = 0u;
    PipeJointKind pipe_joint_kind = PipeJointKind::None;
    bool pipe_auto_joints = false;
    float pipe_joint_scale = 1.28f;
    int32_t pipe_joint_material = -1;
    GearParams gear{};
    std::vector<CurvePointNode> curve_points;
    TubeProfileParams tube_profile{};
    TubeCorrugationParams tube_corrugation{};
    std::vector<TubeFittingSpec> tube_fittings;

    float rhombus_y_mid = 0.0f; // [-0.92..+0.92] * hy (0 -> symmetric Rhombus; != 0 -> kite/jt)

    // Расширение для конструктора существ (P5.5) и неизвестных полей
    std::string bone_id;
    std::vector<ExtraField> extra_fields;
};

struct GroupDef {
    uint32_t id = 0;
    uint32_t cid = 0;
    std::string name;
    std::vector<CsgOpNode> ops;
    std::string bone_id;
    std::vector<ExtraField> extra_fields;
};

struct ObjectNode {
    uint32_t id = 0;
    uint32_t cid = 0;
    uint32_t parent_id = 0; // 0 = scene root; otherwise id of parent folder ObjectNode
    std::string type = "csg";
    std::string name;
    uint32_t res = 56;
    uint32_t mid = 0;
    uint32_t mid2 = 1;
    bool visible = true;
    bool locked = false;

    bool is_folder() const noexcept { return type == "folder"; }

    TransformTrs transform{};
    bool has_t = false;
    bool has_r = false;
    bool has_s = false;

    bool has_pivot_t = false;
    std::array<float, 3> pivot_t{0.0f, 0.0f, 0.0f};
    bool has_pivot_r = false;
    std::array<float, 9> pivot_r{1.0f, 0.0f, 0.0f,
                                 0.0f, 1.0f, 0.0f,
                                 0.0f, 0.0f, 1.0f};

    bool has_array = false;
    ArraySpec array{};

    KitbashScalePolicy scale_policy = KitbashScalePolicy::Free;
    KitbashPivotKind pivot_kind = KitbashPivotKind::BaseCenter;

    std::string bone_id;
    std::vector<ExtraField> extra_fields;
};

struct SceneDocument {
    std::string meta_version = "730";
    bool z_up_coords = true; // MagicaCSG .mcsg uses Z-up; converted to Engine Y-up on compile.
    std::vector<ExtraField> meta_fields;
    std::vector<ExtraField> render_fields;
    std::vector<std::string> asset_raw_entries;
    std::vector<ExtraField> extra_root_sections;

    std::vector<MaterialDef> materials;
    std::vector<GroupDef> groups;
    std::vector<ObjectNode> objects;

    bool has_palette = false;
    std::array<std::array<uint8_t, 3>, 256> palette{};

    // Конструктор существ pose-lab-ragdoll (P5.5)
    bool has_rig = false;
    rig::CreatureSpec rig{};

    // P-036: Встроенные метаданные китбаш-ассета в .sdfdoc
    bool has_kitbash_meta = false;
    KitbashMeta kitbash_meta{};

    // Monotonic ID allocator for stable UI/History references
    uint32_t next_node_id = 1;

    uint32_t allocate_id() noexcept { return next_node_id++; }
};

bool validate_scene_document(const SceneDocument& doc, std::string* out_error = nullptr);
void scale_bpoly_extra_fields(CsgOpNode& op, float sx, float sy);
void bake_scale_op_tree(CsgOpNode& op, float k);
SceneDocument make_default_studio_document();
SceneDocument make_blank_studio_document();

ObjectNode* find_object(SceneDocument& doc, uint32_t object_id) noexcept;
const ObjectNode* find_object(const SceneDocument& doc, uint32_t object_id) noexcept;
GroupDef* find_group_by_cid(SceneDocument& doc, uint32_t cid) noexcept;
const GroupDef* find_group_by_cid(const SceneDocument& doc, uint32_t cid) noexcept;
CsgOpNode* find_op_recursive(std::vector<CsgOpNode>& ops, uint32_t op_id) noexcept;
const CsgOpNode* find_op_recursive(const std::vector<CsgOpNode>& ops, uint32_t op_id) noexcept;
uint32_t count_cid_users(const SceneDocument& doc, uint32_t cid) noexcept;

const char* default_object_prefix_for_primitive(const std::string& prim_type) noexcept;
std::string make_unique_numbered_object_name(const SceneDocument& doc, const std::string& base_prefix);
bool duplicate_object_instance(SceneDocument& doc, uint32_t object_id, uint32_t* out_new_obj_id = nullptr);
bool make_object_unique(SceneDocument& doc, uint32_t object_id, uint32_t* out_new_cid = nullptr);
CsgOpNode make_basic_op(SceneDocument& doc, const std::string& prim_type, const std::string& mode = "");
uint32_t add_object_with_primitive(SceneDocument& doc,
                                   const std::string& obj_name,
                                   const std::string& prim_type,
                                   uint32_t* out_op_id = nullptr);
uint32_t add_op_to_group(SceneDocument& doc,
                         GroupDef& grp,
                         const std::string& prim_type,
                         const std::string& mode = "");
bool delete_object(SceneDocument& doc, uint32_t object_id);
bool move_object(SceneDocument& doc, uint32_t object_id, int delta);
bool delete_op_in_group(GroupDef& grp, uint32_t op_id);
bool move_op_in_group(GroupDef& grp, uint32_t op_id, int delta);
bool duplicate_op_in_group(SceneDocument& doc, GroupDef& grp, uint32_t op_id, uint32_t* out_new_op_id = nullptr);
void reallocate_op_ids(SceneDocument& doc, CsgOpNode& op);
uint32_t allocate_unique_cid(const SceneDocument& doc);
bool insert_op_after_in_group(GroupDef& grp, uint32_t after_op_id, CsgOpNode op);

// P-032: Единая генерация полилиний кривых, пресетов трубок, парсинга .mcsg, Array и Bake Array
bool is_curve_op_type(std::string_view type) noexcept;
bool populate_curve_points_from_extra_fields(CsgOpNode& op);
float eval_tube_radius_at_u(const CsgOpNode& op, double u, float base_var_r) noexcept;
void apply_tube_preset(CsgOpNode& op, int preset_id);
void apply_tube_section_preset(CsgOpNode& op, int section_preset_id);
void apply_tube_segment_preset(CsgOpNode& op, int segment_preset_id);
bool evaluate_curve_polyline_for_op(const CsgOpNode& op,
                                    std::vector<std::array<float, 3>>& out_pts,
                                    std::vector<float>& out_radii,
                                    bool& out_closed,
                                    uint32_t subdivisions_per_span = 12u);

struct EvaluatedTubeWorldFrame {
    std::array<float, 3> pos_world{0.0f, 0.0f, 0.0f};
    std::array<float, 3> tangent_world{0.0f, 0.0f, 1.0f};
    std::array<float, 3> normal_world{1.0f, 0.0f, 0.0f};
    std::array<float, 3> binormal_world{0.0f, 1.0f, 0.0f};
    float radius_mm = 2.0f;
    float u = 0.0f;
    bool valid = false;
};

void ensure_default_loft_stations(CsgOpNode& op);
void normalize_loft_stations(CsgOpNode& op, int32_t* track_station_idx = nullptr);
TubeLoftStation interpolate_loft_station_at_u(const CsgOpNode& op, float u);
int32_t insert_loft_station_sorted(CsgOpNode& op, float u);
bool sample_tube_spine_world(const SceneDocument& doc,
                             uint32_t object_id,
                             const CsgOpNode& op,
                             uint32_t subdivisions_per_span,
                             std::vector<EvaluatedTubeWorldFrame>& out_frames) noexcept;
bool evaluate_tube_loft_station_world_frame(const SceneDocument& doc,
                                            uint32_t object_id,
                                            const CsgOpNode& op,
                                            float u,
                                            float roll_rad,
                                            EvaluatedTubeWorldFrame& out_frame) noexcept;

std::vector<TransformTrs> generate_array_object_transforms(const SceneDocument& doc,
                                                           uint32_t object_id,
                                                           std::string* out_diag = nullptr);

std::vector<TransformTrs> generate_array_op_transforms(const SceneDocument& doc,
                                                       uint32_t owner_object_id,
                                                       uint32_t owner_op_id,
                                                       const TransformTrs& base_op_tr,
                                                       const ArraySpec& spec,
                                                       std::string* out_diag = nullptr);

bool bake_object_array(SceneDocument& doc,
                       uint32_t object_id,
                       bool unique_groups,
                       std::vector<uint32_t>* out_new_obj_ids = nullptr);

bool bake_op_array(SceneDocument& doc,
                   GroupDef& grp,
                   uint32_t owner_object_id,
                   uint32_t op_id,
                   std::vector<uint32_t>* out_new_op_ids = nullptr);
uint32_t add_stroke_op_to_object(SceneDocument& doc,
                                 uint32_t preferred_obj_id,
                                 const std::string& mode,
                                 float blend_k,
                                 bool chamfer,
                                 const std::vector<StrokeSampleNode>& world_yup_samples,
                                 uint32_t* out_obj_id = nullptr,
                                 bool has_rgb = false,
                                 std::array<uint8_t, 3> rgb = {200, 200, 200});

uint32_t add_paint_op_to_object(SceneDocument& doc,
                                uint32_t preferred_obj_id,
                                std::array<uint8_t, 3> rgb,
                                float opacity,
                                float softness,
                                float rough,
                                float metal,
                                bool affect_pbr,
                                const std::vector<StrokeSampleNode>& world_yup_samples,
                                uint32_t* out_obj_id = nullptr);

// P-043: Единый источник истины для иерархии папок, пивотов и мульти-выделения
struct ResolvedObjectInfo {
    uint32_t id = 0;
    uint32_t parent_id = 0;
    uint32_t depth = 0;
    bool is_folder = false;
    bool eff_visible = true;
    bool eff_locked = false;
    bool had_nonuniform_parent_warning = false;
    TransformTrs world_trs{};
    TransformTrs parent_world_trs{};
};

using ObjectHierarchyTable = std::vector<ResolvedObjectInfo>;

ObjectHierarchyTable resolve_object_hierarchy(const SceneDocument& doc);
const ResolvedObjectInfo* find_resolved_object(const ObjectHierarchyTable& tbl, uint32_t object_id) noexcept;
TransformTrs compose_transform_trs(const TransformTrs& parent_w,
                                   const TransformTrs& child_local,
                                   bool* out_nonuniform_warning = nullptr) noexcept;
TransformTrs world_to_parent_local_transform(const TransformTrs& parent_w,
                                             const TransformTrs& world_trs) noexcept;
TransformTrs effective_object_world_transform(const SceneDocument& doc, uint32_t object_id) noexcept;
bool world_to_object_local_point(const SceneDocument& doc,
                                 uint32_t object_id,
                                 const std::array<float, 3>& world_yup,
                                 std::array<float, 3>& out_local,
                                 std::array<double, 3>* out_scale = nullptr) noexcept;
bool object_local_to_world_point(const SceneDocument& doc,
                                 uint32_t object_id,
                                 const std::array<float, 3>& local_pos,
                                 std::array<float, 3>& out_world_yup) noexcept;

bool is_object_ancestor(const SceneDocument& doc, uint32_t maybe_ancestor_id, uint32_t node_id) noexcept;
std::vector<uint32_t> collect_object_subtree_ids(const SceneDocument& doc, uint32_t root_id);
std::vector<uint32_t> filter_object_selection_roots(const SceneDocument& doc,
                                                    const std::vector<uint32_t>& selected_ids);
std::vector<uint32_t> filter_op_selection_roots(const std::vector<CsgOpNode>& ops,
                                                const std::vector<uint32_t>& selected_op_ids);
std::vector<uint32_t> filter_op_selection_roots(const GroupDef& grp,
                                                const std::vector<uint32_t>& selected_op_ids);

struct SelectionState;
void normalize_selection(const SceneDocument& doc, SelectionState& sel);

uint32_t count_non_folder_objects(const SceneDocument& doc) noexcept;
uint32_t count_geometry_ops_in_group(const GroupDef& grp) noexcept;
uint32_t add_folder_object(SceneDocument& doc, const std::string& name = "", uint32_t parent_id = 0);
uint32_t group_objects_into_folder(SceneDocument& doc,
                                   const std::vector<uint32_t>& object_ids,
                                   const std::string& name = "",
                                   bool center_pivot = true);
bool reparent_object(SceneDocument& doc,
                     uint32_t object_id,
                     uint32_t new_parent_id,
                     bool preserve_world_transform = true);
bool reorder_object_relative(SceneDocument& doc,
                             uint32_t drag_id,
                             uint32_t target_id,
                             int placement, // -1 before target, 0 inside target folder, +1 after target
                             bool preserve_world_transform = true);
bool ungroup_folder(SceneDocument& doc,
                    uint32_t folder_id,
                    std::vector<uint32_t>* out_lifted_ids = nullptr);
bool move_folder_pivot_preserving_children(SceneDocument& doc,
                                           uint32_t folder_id,
                                           const TransformTrs& new_folder_world_trs);
bool duplicate_object_subtree(SceneDocument& doc,
                              uint32_t root_id,
                              bool unique_groups,
                              uint32_t* out_new_root_id = nullptr);

// P-043: CSG Stack Pass-through Folder vs CSG Scope Group helpers
bool is_csg_scope_group(const CsgOpNode& op) noexcept;
bool is_op_ancestor_in_tree(const std::vector<CsgOpNode>& ops,
                            uint32_t maybe_ancestor_id,
                            uint32_t target_id) noexcept;
uint32_t count_enclosing_csg_scope_depth(const GroupDef& grp, uint32_t target_op_id) noexcept;
uint32_t max_subtree_csg_scope_depth(const CsgOpNode& op) noexcept;
uint32_t add_csg_folder_to_group(SceneDocument& doc,
                                 GroupDef& grp,
                                 uint32_t after_or_parent_id = 0,
                                 const std::string& name = "Folder",
                                 const std::string& mode = "",
                                 float blend_mm = 0.0f);
bool wrap_ops_in_csg_group(SceneDocument& doc,
                           GroupDef& grp,
                           const std::vector<uint32_t>& op_ids,
                           const std::string& name = "",
                           const std::string& mode = "",
                           float blend_mm = 0.0f,
                           uint32_t* out_grp_id = nullptr);
bool ungroup_csg_group(GroupDef& grp,
                       uint32_t group_op_id,
                       std::vector<uint32_t>* out_lifted_ids = nullptr);
bool move_op_relative_tree(GroupDef& grp,
                           uint32_t drag_id,
                           uint32_t target_id,
                           int placement);

} // namespace sdf_studio::doc
