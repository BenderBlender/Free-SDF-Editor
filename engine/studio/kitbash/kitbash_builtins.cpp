#include "kitbash_library.h"

#include <cmath>

namespace sdf_studio::kitbash {
namespace {

doc::MaterialDef make_mat(std::string name, float metal, float rough,
                          std::array<float, 3> rgb, float emit = 0.0f,
                          float ior = 1.5f, uint32_t shader = 0u, uint32_t mflags = 1u) {
    doc::MaterialDef m{};
    m.name = std::move(name);
    m.metal = metal;
    m.rough = rough;
    m.emit = emit;
    m.ior = ior;
    m.shader_type = shader;
    m.flags = mflags;
    m.albedo_rgb = rgb;
    m.albedo_override = 1.0f;
    return m;
}

std::array<uint8_t, 3> to_rgb8(std::array<float, 3> c) {
    return {
        static_cast<uint8_t>(std::clamp(c[0] * 255.0f, 0.0f, 255.0f)),
        static_cast<uint8_t>(std::clamp(c[1] * 255.0f, 0.0f, 255.0f)),
        static_cast<uint8_t>(std::clamp(c[2] * 255.0f, 0.0f, 255.0f)),
    };
}

doc::CsgOpNode make_prim_op(doc::SceneDocument& d, const std::string& type, const std::string& name,
                            std::array<float, 3> t, std::array<float, 3> s,
                            std::array<uint8_t, 3> rgb, const std::string& mode = "",
                            int mtl_slot = -1) {
    doc::CsgOpNode op = doc::make_basic_op(d, type, mode);
    op.name = name;
    op.transform.t = t;
    op.transform.s = s;
    op.rgb = rgb;
    op.has_rgb = true;
    if (mtl_slot >= 0) {
        op.extra_fields.push_back({"mtl", std::to_string(mtl_slot), false});
    }
    return op;
}

void push_kit_asset(std::vector<KitbashAsset>& out,
                    std::string id,
                    std::string name,
                    std::string cat,
                    std::string desc,
                    std::vector<std::string> tags,
                    doc::KitbashScalePolicy sp,
                    doc::KitbashPivotKind pk,
                    std::vector<doc::MaterialDef> mats,
                    uint32_t mid,
                    uint32_t mid2,
                    const std::function<void(doc::SceneDocument&, std::vector<doc::CsgOpNode>&)>& build_ops) {
    doc::SceneDocument d = doc::make_blank_studio_document();
    d.z_up_coords = true;
    d.objects.clear();
    d.groups.clear();
    d.materials = std::move(mats);
    if (d.materials.empty()) d.materials.resize(1);

    doc::GroupDef g{};
    g.id = d.allocate_id();
    g.cid = 0u;
    g.name = name + "_grp";
    build_ops(d, g.ops);

    doc::ObjectNode o{};
    o.id = d.allocate_id();
    o.cid = 0u;
    o.type = "csg";
    o.name = name;
    o.res = 96u;
    o.mid = mid;
    o.mid2 = mid2;
    o.scale_policy = sp;
    o.pivot_kind = pk;

    d.has_kitbash_meta = true;
    d.kitbash_meta.id = std::move(id);
    d.kitbash_meta.name = std::move(name);
    d.kitbash_meta.category_path = std::move(cat);
    d.kitbash_meta.description = std::move(desc);
    d.kitbash_meta.tags = std::move(tags);
    d.kitbash_meta.default_scale = 1.0f;
    d.kitbash_meta.scale_policy = sp;
    d.kitbash_meta.pivot_kind = pk;
    d.kitbash_meta.mount_axis = {0.0f, 0.0f, 1.0f};
    d.kitbash_meta.is_builtin = true;

    d.groups.push_back(std::move(g));
    d.objects.push_back(std::move(o));

    KitbashAsset a{};
    a.meta = d.kitbash_meta;
    a.asset_doc = std::move(d);
    a.doc_loaded = true;
    out.push_back(std::move(a));
}

} // namespace

void build_builtin_kitbash_assets(std::vector<KitbashAsset>& out_assets) {
    const doc::MaterialDef m_steel = make_mat("MachinedSteel", 0.94f, 0.24f, {0.72f, 0.74f, 0.78f});
    const doc::MaterialDef m_chrome = make_mat("PolishedChrome", 1.0f, 0.08f, {0.90f, 0.92f, 0.95f});
    const doc::MaterialDef m_dark = make_mat("GunmetalSteel", 0.88f, 0.36f, {0.20f, 0.22f, 0.25f});
    const doc::MaterialDef m_brass = make_mat("MachinedBrass", 0.95f, 0.22f, {0.86f, 0.66f, 0.26f});
    const doc::MaterialDef m_alu = make_mat("CastAluminum", 0.82f, 0.40f, {0.64f, 0.67f, 0.70f});
    const doc::MaterialDef m_blue = make_mat("AnodizedBlue", 0.86f, 0.28f, {0.18f, 0.48f, 0.86f});
    const doc::MaterialDef m_rubber = make_mat("IndustrialRubber", 0.04f, 0.72f, {0.14f, 0.15f, 0.17f});
    const doc::MaterialDef m_armor = make_mat("OliveArmor", 0.22f, 0.42f, {0.32f, 0.38f, 0.28f});
    const doc::MaterialDef m_orange = make_mat("SafetyOrange", 0.15f, 0.34f, {0.92f, 0.36f, 0.10f});
    const doc::MaterialDef m_glass = make_mat("OpticalGlass", 0.0f, 0.04f, {0.75f, 0.92f, 0.98f}, 0.0f, 1.52f, 3u, 1u);
    const doc::MaterialDef m_led = make_mat("CyanLED", 0.0f, 0.15f, {0.15f, 0.92f, 1.0f}, 4.5f, 1.5f, 4u, 1u);

    const auto rgb_steel = to_rgb8(m_steel.albedo_rgb);
    const auto rgb_chrome = to_rgb8(m_chrome.albedo_rgb);
    const auto rgb_dark = to_rgb8(m_dark.albedo_rgb);
    const auto rgb_brass = to_rgb8(m_brass.albedo_rgb);
    const auto rgb_alu = to_rgb8(m_alu.albedo_rgb);
    const auto rgb_blue = to_rgb8(m_blue.albedo_rgb);
    const auto rgb_rubber = to_rgb8(m_rubber.albedo_rgb);
    const auto rgb_armor = to_rgb8(m_armor.albedo_rgb);
    const auto rgb_orange = to_rgb8(m_orange.albedo_rgb);
    const auto rgb_glass = to_rgb8(m_glass.albedo_rgb);
    const auto rgb_led = to_rgb8(m_led.albedo_rgb);

    // =========================================================================
    // I. МЕХАНИКА -> ФУРНИТУРА (Hardware / Fasteners & Wire Ropes)
    // =========================================================================
    push_kit_asset(out_assets, "kb_hex_bolt_m8", "Болт М8 (Шестигранный)", "Механика/Фурнитура",
        "Шестигранный болт DIN 933 с пресс-шайбой и резьбовой нарезкой", {"bolt", "hex", "m8", "болт"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BaseCenter, {m_steel, m_dark}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            ops.push_back(make_prim_op(d, "hex_prism", "Head", {0, 0, 2.8f}, {6.4f, 6.4f, 2.8f}, rgb_steel));
            auto flange = make_prim_op(d, "cylinder", "FlangeWasher", {0, 0, 0.6f}, {7.8f, 7.8f, 0.6f}, rgb_steel);
            flange.has_bevel = true; flange.bevel_in_mm = true; flange.bevel = 0.25f;
            ops.push_back(flange);
            auto shank = make_prim_op(d, "cylinder", "Shank", {0, 0, -6.5f}, {4.0f, 4.0f, 6.5f}, rgb_steel);
            shank.has_bevel = true; shank.bevel_in_mm = true; shank.bevel = 0.45f;
            ops.push_back(shank);
            auto thr = make_prim_op(d, "tube", "Threads", {0, 0, 0}, {4, 4, 4}, rgb_dark, "union", 1);
            thr.curve_points = {{{0,0,-2.0f}, 4.15f, false, {}, {}, true}, {{0,0,-12.2f}, 4.15f, false, {}, {}, true}};
            thr.tube_size_mode = doc::TubeSizeMode::Uniform;
            thr.tube_corrugation.enabled = true;
            thr.tube_corrugation.style = doc::TubeRibStyle::SharpFin;
            thr.tube_corrugation.period_mm = 1.25f;
            thr.tube_corrugation.amp_mm = 0.35f;
            ops.push_back(thr);
        });

    push_kit_asset(out_assets, "kb_socket_cap_m6", "Винт DIN 912 (под шестигр.)", "Механика/Фурнитура",
        "Цилиндрический винт с внутренним шестигранником и фаской", {"screw", "socket", "din912", "винт"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BaseCenter, {m_dark, m_chrome}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto head = make_prim_op(d, "cylinder", "CylHead", {0, 0, 3.0f}, {5.0f, 5.0f, 3.0f}, rgb_dark);
            head.has_bevel = true; head.bevel_in_mm = true; head.bevel = 0.45f;
            ops.push_back(head);
            ops.push_back(make_prim_op(d, "hex_prism", "HexDrive", {0, 0, 4.4f}, {2.5f, 2.5f, 1.8f}, rgb_dark, "sub"));
            auto stem = make_prim_op(d, "cylinder", "Stem", {0, 0, -6.0f}, {3.0f, 3.0f, 6.0f}, rgb_chrome, "union", 1);
            stem.has_bevel = true; stem.bevel_in_mm = true; stem.bevel = 0.35f;
            ops.push_back(stem);
        });

    push_kit_asset(out_assets, "kb_hex_nut_m8", "Гайка шестигранная М8", "Механика/Фурнитура",
        "Шестигранная гайка со снятой фаской и сквозным отверстием", {"nut", "hex", "гайка"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BaseCenter, {m_steel}, 0u, 0u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto nut = make_prim_op(d, "hex_prism", "HexBody", {0, 0, 3.2f}, {6.5f, 6.5f, 3.2f}, rgb_steel);
            nut.has_hole_pct = true; nut.hole_in_mm = true; nut.hole_v = 3.8f;
            nut.has_bevel = true; nut.bevel_in_mm = true; nut.bevel = 0.35f;
            ops.push_back(nut);
            auto collar = make_prim_op(d, "cylinder", "SeatCollar", {0, 0, 3.2f}, {6.4f, 6.4f, 3.22f}, rgb_steel, "union");
            collar.has_hole_pct = true; collar.hole_in_mm = true; collar.hole_v = 3.8f;
            collar.has_bevel = true; collar.bevel_in_mm = true; collar.bevel = 0.9f;
            ops.push_back(collar);
        });

    push_kit_asset(out_assets, "kb_washer_lock", "Шайба + Гровер", "Механика/Фурнитура",
        "Опорная плоская шайба и пружинный разрезной гровер", {"washer", "grover", "шайба"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BaseCenter, {m_steel, m_dark}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto flat = make_prim_op(d, "cylinder", "FlatWasher", {0, 0, 0.9f}, {9.0f, 9.0f, 0.9f}, rgb_steel);
            flat.has_hole_pct = true; flat.hole_in_mm = true; flat.hole_v = 4.3f;
            flat.has_bevel = true; flat.bevel_in_mm = true; flat.bevel = 0.25f;
            ops.push_back(flat);
            auto grover = make_prim_op(d, "cylinder", "LockWasher", {0, 0, 2.7f}, {7.2f, 7.2f, 0.9f}, rgb_dark, "union", 1);
            grover.has_hole_pct = true; grover.hole_in_mm = true; grover.hole_v = 4.3f;
            grover.has_bevel = true; grover.bevel_in_mm = true; grover.bevel = 0.25f;
            ops.push_back(grover);
            ops.push_back(make_prim_op(d, "cube", "SplitCut", {5.8f, 0.0f, 2.7f}, {2.6f, 0.7f, 1.2f}, rgb_dark, "sub"));
        });

    push_kit_asset(out_assets, "kb_dome_rivet", "Заклёпка купольная", "Механика/Фурнитура",
        "Силовая заклёпка с полусферической головкой и обжимным кольцом", {"rivet", "заклёпка"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BaseCenter, {m_alu}, 0u, 0u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto dome = make_prim_op(d, "sphere", "DomeHead", {0, 0, 0.0f}, {4.5f, 4.5f, 4.5f}, rgb_alu);
            dome.has_half = true; dome.half_mask = 4u; // upper Z>=0? wait half=4 leaves <=0, invert Z or rotate
            dome.transform.r = {1,0,0, 0,-1,0, 0,0,-1};
            ops.push_back(dome);
            auto base = make_prim_op(d, "cylinder", "FlangeBase", {0, 0, 0.4f}, {4.7f, 4.7f, 0.4f}, rgb_alu);
            base.has_bevel = true; base.bevel_in_mm = true; base.bevel = 0.2f;
            ops.push_back(base);
            ops.push_back(make_prim_op(d, "cylinder", "TailPin", {0, 0, -4.0f}, {2.2f, 2.2f, 4.0f}, rgb_alu));
        });

    push_kit_asset(out_assets, "kb_steel_rope_7x7", "Трос стальной 7x7 + коуш", "Механика/Фурнитура",
        "49-жильный стальной канат двойной свивки с гильзой, талрепом и коушем", {"rope", "cable", "7x7", "трос"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BoundsCenter, {m_steel, m_brass}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto rope = make_prim_op(d, "tube", "SteelWireRope7x7", {0, 0, 0}, {20, 20, 20}, rgb_steel);
            rope.curve_is_3d = true;
            rope.curve_mode = doc::CurveInterpMode::BezierCubic;
            rope.curve_points = {
                {{-22.0f, 0.0f, 0.0f}, 2.4f, false, {}, {}, true},
                {{-7.0f,  5.0f, 2.0f}, 2.4f, false, {}, {}, true},
                {{ 7.0f, -5.0f, 2.0f}, 2.4f, false, {}, {}, true},
                {{ 22.0f, 0.0f, 0.0f}, 2.4f, false, {}, {}, true},
            };
            doc::apply_tube_preset(rope, 10);
            for (auto& tf : rope.tube_fittings) tf.material_override = 1;
            ops.push_back(rope);
        });
    out_assets.back().asset_doc.objects[0].res = 128u;

    // =========================================================================
    // II. МЕХАНИКА -> ШЕСТЕРНИ (Parametric Analytical O(1) Gears)
    // =========================================================================
    push_kit_asset(out_assets, "kb_gear_spur_z18", "Шестерня прямозубая Z18", "Механика/Шестерни",
        "Эвольвентная шестерня со ступицей, шпоночным пазом и облегчающими окнами", {"gear", "spur", "шестерня"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BaseCenter, {m_steel, m_brass}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto g = make_prim_op(d, "gear", "SpurGearZ18", {0, 0, 3.0f}, {12.0f, 12.0f, 6.0f}, rgb_steel);
            g.gear.teeth = 18u; g.gear.kind = doc::GearKind::SpurHelical; g.gear.pitch_radius_mm = 12.0f;
            g.gear.tooth_height_mm = 2.6f; g.gear.thickness_mm = 6.0f; g.gear.bore_radius_mm = 3.0f;
            g.gear.bevel_mm = 0.25f; g.gear.has_hub = true; g.gear.hub_radius_mm = 5.2f; g.gear.hub_thickness_mm = 9.0f;
            g.gear.keyway_width_mm = 1.4f; g.gear.keyway_depth_mm = 1.0f;
            g.gear.has_web_recess = true; g.gear.web_inner_r_mm = 5.5f; g.gear.web_outer_r_mm = 9.0f; g.gear.web_depth_mm = 1.3f;
            g.gear.lighten_holes = 6u; g.gear.lighten_hole_r_mm = 1.25f; g.gear.hub_material = 1;
            ops.push_back(g);
        });

    push_kit_asset(out_assets, "kb_gear_helical_z24", "Косозубая шестерня Z24", "Механика/Шестерни",
        "Косозубая бронзовая шестерня с углом наклона 22 град и облегчением диска", {"gear", "helical", "косозубая"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BaseCenter, {m_brass, m_steel}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto g = make_prim_op(d, "gear", "HelicalGearZ24", {0, 0, 3.5f}, {14.0f, 14.0f, 7.0f}, rgb_brass);
            g.gear.teeth = 24u; g.gear.pitch_radius_mm = 14.0f; g.gear.tooth_height_mm = 2.3f;
            g.gear.thickness_mm = 7.0f; g.gear.helix_angle_deg = 22.0f; g.gear.bore_radius_mm = 3.5f;
            g.gear.bevel_mm = 0.25f; g.gear.has_hub = true; g.gear.hub_radius_mm = 5.8f; g.gear.hub_thickness_mm = 9.5f;
            g.gear.has_web_recess = true; g.gear.web_inner_r_mm = 6.2f; g.gear.web_outer_r_mm = 10.6f; g.gear.web_depth_mm = 1.5f;
            g.gear.hub_material = 1;
            ops.push_back(g);
        });

    push_kit_asset(out_assets, "kb_gear_herringbone_z20", "Шевронная шестерня Z20", "Механика/Шестерни",
        "Силовая шевронная шестерня с V-образным зубом без осевой нагрузки", {"gear", "herringbone", "шеврон"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BaseCenter, {m_dark, m_chrome}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto g = make_prim_op(d, "gear", "HerringboneZ20", {0, 0, 4.5f}, {13.0f, 13.0f, 9.0f}, rgb_dark);
            g.gear.teeth = 20u; g.gear.kind = doc::GearKind::Herringbone; g.gear.pitch_radius_mm = 13.0f;
            g.gear.tooth_height_mm = 2.6f; g.gear.thickness_mm = 9.0f; g.gear.helix_angle_deg = 24.0f;
            g.gear.bore_radius_mm = 3.2f; g.gear.bevel_mm = 0.28f;
            g.gear.has_hub = true; g.gear.hub_radius_mm = 5.4f; g.gear.hub_thickness_mm = 11.0f;
            g.gear.keyway_width_mm = 1.5f; g.gear.keyway_depth_mm = 1.1f; g.gear.hub_material = 1;
            ops.push_back(g);
        });

    push_kit_asset(out_assets, "kb_gear_internal_z32", "Внутренний венец Z32", "Механика/Шестерни",
        "Эпицикл планетарного редуктора с внутренними зубьями и внешним ободом", {"gear", "ring", "planetary", "венец"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BaseCenter, {m_steel, m_dark}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto g = make_prim_op(d, "gear", "RingGearZ32", {0, 0, 3.5f}, {18.0f, 18.0f, 7.0f}, rgb_steel);
            g.gear.teeth = 32u; g.gear.kind = doc::GearKind::InternalRing; g.gear.pitch_radius_mm = 15.0f;
            g.gear.tooth_height_mm = 2.2f; g.gear.thickness_mm = 7.0f; g.gear.bore_radius_mm = 19.5f;
            g.gear.bevel_mm = 0.30f;
            ops.push_back(g);
            for (int i = 0; i < 4; ++i) {
                const float a = float(i) * 1.5707963f;
                auto ear = make_prim_op(d, "cylinder", "MountEar", {20.2f * std::cos(a), 20.2f * std::sin(a), 3.5f}, {3.0f, 3.0f, 3.5f}, rgb_dark, "union", 1);
                ear.has_hole_pct = true; ear.hole_in_mm = true; ear.hole_v = 1.4f;
                ear.has_bevel = true; ear.bevel_in_mm = true; ear.bevel = 0.25f;
                ops.push_back(ear);
            }
        });

    push_kit_asset(out_assets, "kb_gear_rack_z12", "Зубчатая рейка Z12", "Механика/Шестерни",
        "Линейная зубчатая рейка с крепёжными отверстиями в основании", {"gear", "rack", "рейка"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BoundsCenter, {m_steel}, 0u, 0u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto g = make_prim_op(d, "gear", "LinearRackZ12", {0, 0, 0}, {4.0f, 8.0f, 6.0f}, rgb_steel);
            g.gear.teeth = 12u; g.gear.kind = doc::GearKind::Rack; g.gear.profile = doc::GearProfile::Trapezoid;
            g.gear.pitch_radius_mm = 3.8f; g.gear.tooth_height_mm = 2.4f; g.gear.bore_radius_mm = 3.8f;
            g.gear.thickness_mm = 6.0f; g.gear.bevel_mm = 0.25f;
            ops.push_back(g);
            auto h0 = make_prim_op(d, "cylinder", "BoltHoleL", {-18.0f, -3.0f, 0.0f}, {1.5f, 1.5f, 4.0f}, rgb_steel, "sub");
            ops.push_back(h0);
            auto h1 = make_prim_op(d, "cylinder", "BoltHoleR", {18.0f, -3.0f, 0.0f}, {1.5f, 1.5f, 4.0f}, rgb_steel, "sub");
            ops.push_back(h1);
        });

    push_kit_asset(out_assets, "kb_gear_compound", "Шестерня двойная Z14/Z26", "Механика/Шестерни",
        "Двухвенцовый блок шестерён для компактного редуктора", {"gear", "compound", "редуктор"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BaseCenter, {m_steel, m_brass}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto g1 = make_prim_op(d, "gear", "BigGearZ26", {0, 0, 2.5f}, {15.0f, 15.0f, 5.0f}, rgb_steel);
            g1.gear.teeth = 26u; g1.gear.pitch_radius_mm = 15.0f; g1.gear.tooth_height_mm = 2.4f;
            g1.gear.thickness_mm = 5.0f; g1.gear.bore_radius_mm = 3.2f; g1.gear.bevel_mm = 0.25f;
            ops.push_back(g1);
            auto g2 = make_prim_op(d, "gear", "PinionZ14", {0, 0, 7.2f}, {8.5f, 8.5f, 5.0f}, rgb_brass, "union", 1);
            g2.gear.teeth = 14u; g2.gear.pitch_radius_mm = 8.5f; g2.gear.tooth_height_mm = 2.3f;
            g2.gear.thickness_mm = 5.0f; g2.gear.bore_radius_mm = 3.2f; g2.gear.bevel_mm = 0.25f;
            ops.push_back(g2);
        });

    // =========================================================================
    // III. МЕХАНИКА -> ПОДШИПНИКИ (Bearings)
    // =========================================================================
    push_kit_asset(out_assets, "kb_ball_bearing_6204", "Шарикоподшипник 6204", "Механика/Подшипники",
        "Радиальный шарикоподшипник с фасками обойм, 8 шариками и латунным сепаратором", {"bearing", "ball", "подшипник"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BaseCenter, {m_chrome, m_brass}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            const float zc = 3.5f;
            auto outer = make_prim_op(d, "cylinder", "OuterRace", {0, 0, zc}, {14.0f, 14.0f, 3.5f}, rgb_chrome);
            outer.has_hole_pct = true; outer.hole_in_mm = true; outer.hole_v = 11.4f;
            outer.has_bevel = true; outer.bevel_in_mm = true; outer.bevel = 0.45f;
            ops.push_back(outer);
            auto inner = make_prim_op(d, "cylinder", "InnerRace", {0, 0, zc}, {7.4f, 7.4f, 3.5f}, rgb_chrome);
            inner.has_hole_pct = true; inner.hole_in_mm = true; inner.hole_v = 4.6f;
            inner.has_bevel = true; inner.bevel_in_mm = true; inner.bevel = 0.45f;
            ops.push_back(inner);
            auto ball = make_prim_op(d, "sphere", "BearingBall", {0, 0, zc}, {2.4f, 2.4f, 2.4f}, rgb_chrome);
            ball.has_array = true;
            ball.array.mode = doc::ArrayMode::Radial;
            ball.array.radial_axis = 2u; ball.array.radial_count = 8u; ball.array.radial_radius_mm = 9.4f;
            ops.push_back(ball);
            auto cage = make_prim_op(d, "torus", "BrassCage", {0, 0, zc}, {9.4f, 9.4f, 0.85f}, rgb_brass, "union", 1);
            ops.push_back(cage);
        });

    push_kit_asset(out_assets, "kb_roller_bearing", "Роликоподшипник игольчатый", "Механика/Подшипники",
        "Радиальный подшипник с 12 цилиндрическими роликами", {"bearing", "roller", "роликоподшипник"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BaseCenter, {m_chrome, m_dark}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            const float zc = 4.0f;
            auto outer = make_prim_op(d, "cylinder", "OuterRing", {0, 0, zc}, {14.5f, 14.5f, 4.0f}, rgb_dark, "union", 1);
            outer.has_hole_pct = true; outer.hole_in_mm = true; outer.hole_v = 11.8f;
            outer.has_bevel = true; outer.bevel_in_mm = true; outer.bevel = 0.4f;
            ops.push_back(outer);
            auto inner = make_prim_op(d, "cylinder", "InnerRing", {0, 0, zc}, {7.8f, 7.8f, 4.0f}, rgb_dark, "union", 1);
            inner.has_hole_pct = true; inner.hole_in_mm = true; inner.hole_v = 5.0f;
            inner.has_bevel = true; inner.bevel_in_mm = true; inner.bevel = 0.4f;
            ops.push_back(inner);
            auto roller = make_prim_op(d, "cylinder", "CylinderRoller", {0, 0, zc}, {1.65f, 1.65f, 2.8f}, rgb_chrome);
            roller.has_bevel = true; roller.bevel_in_mm = true; roller.bevel = 0.25f;
            roller.has_array = true; roller.array.mode = doc::ArrayMode::Radial;
            roller.array.radial_axis = 2u; roller.array.radial_count = 12u; roller.array.radial_radius_mm = 9.8f;
            ops.push_back(roller);
        });

    push_kit_asset(out_assets, "kb_thrust_bearing", "Подшипник упорный", "Механика/Подшипники",
        "Осевой упорный шарикоподшипник с верхней и нижней шайбами", {"bearing", "thrust", "упорный"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BaseCenter, {m_chrome, m_brass}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto bot = make_prim_op(d, "cylinder", "BottomWasher", {0, 0, 1.2f}, {13.0f, 13.0f, 1.2f}, rgb_chrome);
            bot.has_hole_pct = true; bot.hole_in_mm = true; bot.hole_v = 5.5f;
            bot.has_bevel = true; bot.bevel_in_mm = true; bot.bevel = 0.3f;
            ops.push_back(bot);
            auto top = bot; top.id = d.allocate_id(); top.name = "TopWasher"; top.transform.t[2] = 6.2f;
            ops.push_back(top);
            auto ball = make_prim_op(d, "sphere", "ThrustBall", {0, 0, 3.7f}, {1.8f, 1.8f, 1.8f}, rgb_chrome);
            ball.has_array = true; ball.array.mode = doc::ArrayMode::Radial;
            ball.array.radial_axis = 2u; ball.array.radial_count = 10u; ball.array.radial_radius_mm = 9.2f;
            ops.push_back(ball);
        });

    push_kit_asset(out_assets, "kb_pillow_block", "Опорный блок подшипника", "Механика/Подшипники",
        "Литой корпус опорного узла на лапах с запрессованным подшипником", {"pillow", "bearing", "housing", "опора"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BaseCenter, {m_alu, m_chrome}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto foot = make_prim_op(d, "cube", "BaseFoot", {0, 0, 2.5f}, {22.0f, 7.0f, 2.5f}, rgb_alu);
            foot.has_round_pct = true; foot.round_in_mm = true; foot.round_v = 0.8f;
            ops.push_back(foot);
            auto boss = make_prim_op(d, "cylinder", "HousingRing", {0, 0, 12.0f}, {13.5f, 13.5f, 6.2f}, rgb_alu);
            boss.transform.r = {1,0,0, 0,0,1, 0,-1,0}; // axis along Y
            boss.has_bevel = true; boss.bevel_in_mm = true; boss.bevel = 0.8f;
            ops.push_back(boss);
            auto neck = make_prim_op(d, "cube", "WebStand", {0, 0, 7.0f}, {12.5f, 5.8f, 5.0f}, rgb_alu);
            neck.has_blend = true; neck.blend = 1.5f;
            ops.push_back(neck);
            auto bore = make_prim_op(d, "cylinder", "CenterBore", {0, 0, 12.0f}, {9.5f, 9.5f, 7.5f}, rgb_alu, "sub");
            bore.transform.r = {1,0,0, 0,0,1, 0,-1,0};
            ops.push_back(bore);
            auto bhL = make_prim_op(d, "cylinder", "FootHoleL", {-17.0f, 0, 2.5f}, {2.0f, 2.0f, 4.0f}, rgb_alu, "sub");
            ops.push_back(bhL);
            auto bhR = make_prim_op(d, "cylinder", "FootHoleR", {17.0f, 0, 2.5f}, {2.0f, 2.0f, 4.0f}, rgb_alu, "sub");
            ops.push_back(bhR);
            auto ring = make_prim_op(d, "cylinder", "ChromeSleeve", {0, 0, 12.0f}, {9.4f, 9.4f, 6.4f}, rgb_chrome, "union", 1);
            ring.transform.r = {1,0,0, 0,0,1, 0,-1,0};
            ring.has_hole_pct = true; ring.hole_in_mm = true; ring.hole_v = 5.2f;
            ops.push_back(ring);
        });

    // =========================================================================
    // IV. МЕХАНИКА -> ПРУЖИНЫ (Coil / Die / Torsion Springs)
    // =========================================================================
    push_kit_asset(out_assets, "kb_spring_coil", "Пружина сжатия витая", "Механика/Пружины",
        "Классическая цилиндрическая пружина сжатия с поджатыми торцами", {"spring", "coil", "пружина"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BaseCenter, {m_steel}, 0u, 0u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto sp = make_prim_op(d, "tube", "CoilSpring", {0, 0, 0}, {10, 10, 10}, rgb_steel);
            sp.curve_points = {{{0,0,0.0f}, 6.0f, false, {}, {}, true}, {{0,0,26.0f}, 6.0f, false, {}, {}, true}};
            sp.tube_struct_mode = doc::TubeStructMode::CoilSpring;
            sp.tube_size_mode = doc::TubeSizeMode::Uniform;
            sp.tube_coil_pitch_mm = 4.2f;
            sp.tube_coil_wire_r_mm = 1.15f;
            sp.tube_coil_flat_ends = true;
            sp.tube_cap_start = 1u; sp.tube_cap_end = 1u;
            ops.push_back(sp);
        });

    push_kit_asset(out_assets, "kb_spring_die_square", "Пружина штамповая (квадрат)", "Механика/Пружины",
        "Тяжёлая штамповая пружина квадратного сечения в синем анодировании", {"spring", "die", "heavy", "пружина"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BaseCenter, {m_blue}, 0u, 0u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto sp = make_prim_op(d, "tube", "DieSpring", {0, 0, 0}, {10, 10, 10}, rgb_blue);
            sp.curve_points = {{{0,0,0.0f}, 7.0f, false, {}, {}, true}, {{0,0,24.0f}, 7.0f, false, {}, {}, true}};
            sp.tube_struct_mode = doc::TubeStructMode::CoilSpring;
            sp.tube_size_mode = doc::TubeSizeMode::Uniform;
            sp.tube_section = doc::TubeSectionKind::NGon;
            sp.tube_section_sides = 4u; sp.tube_section_round = 0.22f;
            sp.tube_coil_pitch_mm = 4.8f;
            sp.tube_coil_wire_r_mm = 1.4f;
            sp.tube_coil_flat_ends = true;
            sp.tube_cap_start = 1u; sp.tube_cap_end = 1u;
            ops.push_back(sp);
        });

    push_kit_asset(out_assets, "kb_spring_torsion", "Пружина торсионная (с усиками)", "Механика/Пружины",
        "Спиральная пружина кручения для шарнирных лапок роботов", {"spring", "torsion", "торсион"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BoundsCenter, {m_chrome}, 0u, 0u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto sp = make_prim_op(d, "tube", "TorsionCoil", {0, 0, 0}, {10, 10, 10}, rgb_chrome);
            sp.curve_points = {{{0,0,-8.0f}, 5.5f, false, {}, {}, true}, {{0,0,8.0f}, 5.5f, false, {}, {}, true}};
            sp.tube_struct_mode = doc::TubeStructMode::CoilSpring;
            sp.tube_size_mode = doc::TubeSizeMode::Uniform;
            sp.tube_coil_pitch_mm = 2.6f; sp.tube_coil_wire_r_mm = 0.9f; sp.tube_coil_flat_ends = true;
            ops.push_back(sp);
            auto leg1 = make_prim_op(d, "capsule", "LegBot", {0, 0, 0}, {0.9f, 0.9f, 0.9f}, rgb_chrome);
            leg1 = doc::make_basic_op(d, "cylinder", ""); leg1.transform.t = {5.5f, 6.0f, -8.0f};
            leg1.transform.s = {0.9f, 0.9f, 6.5f}; leg1.transform.r = {1,0,0, 0,0,1, 0,-1,0}; leg1.rgb = rgb_chrome; leg1.has_rgb = true;
            ops.push_back(leg1);
            auto leg2 = leg1; leg2.id = d.allocate_id(); leg2.name = "LegTop"; leg2.transform.t = {5.5f, -6.0f, 8.0f};
            ops.push_back(leg2);
        });

    // =========================================================================
    // V. МЕХАНИКА -> НЕСУЩИЕ КОНСТРУКЦИИ (Beams, Channels & Plumbing Pipes)
    // =========================================================================
    push_kit_asset(out_assets, "kb_ibeam", "Двутавровая балка (I-Beam)", "Механика/Несущие конструкции",
        "Силовая двутавровая балка (I-профиль) со скруглениями и торцевыми рёбрами", {"ibeam", "beam", "шпала", "балка"},
        doc::KitbashScalePolicy::Free, doc::KitbashPivotKind::BoundsCenter, {m_dark, m_alu}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto beam = make_prim_op(d, "bpoly", "IBeamExtrude", {0, 0, 0}, {10.0f, 10.0f, 24.0f}, rgb_dark);
            beam.extra_fields = {
                {"v_n", "12", false},
                {"v", "-8 -10 0 8 -10 0 8 -7 0 2 -7 0 2 7 0 8 7 0 8 10 0 -8 10 0 -8 7 0 -2 7 0 -2 -7 0 -8 -7 0", false},
                {"v_r", "0.5 0.5 0.3 1.0 1.0 0.3 0.5 0.5 0.3 1.0 1.0 0.3", false},
            };
            beam.has_bevel = true; beam.bevel_in_mm = true; beam.bevel = 0.25f;
            beam.transform.r = {0,0,1, 0,1,0, -1,0,0}; // stretch along X!
            ops.push_back(beam);
        });

    push_kit_asset(out_assets, "kb_truss_beam", "Ферменная балка облегчённая", "Механика/Несущие конструкции",
        "Несущая балка с рядом круглых облегчающих окон и торцевыми фланцами", {"truss", "beam", "ферма"},
        doc::KitbashScalePolicy::Free, doc::KitbashPivotKind::BoundsCenter, {m_alu, m_steel}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto body = make_prim_op(d, "cube", "FrameBeam", {0, 0, 0}, {28.0f, 4.5f, 7.5f}, rgb_alu);
            body.has_bevel = true; body.bevel_in_mm = true; body.bevel = 0.45f;
            ops.push_back(body);
            auto hole = make_prim_op(d, "cylinder", "LightenCut", {-18.0f, 0, 0}, {4.2f, 4.2f, 6.0f}, rgb_alu, "sub");
            hole.transform.r = {1,0,0, 0,0,1, 0,-1,0};
            hole.has_array = true; hole.array.mode = doc::ArrayMode::Grid3D;
            hole.array.count = {4u, 1u, 1u}; hole.array.spacing_mm = {12.0f, 0, 0};
            ops.push_back(hole);
        });

    push_kit_asset(out_assets, "kb_c_channel", "Швеллер перфорированный", "Механика/Несущие конструкции",
        "П-образный гнутый швеллер с монтажной перфорацией", {"channel", "швеллер", "уголок"},
        doc::KitbashScalePolicy::Free, doc::KitbashPivotKind::BaseCenter, {m_steel}, 0u, 0u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto ch = make_prim_op(d, "bpoly", "CChannel", {0, 0, 4.5f}, {8.0f, 8.0f, 24.0f}, rgb_steel);
            ch.extra_fields = {
                {"v_n", "8", false},
                {"v", "-8 -5 0 8 -5 0 8 5 0 5.5 5 0 5.5 -2.5 0 -5.5 -2.5 0 -5.5 5 0 -8 5 0", false},
                {"v_r", "0.6 0.6 0.3 0.3 0.5 0.5 0.3 0.3", false},
            };
            ch.transform.r = {0,0,1, 0,1,0, -1,0,0};
            ops.push_back(ch);
            auto perf = make_prim_op(d, "cylinder", "PerfHole", {-18.0f, 0, 0.5f}, {2.0f, 2.0f, 4.0f}, rgb_steel, "sub");
            perf.has_array = true; perf.array.mode = doc::ArrayMode::Grid3D;
            perf.array.count = {5u, 1u, 1u}; perf.array.spacing_mm = {9.0f, 0, 0};
            ops.push_back(perf);
        });

    push_kit_asset(out_assets, "kb_gusset_bracket", "Кронштейн монтажный с косынкой", "Механика/Несущие конструкции",
        "Угловой крепёжный кронштейн с косынкой жёсткости и отверстиями М6", {"bracket", "gusset", "кронштейн"},
        doc::KitbashScalePolicy::Free, doc::KitbashPivotKind::BaseCenter, {m_dark, m_steel}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto fl1 = make_prim_op(d, "cube", "FloorPlate", {4.0f, 0, 1.5f}, {9.0f, 7.0f, 1.5f}, rgb_dark);
            fl1.has_bevel = true; fl1.bevel_in_mm = true; fl1.bevel = 0.35f;
            ops.push_back(fl1);
            auto fl2 = make_prim_op(d, "cube", "WallPlate", {-3.5f, 0, 8.5f}, {1.5f, 7.0f, 8.5f}, rgb_dark);
            fl2.has_bevel = true; fl2.bevel_in_mm = true; fl2.bevel = 0.35f;
            ops.push_back(fl2);
            auto rib = make_prim_op(d, "triangle", "GussetRib", {3.0f, 0, 8.0f}, {6.0f, 1.4f, 6.0f}, rgb_steel, "union", 1);
            rib.transform.r = {1,0,0, 0,0,1, 0,-1,0};
            ops.push_back(rib);
            auto h1 = make_prim_op(d, "cylinder", "HoleBase", {7.5f, 0, 1.5f}, {2.1f, 2.1f, 3.0f}, rgb_dark, "sub");
            ops.push_back(h1);
            auto h2 = make_prim_op(d, "cylinder", "HoleWall", {-3.5f, 0, 11.5f}, {2.1f, 2.1f, 3.0f}, rgb_dark, "sub");
            h2.transform.r = {0,0,1, 0,1,0, -1,0,0};
            ops.push_back(h2);
        });

    push_kit_asset(out_assets, "kb_plumbing_pipe", "Труба сантех. с отводами", "Механика/Несущие конструкции",
        "Полая сантехническая труба по изгибам с раструбными муфтами и фланцами", {"pipe", "plumbing", "elbow", "труба"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BoundsCenter, {m_orange, m_steel}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto p = make_prim_op(d, "pipe", "PlumbingLine", {0, 0, 0}, {10, 10, 10}, rgb_orange);
            p.curve_is_3d = false;
            p.curve_points = {
                {{-18.0f, 0.0f, 0.0f}, 3.0f, false, {}, {}, true},
                {{  0.0f, 0.0f, 0.0f}, 3.0f, false, {}, {}, true},
                {{  0.0f, 18.0f, 0.0f}, 3.0f, false, {}, {}, true},
                {{ 16.0f, 18.0f, 0.0f}, 3.0f, false, {}, {}, true},
            };
            doc::apply_tube_preset(p, 11);
            p.pipe_joint_material = 1;
            for (auto& tf : p.tube_fittings) tf.material_override = 1;
            ops.push_back(p);
        });

    // =========================================================================
    // VI. РОБОТОТЕХНИКА -> СУСТАВЫ И ПРИВОДЫ
    // =========================================================================
    push_kit_asset(out_assets, "kb_bearing_clevis", "Шарнир с подшипником", "Робототехника/Суставы и приводы",
        "Силовой суставной шарнир робота: вилка + ось + подшипник в обойме", {"joint", "clevis", "hinge", "шарнир"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BaseCenter, {m_alu, m_chrome}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto base = make_prim_op(d, "cylinder", "FlangeBase", {0, 0, 2.0f}, {12.0f, 12.0f, 2.0f}, rgb_alu);
            base.has_bevel = true; base.bevel_in_mm = true; base.bevel = 0.5f;
            ops.push_back(base);
            auto forkL = make_prim_op(d, "cube", "EarL", {0, -6.5f, 10.0f}, {7.5f, 2.2f, 8.5f}, rgb_alu);
            forkL.has_round_pct = true; forkL.round_in_mm = true; forkL.round_v = 1.5f;
            ops.push_back(forkL);
            auto forkR = forkL; forkR.id = d.allocate_id(); forkR.name = "EarR"; forkR.transform.t[1] = 6.5f;
            ops.push_back(forkR);
            auto pin = make_prim_op(d, "cylinder", "PivotPin", {0, 0, 14.0f}, {3.6f, 3.6f, 10.0f}, rgb_chrome, "union", 1);
            pin.transform.r = {1,0,0, 0,0,1, 0,-1,0};
            pin.has_bevel = true; pin.bevel_in_mm = true; pin.bevel = 0.45f;
            ops.push_back(pin);
            auto eye = make_prim_op(d, "cylinder", "BearingRing", {0, 0, 14.0f}, {7.2f, 7.2f, 3.5f}, rgb_chrome, "union", 1);
            eye.transform.r = {1,0,0, 0,0,1, 0,-1,0};
            eye.has_bevel = true; eye.bevel_in_mm = true; eye.bevel = 0.4f;
            ops.push_back(eye);
        });

    push_kit_asset(out_assets, "kb_planetary_servo", "Сервопривод планетарный", "Робототехника/Суставы и приводы",
        "Компактный сервомотор с радиатором, редукторным фланцем и выходным валом", {"servo", "actuator", "motor", "привод"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BaseCenter, {m_dark, m_steel}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto motor = make_prim_op(d, "cylinder", "StatorCan", {0, 0, 10.0f}, {12.0f, 12.0f, 10.0f}, rgb_dark);
            motor.has_bevel = true; motor.bevel_in_mm = true; motor.bevel = 0.7f;
            ops.push_back(motor);
            auto fin = make_prim_op(d, "cylinder", "CoolingFin", {0, 0, 5.0f}, {12.8f, 12.8f, 0.7f}, rgb_dark);
            fin.has_array = true; fin.array.mode = doc::ArrayMode::Grid3D;
            fin.array.count = {1u, 1u, 5u}; fin.array.spacing_mm = {0, 0, 2.4f};
            ops.push_back(fin);
            auto flange = make_prim_op(d, "cylinder", "FrontFlange", {0, 0, 21.5f}, {13.5f, 13.5f, 1.8f}, rgb_steel, "union", 1);
            flange.has_bevel = true; flange.bevel_in_mm = true; flange.bevel = 0.4f;
            ops.push_back(flange);
            auto shaft = make_prim_op(d, "gear", "SplineShaft", {0, 0, 27.0f}, {4.5f, 4.5f, 7.0f}, rgb_steel, "union", 1);
            shaft.gear.teeth = 12u; shaft.gear.pitch_radius_mm = 4.2f; shaft.gear.tooth_height_mm = 1.0f;
            shaft.gear.thickness_mm = 7.0f; shaft.gear.bore_radius_mm = 0.0f; shaft.gear.bevel_mm = 0.2f;
            ops.push_back(shaft);
        });

    push_kit_asset(out_assets, "kb_clevis_fork", "Вилка карданная + штифт", "Робототехника/Суставы и приводы",
        "U-образный наконечник тяги с проушиной и стопорным пальцем", {"clevis", "fork", "pin", "вилка"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BaseCenter, {m_steel, m_brass}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto stem = make_prim_op(d, "cylinder", "ThreadBoss", {0, 0, 4.0f}, {5.2f, 5.2f, 4.0f}, rgb_steel);
            stem.has_bevel = true; stem.bevel_in_mm = true; stem.bevel = 0.4f;
            ops.push_back(stem);
            auto yoke = make_prim_op(d, "cube", "YokeBlock", {0, 0, 12.0f}, {7.0f, 6.5f, 6.5f}, rgb_steel);
            yoke.has_round_pct = true; yoke.round_in_mm = true; yoke.round_v = 1.8f;
            ops.push_back(yoke);
            ops.push_back(make_prim_op(d, "cube", "SlotCut", {0, 0, 15.5f}, {3.2f, 7.5f, 5.5f}, rgb_steel, "sub"));
            auto pin = make_prim_op(d, "cylinder", "LockPin", {0, 0, 14.5f}, {2.6f, 2.6f, 8.2f}, rgb_brass, "union", 1);
            pin.transform.r = {0,0,1, 0,1,0, -1,0,0};
            pin.has_bevel = true; pin.bevel_in_mm = true; pin.bevel = 0.35f;
            ops.push_back(pin);
        });

    // =========================================================================
    // VII. РОБОТОТЕХНИКА -> ГИДРАВЛИКА
    // =========================================================================
    push_kit_asset(out_assets, "kb_hydraulic_cyl", "Гидроцилиндр со штоком", "Робототехника/Гидравлика",
        "Силовой гидропривод с хромированным штоком, двумя штуцерами и проушинами", {"hydraulic", "cylinder", "actuator", "гидроцилиндр"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BoundsCenter, {m_dark, m_chrome}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto barrel = make_prim_op(d, "cylinder", "Barrel", {0, 0, 0}, {6.8f, 6.8f, 16.0f}, rgb_dark);
            barrel.has_bevel = true; barrel.bevel_in_mm = true; barrel.bevel = 0.5f;
            ops.push_back(barrel);
            auto gland = make_prim_op(d, "hex_prism", "FrontGlandNut", {0, 0, 17.5f}, {7.6f, 7.6f, 2.2f}, rgb_dark);
            ops.push_back(gland);
            auto rod = make_prim_op(d, "cylinder", "ChromeRod", {0, 0, 26.0f}, {3.4f, 3.4f, 11.0f}, rgb_chrome, "union", 1);
            ops.push_back(rod);
            auto eye_top = make_prim_op(d, "cylinder", "RodEye", {0, 0, 39.0f}, {5.6f, 5.6f, 2.8f}, rgb_chrome, "union", 1);
            eye_top.transform.r = {1,0,0, 0,0,1, 0,-1,0};
            eye_top.has_hole_pct = true; eye_top.hole_in_mm = true; eye_top.hole_v = 2.6f;
            eye_top.has_bevel = true; eye_top.bevel_in_mm = true; eye_top.bevel = 0.4f;
            ops.push_back(eye_top);
            auto eye_bot = make_prim_op(d, "cylinder", "BaseEye", {0, 0, -18.0f}, {6.0f, 6.0f, 3.2f}, rgb_dark);
            eye_bot.transform.r = {1,0,0, 0,0,1, 0,-1,0};
            eye_bot.has_hole_pct = true; eye_bot.hole_in_mm = true; eye_bot.hole_v = 2.8f;
            ops.push_back(eye_bot);
            auto port1 = make_prim_op(d, "hex_prism", "PortA", {7.6f, 0, 12.0f}, {2.4f, 2.4f, 2.4f}, rgb_chrome, "union", 1);
            port1.transform.r = {0,0,1, 0,1,0, -1,0,0};
            ops.push_back(port1);
            auto port2 = port1; port2.id = d.allocate_id(); port2.name = "PortB"; port2.transform.t[2] = -12.0f;
            ops.push_back(port2);
        });

    push_kit_asset(out_assets, "kb_manifold_block", "Манифолд гидравлический", "Робототехника/Гидравлика",
        "Распределительный блок-коллектор с 3 латунными штуцерами", {"manifold", "hydraulic", "fitting", "коллектор"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BaseCenter, {m_alu, m_brass}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto blk = make_prim_op(d, "cube", "ManifoldBody", {0, 0, 6.0f}, {16.0f, 8.0f, 6.0f}, rgb_alu);
            blk.has_bevel = true; blk.bevel_in_mm = true; blk.bevel = 0.8f;
            ops.push_back(blk);
            for (int i = -1; i <= 1; ++i) {
                auto port = make_prim_op(d, "hex_prism", "BrassFitting", {float(i) * 9.0f, 0, 13.5f}, {3.2f, 3.2f, 2.0f}, rgb_brass, "union", 1);
                ops.push_back(port);
                auto nozzle = make_prim_op(d, "cylinder", "PipeStub", {float(i) * 9.0f, 0, 17.5f}, {1.8f, 1.8f, 2.5f}, rgb_brass, "union", 1);
                nozzle.has_hole_pct = true; nozzle.hole_in_mm = true; nozzle.hole_v = 1.0f;
                ops.push_back(nozzle);
            }
        });

    // =========================================================================
    // VIII. РОБОТОТЕХНИКА -> БРОНЯ И ЩИТКИ
    // =========================================================================
    push_kit_asset(out_assets, "kb_armor_plate", "Бронеплита со скосом и винтами", "Робототехника/Броня и щитки",
        "Скошенная панель брони с ребром жёсткости и 4 винтами в потай", {"armor", "plate", "shield", "броня"},
        doc::KitbashScalePolicy::Free, doc::KitbashPivotKind::BaseCenter, {m_armor, m_dark}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto plate = make_prim_op(d, "bpoly", "ArmorSlab", {0, 0, 2.5f}, {18.0f, 14.0f, 5.0f}, rgb_armor);
            plate.extra_fields = {
                {"v_n", "6", false},
                {"v", "-16 -12 0 16 -12 0 18 -4 0 12 12 0 -12 12 0 -18 -4 0", false},
                {"v_r", "1.5 1.5 1.5 2.0 2.0 1.5", false},
            };
            plate.has_cone_pct = true; plate.cone_pct = 0.14f;
            plate.has_bevel = true; plate.bevel_in_mm = true; plate.bevel = 0.55f;
            ops.push_back(plate);
            auto crest = make_prim_op(d, "cube", "CenterRidge", {0, -1.0f, 5.2f}, {9.0f, 6.0f, 1.4f}, rgb_armor);
            crest.has_cone_pct = true; crest.cone_pct = 0.25f;
            crest.has_bevel = true; crest.bevel_in_mm = true; crest.bevel = 0.45f;
            ops.push_back(crest);
            for (int sx : {-1, 1}) {
                for (int sy : {-1, 1}) {
                    auto b = make_prim_op(d, "cylinder", "CornerBolt", {float(sx) * 10.0f, float(sy) * 8.5f, 4.9f}, {1.6f, 1.6f, 0.8f}, rgb_dark, "union", 1);
                    b.has_bevel = true; b.bevel_in_mm = true; b.bevel = 0.25f;
                    ops.push_back(b);
                }
            }
        });

    push_kit_asset(out_assets, "kb_louver_shroud", "Кожух радиаторный с жалюзи", "Робототехника/Броня и щитки",
        "Вентиляционный защитный кожух с массивом прорезей", {"shroud", "vent", "louver", "кожух"},
        doc::KitbashScalePolicy::Free, doc::KitbashPivotKind::BaseCenter, {m_armor, m_dark}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto hull = make_prim_op(d, "cube", "ShroudHull", {0, 0, 5.0f}, {14.0f, 18.0f, 5.0f}, rgb_armor);
            hull.has_cone_pct = true; hull.cone_pct = 0.22f;
            hull.has_bevel = true; hull.bevel_in_mm = true; hull.bevel = 1.2f;
            hull.has_shell_pct = true; hull.shell_in_mm = true; hull.shell_v = 2.0f;
            ops.push_back(hull);
            auto slit = make_prim_op(d, "cube", "VentSlit", {0, -9.0f, 8.8f}, {8.5f, 1.2f, 2.2f}, rgb_dark, "sub");
            slit.transform.r = {1,0,0, 0,0.866f,0.5f, 0,-0.5f,0.866f};
            slit.has_array = true; slit.array.mode = doc::ArrayMode::Grid3D;
            slit.array.count = {1u, 5u, 1u}; slit.array.spacing_mm = {0, 4.5f, 0};
            ops.push_back(slit);
        });

    // =========================================================================
    // IX. РОБОТОТЕХНИКА -> СЕНСОРЫ И ОПТИКА (Glass & Emissive)
    // =========================================================================
    push_kit_asset(out_assets, "kb_optical_visor", "Оптический визор (Стекло + LED)", "Робототехника/Сенсоры и оптика",
        "Двуглазый сенсорный модуль с оптическим стеклом и неоновым кольцом", {"sensor", "visor", "optics", "led", "glass", "визор"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BaseCenter, {m_dark, m_glass, m_led}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto shell = make_prim_op(d, "cube", "VisorHousing", {0, 0, 5.5f}, {16.0f, 7.0f, 5.5f}, rgb_dark);
            shell.has_round_pct = true; shell.round_in_mm = true; shell.round_v = 2.2f;
            ops.push_back(shell);
            for (int sx : {-1, 1}) {
                auto hood = make_prim_op(d, "cylinder", "LensHood", {float(sx) * 7.5f, 7.2f, 5.5f}, {5.2f, 5.2f, 2.6f}, rgb_dark);
                hood.transform.r = {1,0,0, 0,0,1, 0,-1,0};
                hood.has_hole_pct = true; hood.hole_in_mm = true; hood.hole_v = 3.8f;
                hood.has_bevel = true; hood.bevel_in_mm = true; hood.bevel = 0.35f;
                ops.push_back(hood);
                auto ring = make_prim_op(d, "torus", "LedHalo", {float(sx) * 7.5f, 8.8f, 5.5f}, {3.9f, 3.9f, 0.45f}, rgb_led, "union", 2);
                ring.transform.r = {1,0,0, 0,0,1, 0,-1,0};
                ops.push_back(ring);
                auto lens = make_prim_op(d, "sphere", "GlassLens", {float(sx) * 7.5f, 7.8f, 5.5f}, {3.6f, 2.2f, 3.6f}, rgb_glass, "union", 1);
                ops.push_back(lens);
            }
        });

    push_kit_asset(out_assets, "kb_lidar_turret", "Модуль лидара поворотный", "Робототехника/Сенсоры и оптика",
        "Вращающаяся голова лазерного сканера со стеклянным кольцом и монтажной базой", {"lidar", "sensor", "turret", "лидар"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BaseCenter, {m_dark, m_glass, m_alu}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto base = make_prim_op(d, "cylinder", "TurretBase", {0, 0, 2.2f}, {12.5f, 12.5f, 2.2f}, rgb_alu, "union", 2);
            base.has_bevel = true; base.bevel_in_mm = true; base.bevel = 0.45f;
            ops.push_back(base);
            auto drum = make_prim_op(d, "cylinder", "OpticBand", {0, 0, 8.0f}, {9.8f, 9.8f, 3.8f}, rgb_glass, "union", 1);
            ops.push_back(drum);
            auto cap = make_prim_op(d, "cylinder", "TopCap", {0, 0, 13.5f}, {10.4f, 10.4f, 1.8f}, rgb_dark);
            cap.has_bevel = true; cap.bevel_in_mm = true; cap.bevel = 0.6f;
            ops.push_back(cap);
        });

    push_kit_asset(out_assets, "kb_corrugated_antenna", "Антенна тактическая гофрированная", "Робототехника/Сенсоры и оптика",
        "Байонетный разъём со штекером и гибким гофрированным штырём", {"antenna", "comms", "антенна"},
        doc::KitbashScalePolicy::UniformOnly, doc::KitbashPivotKind::BaseCenter, {m_dark, m_rubber, m_orange}, 0u, 1u,
        [&](doc::SceneDocument& d, std::vector<doc::CsgOpNode>& ops) {
            auto base = make_prim_op(d, "hex_prism", "BayonetNut", {0, 0, 2.5f}, {4.5f, 4.5f, 2.5f}, rgb_dark);
            ops.push_back(base);
            auto mast = make_prim_op(d, "tube", "WhipMast", {0, 0, 0}, {4, 4, 4}, rgb_rubber, "union", 1);
            mast.curve_is_3d = true;
            mast.curve_points = {
                {{0, 0, 4.5f}, 2.4f, false, {}, {}, true},
                {{0, 1.5f, 16.0f}, 1.7f, false, {}, {}, true},
                {{0, 4.0f, 32.0f}, 1.1f, false, {}, {}, true},
            };
            mast.tube_corrugation.enabled = true;
            mast.tube_corrugation.style = doc::TubeRibStyle::BellowsTrap;
            mast.tube_corrugation.period_mm = 2.4f;
            mast.tube_corrugation.amp_mm = 0.45f;
            ops.push_back(mast);
            ops.push_back(make_prim_op(d, "sphere", "TipBeacon", {0, 4.0f, 32.8f}, {1.6f, 1.6f, 1.6f}, rgb_orange, "union", 2));
        });
}

} // namespace sdf_studio::kitbash
