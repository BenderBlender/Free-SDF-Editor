#include "engine.h"
#include "bench_guard.h"
#include "sdf_cpu_api.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace sdf_engine;

EditDesc make_box_desc(float sx, float sy, float sz,
                       float px, float py, float pz,
                       Operation op = Operation::Union,
                       BlendMode blend = BlendMode::None,
                       float k = 0.0f) {
    EditDesc d{};
    d.type = PrimitiveType::Box;
    d.op = op;
    d.blend = blend;
    d.blend_radius_k = k;
    d.transform = sdf::make_transform({px, py, pz}, {0, 0, 0, 1}, 1.0f);
    d.params[0] = sx;
    d.params[1] = sy;
    d.params[2] = sz;
    return d;
}

EditDesc make_cyl_desc(float r, float h,
                       float px, float py, float pz,
                       Operation op = Operation::Union,
                       BlendMode blend = BlendMode::None,
                       float k = 0.0f) {
    EditDesc d{};
    d.type = PrimitiveType::Cylinder;
    d.op = op;
    d.blend = blend;
    d.blend_radius_k = k;
    d.transform = sdf::make_transform({px, py, pz}, {0, 0, 0, 1}, 1.0f);
    d.params[0] = r;
    d.params[1] = h;
    return d;
}

void require(bool cond, const char* msg) {
    if (!cond) throw std::runtime_error(msg);
}

std::vector<uint8_t> make_default_matcap() {
    std::vector<uint8_t> rgba(64u * 64u * 4u, 255u);
    for (uint32_t y = 0; y < 64u; ++y) {
        for (uint32_t x = 0; x < 64u; ++x) {
            const float u = (static_cast<float>(x) + 0.5f) / 32.0f - 1.0f;
            const float v = 1.0f - (static_cast<float>(y) + 0.5f) / 32.0f;
            const float r2 = std::min(1.0f, u * u + v * v);
            const float z = std::sqrt(std::max(0.0f, 1.0f - r2));
            const float shade = std::clamp(0.18f + 0.72f * std::max(0.0f, -0.35f * u + 0.55f * v + 0.75f * z), 0.0f, 1.0f);
            const size_t i = (size_t(y) * 64u + x) * 4u;
            rgba[i + 0] = static_cast<uint8_t>(shade * 220.0f);
            rgba[i + 1] = static_cast<uint8_t>(shade * 195.0f);
            rgba[i + 2] = static_cast<uint8_t>(shade * 185.0f);
            rgba[i + 3] = 255u;
        }
    }
    return rgba;
}

void test_validation_rejects_degenerate() {
    Engine::CreateParams cp{};
    cp.initial_width = 128;
    cp.initial_height = 128;
    Engine eng(cp);

    // Invalid primitive dimensions
    auto bad_box = make_box_desc(0.0f, 5.0f, 5.0f, 0, 0, 0);
    require(!eng.add_edit(bad_box).ok(), "zero box dimension must fail");

    auto bad_cyl = make_cyl_desc(-1.0f, 5.0f, 0, 0, 0);
    require(!eng.add_edit(bad_cyl).ok(), "negative cylinder radius must fail");

    auto bad_k = make_box_desc(4.0f, 4.0f, 4.0f, 0, 0, 0, Operation::Union, BlendMode::Smooth, -0.5f);
    require(!eng.add_edit(bad_k).ok(), "negative blend_radius_k must fail");

    auto bad_nan = make_box_desc(std::numeric_limits<float>::quiet_NaN(), 4.0f, 4.0f, 0, 0, 0);
    require(!eng.add_edit(bad_nan).ok(), "NaN param must fail");

    // Non-orthonormal transform
    auto bad_tr = make_box_desc(4.0f, 4.0f, 4.0f, 0, 0, 0);
    bad_tr.transform.to_local[0][0] = 2.0f;
    require(!eng.add_edit(bad_tr).ok(), "non-orthonormal transform must fail");

    // Zero scale
    auto bad_scale = make_box_desc(4.0f, 4.0f, 4.0f, 0, 0, 0);
    bad_scale.transform.uniform_scale = 0.0f;
    require(!eng.add_edit(bad_scale).ok(), "zero uniform_scale must fail");

    // Root Intersect/Inset forbidden
    auto bad_root_op = make_box_desc(4.0f, 4.0f, 4.0f, 0, 0, 0, Operation::Intersect);
    require(!eng.add_edit(bad_root_op).ok(), "root Intersect must fail");
    bad_root_op.op = Operation::Inset;
    require(!eng.add_edit(bad_root_op).ok(), "root Inset must fail");

    // Invalid lifecycle calls
    require(!eng.end_group().ok(), "end_group at root must fail");
    require(!eng.modify_edit(9999u, make_box_desc(4.0f, 4.0f, 4.0f, 0, 0, 0)).ok(), "modify missing id must fail");
    require(!eng.remove_edit(9999u).ok(), "remove missing id must fail");
    require(!eng.set_group_transform(kRootGroup, Transform{}).ok(), "set_group_transform(0) must fail");
    require(!eng.set_group_transform(8888u, Transform{}).ok(), "set_group_transform missing group must fail");
    require(!eng.undo().ok(), "empty undo must fail");
    require(!eng.redo().ok(), "empty redo must fail");

    // Empty scene render + pick must be safe
    eng.render(128, 128);
    require(!eng.pick(64, 64).ok(), "pick on empty scene must fail cleanly");

    std::printf("  PASS test_validation_rejects_degenerate\n");
}

void test_lifecycle_groups_undo_redo_g5_determinism(BenchGpuBudget& budget) {
    Engine::CreateParams cp{};
    cp.initial_width = 512;
    cp.initial_height = 512;
    cp.max_bake_per_frame = 2048;
    cp.gpu_budget = &budget;

    Engine eng_inc(cp);
    CameraView cam{};
    cam.eye = {0.0f, 0.0f, -90.0f};
    cam.proj_scale_x = 0.6f;
    cam.proj_scale_y = 0.6f;
    cam.allow_void_solid = true;
    eng_inc.set_camera(cam);
    eng_inc.set_matcap(make_default_matcap());

    // Base object spans ~[-24, +24] so all interior add/modify/remove keep the coarse domain invariant
    const auto base = eng_inc.add_edit(make_box_desc(48.0f, 48.0f, 16.0f, 0, 0, 0));
    require(base.ok(), "add base failed");

    const auto boss1 = eng_inc.add_edit(make_box_desc(10.0f, 10.0f, 10.0f, -8.0f, 0.0f, -6.0f, Operation::Union, BlendMode::Smooth, 1.0f));
    require(boss1.ok(), "add boss1 failed");

    // Begin group with nested edits
    const auto grp_tr1 = sdf::make_transform({6.0f, 2.0f, -4.0f}, {0, 0, 0, 1}, 1.0f);
    require(eng_inc.begin_group(grp_tr1).ok(), "begin_group failed");
    const uint32_t gid = eng_inc.last_group_id();
    require(gid != kRootGroup && eng_inc.current_group_id() == gid, "group id mismatch");

    auto part_a = make_box_desc(8.0f, 8.0f, 8.0f, 0.0f, 0.0f, 0.0f);
    auto id_a = eng_inc.add_edit(part_a);
    require(id_a.ok(), "add part_a failed");

    auto part_cut = make_cyl_desc(2.2f, 12.0f, 0.0f, 0.0f, 0.0f, Operation::Difference, BlendMode::Chamfer, 0.5f);
    auto id_cut = eng_inc.add_edit(part_cut);
    require(id_cut.ok(), "add part_cut failed");
    require(eng_inc.end_group().ok(), "end_group failed");
    require(eng_inc.current_group_id() == kRootGroup, "root group should be restored after end_group");

    eng_inc.render(512, 512);

    // 1. Modify edit incrementally -> zero fallback to full
    const auto boss1_moved = make_box_desc(10.0f, 10.0f, 10.0f, -6.0f, 3.0f, -7.0f, Operation::Union, BlendMode::Smooth, 1.0f);
    require(eng_inc.modify_edit(boss1.value(), boss1_moved).ok(), "modify_edit failed");
    eng_inc.render(512, 512);
    const auto st_mod = eng_inc.stats();
    require(!st_mod.fell_back_to_full, "modify_edit must not fall back to full rebuild");

    // 2. Transform group incrementally -> zero fallback to full
    const auto grp_tr2 = sdf::make_transform({8.0f, -4.0f, -5.0f}, {0, 0, 0.3826834f, 0.9238795f}, 1.0f);
    require(eng_inc.set_group_transform(gid, grp_tr2).ok(), "set_group_transform failed");
    eng_inc.render(512, 512);
    const auto st_grp = eng_inc.stats();
    require(!st_grp.fell_back_to_full, "set_group_transform must not fall back to full rebuild");

    // 3. Remove edit + add edit inside object + undo + redo
    require(eng_inc.remove_edit(id_cut.value()).ok(), "remove_edit failed");
    eng_inc.render(512, 512);

    const auto temp_bump = eng_inc.add_edit(make_cyl_desc(3.0f, 8.0f, -12.0f, -10.0f, -6.0f, Operation::Union));
    require(temp_bump.ok(), "add temp_bump failed");
    eng_inc.render(512, 512);

    // Undo temp_bump, undo remove(id_cut), redo remove(id_cut) -> net state has boss1_moved, gid@grp_tr2, part_a (no cut, no temp_bump)
    require(eng_inc.undo().ok(), "undo 1 failed");
    eng_inc.render(512, 512);
    require(eng_inc.undo().ok(), "undo 2 failed");
    eng_inc.render(512, 512);
    require(eng_inc.redo().ok(), "redo 1 failed");
    eng_inc.render(512, 512);
    eng_inc.converge(512, 512, 16);

    const auto hash_inc = eng_inc.test_only_hash_k4_bricks(4u);
    require(!hash_inc.empty(), "hash_inc must be non-empty");

    // Build fresh Engine from scratch with ONLY the exact final state (no edit history)
    Engine eng_fresh(cp);
    eng_fresh.set_camera(cam);
    eng_fresh.set_matcap(make_default_matcap());
    require(eng_fresh.add_edit(make_box_desc(48.0f, 48.0f, 16.0f, 0, 0, 0)).ok(), "fresh base");
    require(eng_fresh.add_edit(boss1_moved).ok(), "fresh boss1_moved");
    require(eng_fresh.begin_group(grp_tr2).ok(), "fresh grp");
    require(eng_fresh.add_edit(part_a).ok(), "fresh part_a");
    require(eng_fresh.end_group().ok(), "fresh end_group");
    eng_fresh.render(512, 512);
    eng_fresh.converge(512, 512, 16);

    const auto hash_fresh = eng_fresh.test_only_hash_k4_bricks(4u);
    require(hash_inc.size() == hash_fresh.size(), "G5 incremental vs fresh brick count mismatch");
    for (size_t i = 0; i < hash_inc.size(); ++i) {
        if (hash_inc[i] != hash_fresh[i]) {
            uint32_t inc_only = 0, fresh_only = 0, val_diff = 0;
            size_t a = 0, b = 0;
            std::string samples;
            while (a < hash_inc.size() || b < hash_fresh.size()) {
                const bool take_a = b >= hash_fresh.size() ||
                    (a < hash_inc.size() && (hash_inc[a][1] < hash_fresh[b][1] || (hash_inc[a][1] == hash_fresh[b][1] && hash_inc[a][0] < hash_fresh[b][0])));
                const bool take_b = a >= hash_inc.size() ||
                    (b < hash_fresh.size() && (hash_fresh[b][1] < hash_inc[a][1] || (hash_fresh[b][1] == hash_inc[a][1] && hash_fresh[b][0] < hash_inc[a][0])));
                if (take_a) {
                    if (samples.size() < 240) {
                        char tb[64];
                        const uint32_t lv = (hash_inc[a][1] >> 16) & 0xfu;
                        std::snprintf(tb, sizeof(tb), " +inc(L%u:%08x,%08x)", lv, hash_inc[a][0], hash_inc[a][1]);
                        samples += tb;
                    }
                    ++inc_only; ++a;
                } else if (take_b) {
                    if (samples.size() < 240) {
                        char tb[64];
                        std::snprintf(tb, sizeof(tb), " +fr(%08x,%08x)", hash_fresh[b][0], hash_fresh[b][1]);
                        samples += tb;
                    }
                    ++fresh_only; ++b;
                } else {
                    if (hash_inc[a] != hash_fresh[b]) ++val_diff;
                    ++a; ++b;
                }
            }
            char buf[512];
            std::snprintf(buf, sizeof(buf),
                          "G5 mismatch at %zu: inc=(%08x,%08x,%08x,%08x) fresh=(%08x,%08x,%08x,%08x) "
                          "[inc_only=%u fresh_only=%u val_diff=%u]%s",
                          i, hash_inc[i][0], hash_inc[i][1], hash_inc[i][2], hash_inc[i][3],
                          hash_fresh[i][0], hash_fresh[i][1], hash_fresh[i][2], hash_fresh[i][3],
                          inc_only, fresh_only, val_diff, samples.c_str());
            throw std::runtime_error(buf);
        }
    }

    std::printf("  PASS test_lifecycle_groups_undo_redo_g5_determinism (k4_bricks=%zu, mod_ready=%.3f ms, grp_ready=%.3f ms)\n",
                hash_inc.size(), st_mod.edit_to_ready_ms, st_grp.edit_to_ready_ms);
}

void test_pick_accuracy_and_debug_views(BenchGpuBudget& budget) {
    Engine::CreateParams cp{};
    cp.initial_width = 640;
    cp.initial_height = 360;
    cp.gpu_budget = &budget;
    Engine eng(cp);

    CameraView cam{};
    cam.ortho = true;
    cam.eye = {0.0f, 0.0f, -40.0f};
    cam.right = {1.0f, 0.0f, 0.0f};
    cam.up = {0.0f, 1.0f, 0.0f};
    cam.forward = {0.0f, 0.0f, 1.0f};
    cam.proj_scale_x = 32.0f;
    cam.proj_scale_y = 18.0f;
    cam.allow_void_solid = true;
    eng.set_camera(cam);
    eng.set_matcap(make_default_matcap());

    // Base plate z in [-6, 6], boss at x=-12 protruding to z=-10, cutout pocket at x=+12 reaching z=0
    const auto id_base = eng.add_edit(make_box_desc(48.0f, 24.0f, 12.0f, 0, 0, 0));
    const auto id_boss = eng.add_edit(make_box_desc(10.0f, 10.0f, 8.0f, -12.0f, 0.0f, -6.0f));
    const auto id_cut = eng.add_edit(make_cyl_desc(4.0f, 12.0f, 12.0f, 0.0f, -6.0f, Operation::Difference));
    // Cylinder along Y rotated to cut along Z
    EditDesc cut_rot = make_cyl_desc(4.0f, 12.0f, 12.0f, 0.0f, -6.0f, Operation::Difference);
    cut_rot.transform = sdf::make_transform({12.0f, 0.0f, -6.0f}, {0.70710678f, 0.0f, 0.0f, 0.70710678f}, 1.0f);
    require(eng.modify_edit(id_cut.value(), cut_rot).ok(), "rotate cylinder cut failed");

    eng.converge(640, 360, 16);

    // Center (0, 0) -> pixel (320, 180) hits base front face at z = -6, normal (0, 0, -1), edit == id_base
    const auto p_base = eng.pick(320, 180);
    require(p_base.ok(), "pick base center failed");
    require(p_base.value().edit == id_base.value(), "pick center should attribute to base plate");
    require(std::abs(p_base.value().point.z - (-6.0f)) < 1e-2f, "pick base z mismatch");
    require(p_base.value().normal.z < -0.95f, "pick base normal mismatch");

    // Boss center x = -12 -> nx = -12/32 = -0.375 -> px = 200, py = 180 -> hits z = -10, edit == id_boss
    const auto p_boss = eng.pick(200, 180);
    require(p_boss.ok(), "pick boss failed");
    require(p_boss.value().edit == id_boss.value(), "pick boss should attribute to boss edit");
    require(std::abs(p_boss.value().point.z - (-10.0f)) < 1e-2f, "pick boss z mismatch");
    require(p_boss.value().normal.z < -0.95f, "pick boss normal mismatch");

    // Cutout pocket center x = +12 -> nx = +12/32 = +0.375 -> px = 440, py = 180 -> hits floor at z = 0, edit == id_cut!
    const auto p_cut = eng.pick(440, 180);
    require(p_cut.ok(), "pick cut pocket failed");
    require(p_cut.value().edit == id_cut.value(), "pick cutout floor must attribute to subtracted cutter id_cut");
    require(std::abs(p_cut.value().point.z - 0.0f) < 2e-2f, "pick cutout z mismatch");
    require(p_cut.value().normal.z < -0.95f, "pick cutout floor normal mismatch");

    // Corner miss + out-of-bounds
    require(!eng.pick(5, 5).ok(), "corner pick should miss");
    require(!eng.pick(640, 360).ok(), "oob pick should error");

    // Verify dynamic resize + DebugView toggles without losing scene
    std::vector<uint8_t> clay_rgba, bricks_rgba;
    eng.set_debug_view(DebugView::Clay);
    eng.render(320, 180);
    eng.readback_frame(&clay_rgba);
    eng.set_debug_view(DebugView::FrameBricks);
    eng.render(320, 180);
    eng.readback_frame(&bricks_rgba);
    require(clay_rgba.size() == 320u * 180u * 4u && bricks_rgba.size() == clay_rgba.size(), "frame size mismatch");
    require(clay_rgba != bricks_rgba, "debug views should produce distinct outputs");

    std::printf("  PASS test_pick_accuracy_and_debug_views (base=%.2f, boss=%.2f, cut=%.2f)\n",
                float(p_base.value().point.z), float(p_boss.value().point.z), float(p_cut.value().point.z));
}

void test_g3_engine_single_edit_move_1440p(BenchGpuBudget& budget) {
    Engine::CreateParams cp{};
    cp.initial_width = 2560;
    cp.initial_height = 1440;
    cp.gpu_budget = &budget;
    Engine eng(cp);

    CameraView cam{};
    cam.ortho = true;
    cam.eye = {0.0f, 0.0f, -220.0f};
    cam.proj_scale_x = 100.0f;
    cam.proj_scale_y = 56.25f;
    cam.allow_void_solid = true;
    eng.set_camera(cam);
    eng.set_matcap(make_default_matcap());

    // 200 mm base + 998 fixed edits + 1 movable 20 mm edit (= 1000 edits total)
    require(eng.add_edit(make_box_desc(180.0f, 100.0f, 20.0f, 0.0f, 0.0f, 0.0f)).ok(), "add 200mm plate");
    for (int i = 0; i < 998; ++i) {
        const float px = -80.0f + static_cast<float>(i % 40) * 4.0f;
        const float py = -40.0f + static_cast<float>((i / 40) % 25) * 3.2f;
        require(eng.add_edit(make_box_desc(3.0f, 2.5f, 4.0f, px, py, -11.0f)).ok(), "add detail bump");
    }
    const auto mover = eng.add_edit(make_box_desc(20.0f, 20.0f, 20.0f, 0.0f, 0.0f, -15.0f, Operation::Union, BlendMode::Smooth, 1.0f));
    require(mover.ok(), "add movable 20mm part");

    eng.converge(2560, 1440, 24);

    std::vector<double> ready_ms;
    std::vector<double> render_ms;
    for (int step = 0; step < 12; ++step) {
        const float shift = -18.0f + static_cast<float>(step) * 3.2f;
        const auto patched = make_box_desc(20.0f, 20.0f, 20.0f, shift, 4.0f * std::sin(float(step)), -15.0f,
                                           Operation::Union, BlendMode::Smooth, 1.0f);
        require(eng.modify_edit(mover.value(), patched).ok(), "move 20mm part");
        eng.render(2560, 1440);
        const auto st = eng.stats();
        require(!st.fell_back_to_full, "G3 1440p edit move fell back to full");
        if (step >= 2) {
            ready_ms.push_back(st.edit_to_ready_ms);
            render_ms.push_back(st.render_gpu_ms);
        }
    }
    std::sort(ready_ms.begin(), ready_ms.end());
    std::sort(render_ms.begin(), render_ms.end());
    const double med_ready = ready_ms[ready_ms.size() / 2];
    const double med_render = render_ms[render_ms.size() / 2];
    std::printf("  PASS test_g3_engine_single_edit_move_1440p (med_edit_to_ready=%.3f ms, med_render=%.3f ms)\n",
                med_ready, med_render);
    if (med_ready > 2.0) {
        throw std::runtime_error("Engine G3 edit_to_ready_ms exceeded 2.0 ms target");
    }
    if (med_render > 4.0) {
        throw std::runtime_error("Engine G2 1440p render_gpu_ms exceeded 4.0 ms target");
    }
}

void test_pick_inset_and_undo_group_id_and_transform_underflow(BenchGpuBudget& budget) {
    Engine::CreateParams cp{};
    cp.initial_width = 640;
    cp.initial_height = 360;
    cp.gpu_budget = &budget;
    Engine eng(cp);

    // 1. BeginGroup + undo must restore last_group_id()
    require(eng.last_group_id() == 0u, "initial last_group_id should be 0");
    require(eng.begin_group(sdf::make_transform({0, 0, 0}, {0, 0, 0, 1}, 1.0f)).ok(), "begin_group 1");
    require(eng.last_group_id() == 1u, "last_group_id after begin 1");
    require(eng.end_group().ok(), "end_group 1");
    require(eng.undo().ok(), "undo end_group 1");
    require(eng.undo().ok(), "undo begin_group 1");
    require(eng.last_group_id() == 0u, "undo(begin_group) must restore prev last_group_id");

    // 2. Composed transform scale underflow rejection
    const Transform tiny = sdf::make_transform({0, 0, 0}, {0, 0, 0, 1}, 0.005f);
    require(eng.begin_group(tiny).ok(), "begin_group tiny scale");
    const uint32_t g_tiny = eng.last_group_id();
    require(!eng.begin_group(tiny).ok(), "nested 0.005*0.005 underflow group must be rejected");
    auto bad_scaled_edit = make_box_desc(10.0f, 10.0f, 10.0f, 0, 0, 0);
    bad_scaled_edit.transform = tiny;
    require(!eng.add_edit(bad_scaled_edit).ok(), "nested 0.005*0.005 underflow edit must be rejected");
    require(eng.end_group().ok(), "end_group tiny");
    // Reset scene cleanly
    require(eng.undo().ok() && eng.undo().ok(), "undo tiny group");
    (void)g_tiny;

    // 3. Pick causal attribution on Operation::Inset floor:
    // Root group wraps base Box (40x40x20 at z=0, front at z=-10) + Capsule(r=8 at z=-10) with Inset k=3.0 -> floor at z=-7.0
    require(eng.begin_group(sdf::make_transform({0, 0, 0}, {0, 0, 0, 1}, 1.0f)).ok(), "open group for Inset");
    const auto id_base = eng.add_edit(make_box_desc(40.0f, 40.0f, 20.0f, 0, 0, 0));
    require(id_base.ok(), "add base box");
    EditDesc inset_sphere{};
    inset_sphere.type = PrimitiveType::Capsule;
    inset_sphere.op = Operation::Inset;
    inset_sphere.blend = BlendMode::None;
    inset_sphere.blend_radius_k = 3.0f;
    inset_sphere.transform = sdf::make_transform({0, 0, -10.0f}, {0, 0, 0, 1}, 1.0f);
    inset_sphere.params[1] = -0.01f;
    inset_sphere.params[4] = 0.01f;
    inset_sphere.params[6] = 8.0f;
    const auto id_inset = eng.add_edit(inset_sphere);
    require(id_inset.ok(), "add Inset sphere");
    require(eng.end_group().ok(), "close Inset group");

    CameraView cam{};
    cam.ortho = true;
    cam.eye = {0.0f, 0.0f, -60.0f};
    cam.proj_scale_x = 32.0f;
    cam.proj_scale_y = 18.0f;
    cam.allow_void_solid = true;
    eng.set_camera(cam);
    eng.set_matcap(make_default_matcap());
    eng.converge(640, 360, 12);

    const auto p_inset = eng.pick(320, 180);
    require(p_inset.ok(), "pick on Inset floor failed");
    require(p_inset.value().edit == id_inset.value(), "pick on Inset floor must attribute to Inset edit, not base Box");
    require(std::abs(p_inset.value().point.z - (-7.0f)) < 5e-2f, "pick Inset floor z should be -7.0");
    std::printf("  PASS test_pick_inset_and_undo_group_id_and_transform_underflow (inset_z=%.2f)\n",
                float(p_inset.value().point.z));
}

void test_dirty_end_k_and_intersect_empty_transition_and_chamfer_fast(BenchGpuBudget& budget) {
    Engine::CreateParams cp{};
    cp.initial_width = 320;
    cp.initial_height = 180;
    cp.min_coarse_level = 4;
    cp.max_coarse_level = 5;
    cp.max_coarse_bricks = 16384;
    cp.coarse_domain_pad_mm = 2.0f;
    cp.gpu_budget = &budget;

    CameraView cam{};
    cam.ortho = true;
    cam.eye = {0.0f, 0.0f, -120.0f};
    cam.proj_scale_x = 40.0f;
    cam.proj_scale_y = 22.5f;
    cam.allow_void_solid = true;

    auto verify_matches_fresh = [&](Engine& live, const auto& build_expected, const char* tag) {
        const auto live_hash = live.test_only_hash_k4_bricks(4);
        Engine fresh(cp);
        fresh.set_camera(cam);
        fresh.set_matcap(make_default_matcap());
        build_expected(fresh);
        fresh.flush();
        const auto fresh_hash = fresh.test_only_hash_k4_bricks(4);
        require(!live_hash.empty() && live_hash == fresh_hash, tag);
    };

    Engine eng(cp);
    eng.set_camera(cam);
    eng.set_matcap(make_default_matcap());

    // 1. Base plate (60x40x16 -> [-30..30]x[-20..20]x[-8..8], encloses interior edits so coarse domain stays invariant)
    require(eng.add_edit(make_box_desc(60.0f, 40.0f, 16.0f, 0, 0, 0)).ok(), "add base");
    const auto cut_id = eng.add_edit(make_box_desc(8.0f, 8.0f, 12.0f, -12.0f, 0, -2.0f,
                                                   Operation::Difference, BlendMode::None, 0.0f));
    require(cut_id.ok(), "add cut");
    eng.flush();

    require(eng.modify_edit(cut_id.value(), make_box_desc(8.0f, 8.0f, 12.0f, -12.0f, 0, -2.0f,
                                                          Operation::Difference, BlendMode::Chamfer, 1.5f)).ok(),
            "toggle chamfer on");
    eng.flush();
    require(!eng.stats().fell_back_to_full, "toggling BlendMode::Chamfer should stay incremental (fallback=0)");

    // 2. Outer Difference group with End(k=4.0) + inner Intersect group starting EMPTY
    require(eng.begin_group(sdf::make_transform({10.0f, 0, 0}, {0, 0, 0, 1}, 1.0f),
                            Operation::Difference, BlendMode::Smooth, 4.0f).ok(), "begin G_diff");
    const uint32_t g_diff = eng.last_group_id();
    require(eng.add_edit(make_box_desc(7.0f, 7.0f, 10.0f, 0, 0, 0)).ok(), "add G_diff box");
    require(eng.begin_group(sdf::make_transform({0, 0, 0}, {0, 0, 0, 1}, 1.0f),
                            Operation::Intersect, BlendMode::None, 0.0f).ok(), "begin empty G_isect");
    require(eng.end_group().ok(), "end empty G_isect");
    require(eng.end_group().ok(), "end G_diff");
    eng.flush();

    // Move G_diff -> dirty End(k=4.0) expansion must keep k4 bricks identical to fresh build!
    require(eng.set_group_transform(g_diff, sdf::make_transform({12.0f, 2.0f, 0}, {0, 0, 0, 1}, 1.0f)).ok(),
            "move G_diff");
    eng.flush();
    verify_matches_fresh(eng, [](Engine& f) {
        f.add_edit(make_box_desc(60.0f, 40.0f, 16.0f, 0, 0, 0));
        f.add_edit(make_box_desc(8.0f, 8.0f, 12.0f, -12.0f, 0, -2.0f, Operation::Difference, BlendMode::Chamfer, 1.5f));
        f.begin_group(sdf::make_transform({12.0f, 2.0f, 0}, {0, 0, 0, 1}, 1.0f),
                      Operation::Difference, BlendMode::Smooth, 4.0f);
        f.add_edit(make_box_desc(7.0f, 7.0f, 10.0f, 0, 0, 0));
        f.end_group();
    }, "End(k=4.0) dirty expansion mismatch vs fresh Engine");

    // 3. Intersect empty -> non-empty transition via redo/add_edit inside Intersect-wrapped subtree
    Engine eng2(cp);
    eng2.set_camera(cam);
    eng2.set_matcap(make_default_matcap());
    require(eng2.begin_group(sdf::make_transform({0, 0, 0}, {0, 0, 0, 1}, 1.0f)).ok(), "wrap root");
    require(eng2.add_edit(make_box_desc(50.0f, 30.0f, 16.0f, 0, 0, 0)).ok(), "add wide slab");
    require(eng2.begin_group(sdf::make_transform({0, 0, 0}, {0, 0, 0, 1}, 1.0f),
                             Operation::Intersect, BlendMode::None, 0.0f).ok(), "open G_isect");
    const auto isect_child = eng2.add_edit(make_box_desc(8.0f, 8.0f, 12.0f, -10.0f, 0, 0));
    require(isect_child.ok(), "add edit in G_isect");
    require(eng2.end_group().ok(), "close G_isect");
    require(eng2.end_group().ok(), "close wrap");
    eng2.flush();

    // Remove the sole Intersect child -> G_isect transitions non-empty -> empty (unclips whole wide slab!)
    require(eng2.remove_edit(isect_child.value()).ok(), "remove sole G_isect child");
    eng2.flush();
    verify_matches_fresh(eng2, [](Engine& f) {
        f.begin_group(sdf::make_transform({0, 0, 0}, {0, 0, 0, 1}, 1.0f));
        f.add_edit(make_box_desc(50.0f, 30.0f, 16.0f, 0, 0, 0));
        f.end_group();
    }, "Intersect non-empty -> empty transition mismatch vs fresh Engine");

    // Undo removal -> G_isect transitions empty -> non-empty (re-clips wide slab!)
    require(eng2.undo().ok(), "undo remove sole G_isect child");
    eng2.flush();
    verify_matches_fresh(eng2, [](Engine& f) {
        f.begin_group(sdf::make_transform({0, 0, 0}, {0, 0, 0, 1}, 1.0f));
        f.add_edit(make_box_desc(50.0f, 30.0f, 16.0f, 0, 0, 0));
        f.begin_group(sdf::make_transform({0, 0, 0}, {0, 0, 0, 1}, 1.0f),
                      Operation::Intersect, BlendMode::None, 0.0f);
        f.add_edit(make_box_desc(8.0f, 8.0f, 12.0f, -10.0f, 0, 0));
        f.end_group();
        f.end_group();
    }, "Intersect empty -> non-empty transition mismatch vs fresh Engine");

    std::printf("  PASS test_dirty_end_k_and_intersect_empty_transition_and_chamfer_fast\n");
}

void test_operation_replace_and_materials(BenchGpuBudget& budget) {
    // 1. Bit-isolation invariant: shell u12 (bits 20..31) + material_id u16 (bits 0..15) + flags (bits 16..19)
    Edit shell_edit{};
    shell_edit.type = PrimitiveType::Box;
    shell_edit.params[0] = 20.0f;
    shell_edit.params[1] = 20.0f;
    shell_edit.params[2] = 20.0f;
    shell_edit.transform = sdf::make_transform({0, 0, 0}, {0, 0, 0, 1}, 1.0f);
    sdf_engine::set_edit_shell_half(shell_edit, 1.5f);
    EditMaterial max_mat{};
    max_mat.has_color = true;
    max_mat.has_pbr = true;
    max_mat.affect_color = true;
    max_mat.rgb = {210u, 85u, 40u};
    max_mat.material_id = 65535u;
    sdf_engine::pack_edit_material(shell_edit, max_mat);
    const float unpacked_shell = sdf_engine::unpack_shell_half_u12(shell_edit._pad[2]);
    const EditMaterial unpacked_mat = sdf_engine::unpack_edit_material(shell_edit);
    require(std::abs(unpacked_shell - 1.5f) < 0.02f, "shell bits corrupted by pack_edit_material");
    require(unpacked_mat.material_id == 65535u && unpacked_mat.has_color && unpacked_mat.has_pbr && unpacked_mat.affect_color,
            "material_id / flags corrupted by shell bits");
    const float d_center = sdf::eval_primitive_world_edit(
        shell_edit.type, {0.0f, 0.0f, 0.0f}, shell_edit.transform, shell_edit.params, shell_edit._pad[2]);
    require(d_center > 5.0f, "shell cavity distance broken when material bits maxed");

    // 2. Operation::Replace: pure material/color inlay without altering geometry + Engine::pick replace_edit + zero-dirty set_materials
    Engine::CreateParams cp{};
    cp.initial_width = 640;
    cp.initial_height = 360;
    cp.gpu_budget = &budget;
    Engine eng(cp);

    CameraView cam{};
    cam.ortho = true;
    cam.eye = {0.0f, 0.0f, -40.0f};
    cam.right = {1.0f, 0.0f, 0.0f};
    cam.up = {0.0f, 1.0f, 0.0f};
    cam.forward = {0.0f, 0.0f, 1.0f};
    cam.proj_scale_x = 32.0f;
    cam.proj_scale_y = 18.0f;
    cam.allow_void_solid = true;
    eng.set_camera(cam);
    eng.set_matcap(make_default_matcap());
    eng.set_debug_view(DebugView::Shaded);

    EditDesc plate = make_box_desc(48.0f, 24.0f, 12.0f, 0.0f, 0.0f, 0.0f);
    plate.material.has_color = true;
    plate.material.has_pbr = true;
    plate.material.affect_color = true;
    plate.material.rgb = {220u, 45u, 45u};
    plate.material.rough = 0.55f;
    plate.material.material_id = 0u;
    const auto id_plate = eng.add_edit(plate);
    require(id_plate.ok(), "add base plate failed");

    // Replace stripe centered at (0, 0, -6) protruding in front of plate without changing surface Z = -6.0f
    EditDesc rep = make_box_desc(10.0f, 24.0f, 6.0f, 0.0f, 0.0f, -6.0f, Operation::Replace, BlendMode::None, 0.0f);
    rep.material.has_color = true;
    rep.material.has_pbr = true;
    rep.material.affect_color = true;
    rep.material.rgb = {35u, 90u, 235u};
    rep.material.rough = 0.12f;
    rep.material.material_id = 1u;
    const auto id_rep = eng.add_edit(rep);
    require(id_rep.ok(), "add replace edit failed");

    eng.converge(640, 360, 16);

    // Pick inside Replace stripe: surface stays at z = -6.0f, edit = id_plate, replace_edit = id_rep
    const auto pk_rep = eng.pick(320, 180);
    require(pk_rep.ok(), "pick inside Replace zone failed");
    require(std::abs(pk_rep.value().point.z - (-6.0f)) < 1e-2f, "Replace altered geometry Z!");
    require(pk_rep.value().edit == id_plate.value(), "Replace geometric edit should remain base plate");
    require(pk_rep.value().replace_edit == id_rep.value(), "Replace overlay should report replace_edit = id_rep");

    // Pick outside Replace stripe at x = -16 (px = 160): replace_edit = 0
    const auto pk_out = eng.pick(160, 180);
    require(pk_out.ok() && pk_out.value().edit == id_plate.value() && pk_out.value().replace_edit == 0u,
            "Pick outside Replace zone must have replace_edit == 0");

    std::vector<uint8_t> rgba_before;
    eng.readback_frame(&rgba_before);
    auto px_rgb = [](const std::vector<uint8_t>& buf, uint32_t x, uint32_t y) {
        const size_t i = (size_t(y) * 640u + x) * 4u;
        return std::array<int, 3>{buf[i + 0], buf[i + 1], buf[i + 2]};
    };
    const auto c_rep = px_rgb(rgba_before, 320u, 180u);
    const auto c_out = px_rgb(rgba_before, 160u, 180u);
    require(c_rep[2] > c_rep[0] + 50 && c_out[0] > c_out[2] + 50,
            "Replace region should render blue while base plate renders red");

    // Update rich material shader table (Chrome/Clearcoat + Emissive Yellow AlbedoOverride) with ZERO brick rebake!
    std::array<MaterialShaderDesc, 2> mats{};
    mats[0].shader_type = MaterialShaderType::StandardPBR;
    mats[0].roughness = 0.55f;
    mats[1].shader_type = MaterialShaderType::Emissive;
    mats[1].proc_mode = MaterialProcMode::Checker;
    mats[1].flags = SDF_MFLAG_TRIPLANAR | SDF_MFLAG_DUAL_COLOR | SDF_MFLAG_ALBEDO_OVERRIDE;
    mats[1].albedo_rgb = {0.98f, 0.90f, 0.12f};
    mats[1].albedo_override = 1.0f;
    mats[1].secondary_rgb = {0.10f, 0.92f, 0.35f};
    mats[1].emission = 2.4f;
    mats[1].proc_scale = 0.35f;
    mats[1].proc_strength = 0.8f;

    const auto st_before = eng.stats();
    eng.set_materials(mats);
    require(eng.material_count() == 2u, "material_count mismatch");
    eng.render(640, 360);
    const auto st_mat = eng.stats();
    require(st_mat.dirty_boxes == st_before.dirty_boxes &&
            st_mat.dirty_jobs == st_before.dirty_jobs &&
            st_mat.edit_to_ready_ms == st_before.edit_to_ready_ms,
            "set_materials must not trigger dirty brick rebake");

    // Also verify apply_compiled_scene with only material table update reports zero dirty rebake
    {
        std::vector<Edit> edits;
        std::vector<Engine::EditID> eids;
        std::vector<sdf::BrickInstruction> inst;
        auto push_ed = [&](const EditDesc& d, Engine::EditID eid) {
            Edit e{};
            e.type = d.type;
            e.op = d.op;
            e.blend = d.blend;
            e.blend_radius_k = d.blend_radius_k;
            e.transform = d.transform;
            std::copy(std::begin(d.params), std::end(d.params), std::begin(e.params));
            sdf_engine::set_edit_shell_half(e, d.shell_half_mm);
            sdf_engine::pack_edit_material(e, d.material);
            inst.push_back({sdf::BrickInstructionKind::Edit, static_cast<uint32_t>(edits.size()), d.op, d.blend, d.blend_radius_k});
            edits.push_back(e);
            eids.push_back(eid);
        };
        push_ed(plate, id_plate.value());
        push_ed(rep, id_rep.value());

        Engine::CompiledSceneInput csi1{edits, eids, inst, {}, mats};
        require(eng.apply_compiled_scene(csi1).ok(), "first apply_compiled_scene failed");

        auto mats2 = mats;
        mats2[1].emission = 2.8f;
        mats2[1].proc_scale = 0.45f;
        Engine::CompiledSceneInput csi2{edits, eids, inst, {}, mats2};
        require(eng.apply_compiled_scene(csi2).ok(), "second apply_compiled_scene with materials failed");
        const auto st_sync = eng.stats();
        require(st_sync.dirty_boxes == 0u && st_sync.dirty_jobs == 0u && !st_sync.fell_back_to_full,
                "apply_compiled_scene with identical edits and new materials must keep dirty == 0");
    }

    eng.render(640, 360);
    std::vector<uint8_t> rgba_after;
    eng.readback_frame(&rgba_after);
    const auto c_rep_after = px_rgb(rgba_after, 320u, 180u);
    const auto c_out_after = px_rgb(rgba_after, 160u, 180u);
    require(c_rep_after[0] > c_rep_after[2] + 80 || c_rep_after[1] > c_rep_after[2] + 80,
            "gMaterials rich shader + albedo override must update Replace pixel live");
    require(std::abs(c_out_after[0] - c_out[0]) < 12, "material slot 0 should stay untouched outside Replace");

    std::printf("  PASS test_operation_replace_and_materials (shell=%.3f, pick_rep=%u, dirty=%u, before=(%d,%d,%d), after=(%d,%d,%d))\n",
                unpacked_shell, pk_rep.value().replace_edit, 0u,
                c_rep[0], c_rep[1], c_rep[2], c_rep_after[0], c_rep_after[1], c_rep_after[2]);
}

void test_progressive_path_render_glass_ibl_oidn(BenchGpuBudget& budget) {
    Engine::CreateParams cp{};
    cp.initial_width = 320;
    cp.initial_height = 180;
    cp.gpu_budget = &budget;
    Engine eng(cp);

    CameraView cam{};
    cam.ortho = false;
    cam.eye = {0.0f, -42.0f, 8.0f};
    cam.right = {1.0f, 0.0f, 0.0f};
    cam.up = {0.0f, 0.0f, 1.0f};
    cam.forward = {0.0f, 1.0f, 0.0f};
    cam.proj_scale_x = 0.72f * (320.0f / 180.0f);
    cam.proj_scale_y = 0.72f;
    cam.near_t = 0.1f;
    cam.far_t = 500.0f;
    cam.allow_void_solid = true;
    eng.set_camera(cam);
    eng.set_matcap(make_default_matcap());

    auto set_mat = [](EditDesc& ed, uint8_t r, uint8_t g, uint8_t b, float rough, float metal, float ior, uint16_t mid) {
        ed.material.rgb = {r, g, b};
        ed.material.rough = rough;
        ed.material.metal = metal;
        ed.material.ior = ior;
        ed.material.material_id = mid;
        ed.material.has_color = true;
        ed.material.has_pbr = true;
        ed.material.affect_color = true;
    };

    // Backdrop with saturated red/teal checker + foreground Glass sphere + Metallic torus + SSS cylinder
    EditDesc wall = make_box_desc(36.0f, 4.0f, 22.0f, 0.0f, 18.0f, 4.0f);
    set_mat(wall, 230u, 80u, 60u, 0.45f, 0.0f, 1.5f, 0u);
    require(eng.add_edit(wall).ok(), "add wall failed");

    EditDesc glass_sphere{};
    glass_sphere.type = PrimitiveType::Ellipsoid;
    glass_sphere.op = Operation::Union;
    glass_sphere.transform = sdf::make_transform({0.0f, 0.0f, 2.0f}, {0, 0, 0, 1}, 1.0f);
    glass_sphere.params[0] = 8.5f;
    glass_sphere.params[1] = 8.5f;
    glass_sphere.params[2] = 8.5f;
    set_mat(glass_sphere, 235u, 248u, 255u, 0.02f, 0.0f, 1.52f, 1u);
    require(eng.add_edit(glass_sphere).ok(), "add glass sphere failed");

    EditDesc sss_cyl = make_cyl_desc(4.5f, 7.0f, -13.0f, 2.0f, 0.0f);
    set_mat(sss_cyl, 240u, 150u, 110u, 0.28f, 0.0f, 1.44f, 2u);
    require(eng.add_edit(sss_cyl).ok(), "add sss cyl failed");

    EditDesc chrome_torus{};
    chrome_torus.type = PrimitiveType::Torus;
    chrome_torus.op = Operation::Union;
    chrome_torus.transform = sdf::make_transform({13.0f, 2.0f, 2.0f}, {0.7071f, 0.0f, 0.0f, 0.7071f}, 1.0f);
    chrome_torus.params[0] = 5.5f;
    chrome_torus.params[1] = 1.8f;
    set_mat(chrome_torus, 242u, 232u, 210u, 0.04f, 1.0f, 2.5f, 3u);
    require(eng.add_edit(chrome_torus).ok(), "add chrome torus failed");

    std::array<MaterialShaderDesc, 4> mats{};
    mats[0].shader_type = MaterialShaderType::StandardPBR;
    mats[0].proc_mode = MaterialProcMode::Checker;
    mats[0].flags = SDF_MFLAG_TRIPLANAR | SDF_MFLAG_DUAL_COLOR | SDF_MFLAG_ALBEDO_OVERRIDE;
    mats[0].albedo_rgb = {0.92f, 0.14f, 0.14f};
    mats[0].secondary_rgb = {0.10f, 0.85f, 0.78f};
    mats[0].albedo_override = 1.0f;
    mats[0].proc_scale = 0.22f;
    mats[0].proc_strength = 0.9f;

    mats[1].shader_type = MaterialShaderType::Glass;
    mats[1].roughness = 0.02f;
    mats[1].ior = 1.52f;
    mats[1].tint_rgb = {0.88f, 0.96f, 1.0f};
    mats[1].albedo_rgb = {0.92f, 0.98f, 1.0f};
    mats[1].albedo_override = 1.0f;

    mats[2].shader_type = MaterialShaderType::Subsurface;
    mats[2].roughness = 0.25f;
    mats[2].sss_radius = 4.0f;
    mats[2].albedo_rgb = {0.95f, 0.45f, 0.35f};
    mats[2].secondary_rgb = {1.0f, 0.22f, 0.12f};
    mats[2].albedo_override = 1.0f;

    mats[3].shader_type = MaterialShaderType::AnisoMetal;
    mats[3].roughness = 0.03f;
    mats[3].metallic = 1.0f;
    mats[3].albedo_rgb = {0.96f, 0.82f, 0.48f};
    mats[3].albedo_override = 1.0f;
    eng.set_materials(mats);

    RenderEnvDesc env{};
    env.max_bounces = 4u;
    env.target_spp = 16u;
    env.enable_ground = 1u;
    env.tone_map_aces = 1u;
    env.bloom_intensity = 0.12f;
    env.exposure_ev = 0.25f;
    const std::filesystem::path hdr_path =
        "M:/Neyrosety/Conept-Art-3D-Modeler/Protoype/Magical/MagicaCSG-Demo/MagicaCSG-Demo/asset/ibl/venice_sunset_1k.hdr";
    std::string hdr_err;
    const bool has_hdr = std::filesystem::exists(hdr_path) && eng.load_ibl_hdr(hdr_path, &hdr_err);
    if (std::filesystem::exists(hdr_path)) {
        require(has_hdr, ("load_ibl_hdr failed: " + hdr_err).c_str());
        env.env_mode = 1u;
        env.ibl_intensity = 1.35f;
    } else {
        env.env_mode = 0u;
    }
    eng.set_render_env(env);
    eng.set_debug_view(DebugView::PathRender);
    std::printf("  [wave2] calling render #1 (lazy path PSO + trace)...\n");

    for (uint32_t s = 1u; s <= 4u; ++s) {
        eng.render(320, 180);
        std::printf("  [wave2] rendered spp=%u\n", eng.path_sample_count());
        require(eng.path_sample_count() == s, "progressive sample count mismatch");
    }
    require(eng.stats().path_spp == 4u, "stats().path_spp mismatch");

    std::vector<uint8_t> rgba4;
    eng.readback_frame(&rgba4);
    require(rgba4.size() == size_t(320u) * 180u * 4u, "readback size mismatch");

    // Center pixel hits refractive glass sphere over red/teal backdrop (must have bright non-zero variation!)
    const size_t cidx = (90u * 320u + 160u) * 4u;
    const int lum_center = rgba4[cidx + 0] + rgba4[cidx + 1] + rgba4[cidx + 2];
    require(lum_center > 45, "Refractive Glass center rendered too dark");

    // Post-process exposure change must NOT reset progressive sample count!
    env.exposure_ev = 1.15f;
    eng.set_render_env(env);
    require(eng.path_sample_count() == 4u, "exposure_ev should not reset path accumulation");
    eng.render(320, 180);
    require(eng.path_sample_count() == 5u, "path_sample_count should advance to 5 without reset");

    bool oidn_ran = false;
    if (eng.oidn_available()) {
        std::string oerr;
        oidn_ran = eng.run_oidn_denoise(&oerr);
        require(oidn_ran, ("run_oidn_denoise failed: " + oerr).c_str());
        require(eng.stats().oidn_applied, "oidn_applied flag should be true after run_oidn_denoise");
    }

    // Scene geometry / material update resets accumulation back to 1 on next render
    mats[0].proc_scale = 0.30f;
    eng.set_materials(mats);
    eng.render(320, 180);
    require(eng.path_sample_count() == 1u, "Material edit must reset progressive accumulation");

    std::printf("  PASS test_progressive_path_render_glass_ibl_oidn (hdr=%d, center_lum=%d, oidn=%d [%s])\n",
                has_hdr ? 1 : 0, lum_center, oidn_ran ? 1 : 0, eng.oidn_status().c_str());
}

void test_contour2d_concave_hole_extrude_and_revolve(BenchGpuBudget& budget) {
    // Concave C-shape [-10,10]^2 with notch [0,10]x(-3,3) + interior square hole [-7,-3]x[-4,4], plus Revolve Y ring.
    std::vector<ContourSegGPU> segs = {
        {-10.0f, -10.0f,  10.0f, -10.0f},
        { 10.0f, -10.0f,  10.0f,  -3.0f},
        { 10.0f,  -3.0f,   0.0f,  -3.0f},
        {  0.0f,  -3.0f,   0.0f,   3.0f},
        {  0.0f,   3.0f,  10.0f,   3.0f},
        { 10.0f,   3.0f,  10.0f,  10.0f},
        { 10.0f,  10.0f, -10.0f,  10.0f},
        {-10.0f,  10.0f, -10.0f, -10.0f},
        // Hole loop inside left spine
        { -7.0f,  -4.0f,  -3.0f,  -4.0f},
        { -3.0f,  -4.0f,  -3.0f,   4.0f},
        { -3.0f,   4.0f,  -7.0f,   4.0f},
        { -7.0f,   4.0f,  -7.0f,  -4.0f},
        // Revolve Y square cross section [-2,2]^2 at rev_r=7
        { -2.0f,  -2.0f,   2.0f,  -2.0f},
        {  2.0f,  -2.0f,   2.0f,   2.0f},
        {  2.0f,   2.0f,  -2.0f,   2.0f},
        { -2.0f,   2.0f,  -2.0f,  -2.0f},
    };
    {
        sdf::ScopedContourTable scope(segs);
        const float p_ext[8]{0.0f, 12.0f, 8.0f, 0.3f, 20.0f, 20.0f, 0.0f, 0.0f};
        require(sdf::eval_primitive(PrimitiveType::Contour2D, {-8.5f, 0.0f, 0.0f}, p_ext) < -0.5f,
                "Contour2D left spine must be solid negative");
        require(sdf::eval_primitive(PrimitiveType::Contour2D, {-5.0f, 0.0f, 0.0f}, p_ext) > 0.5f,
                "Contour2D interior hole must be positive");
        require(sdf::eval_primitive(PrimitiveType::Contour2D, { 5.0f, 0.0f, 0.0f}, p_ext) > 1.5f,
                "Contour2D concave notch must be positive");
        require(sdf::eval_primitive(PrimitiveType::Contour2D, { 5.0f, 6.5f, 0.0f}, p_ext) < -1.5f,
                "Contour2D upper arm must be solid negative");
        const float p_rev[8]{12.0f, 4.0f, 4.0f, 0.25f, 4.0f, 4.0f, 7.0f, 10.0f};
        require(sdf::eval_primitive(PrimitiveType::Contour2D, { 7.0f, 0.0f, 0.0f}, p_rev) < -1.5f,
                "Contour2D Revolve Y core ring must be solid negative");
        require(sdf::eval_primitive(PrimitiveType::Contour2D, { 0.0f, 0.0f, 0.0f}, p_rev) > 3.0f,
                "Contour2D Revolve Y center bore must be positive");
    }

    Engine::CreateParams cp{};
    cp.initial_width = 640u;
    cp.initial_height = 360u;
    cp.gpu_budget = &budget;
    Engine eng(cp);
    eng.set_matcap(make_default_matcap());
    eng.set_debug_view(DebugView::Shaded);

    std::vector<Edit> edits(2);
    edits[0].type = PrimitiveType::Contour2D;
    edits[0].op = Operation::Union;
    edits[0].transform = sdf::make_transform({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}, 1.0f);
    edits[0].params[0] = 0.0f; edits[0].params[1] = 12.0f; edits[0].params[2] = 8.0f; edits[0].params[3] = 0.3f;
    edits[0].params[4] = 20.0f; edits[0].params[5] = 20.0f; edits[0].params[6] = 0.0f; edits[0].params[7] = 0.0f;
    EditMaterial m0{}; m0.rgb = {232u, 136u, 68u}; m0.has_color = true; m0.affect_color = true;
    pack_edit_material(edits[0], m0);

    edits[1].type = PrimitiveType::Contour2D;
    edits[1].op = Operation::Union;
    edits[1].transform = sdf::make_transform({18.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}, 1.0f);
    edits[1].params[0] = 12.0f; edits[1].params[1] = 4.0f; edits[1].params[2] = 4.0f; edits[1].params[3] = 0.25f;
    edits[1].params[4] = 4.0f; edits[1].params[5] = 4.0f; edits[1].params[6] = 7.0f; edits[1].params[7] = 10.0f;
    EditMaterial m1{}; m1.rgb = {85u, 187u, 34u}; m1.has_color = true; m1.affect_color = true;
    pack_edit_material(edits[1], m1);

    const std::array<EditID, 2> eids{101u, 102u};
    const std::array<sdf::BrickInstruction, 2> ins{
        sdf::BrickInstruction{sdf::BrickInstructionKind::Edit, 0u, Operation::Union, BlendMode::None, 0.0f},
        sdf::BrickInstruction{sdf::BrickInstructionKind::Edit, 1u, Operation::Union, BlendMode::None, 0.0f},
    };
    Engine::CompiledSceneInput csi{};
    csi.world_edits = edits;
    csi.gpu_to_edit_id = eids;
    csi.instructions = ins;
    csi.contours = segs;
    require(eng.apply_compiled_scene(csi).ok(), "apply_compiled_scene Contour2D must succeed");
    require(eng.contour_count() == 16u, "contour_count must be 16");

    CameraView cam{};
    cam.eye = {0.0f, 0.0f, -40.0f};
    cam.right = {1.0f, 0.0f, 0.0f};
    cam.up = {0.0f, 1.0f, 0.0f};
    cam.forward = {0.0f, 0.0f, 1.0f};
    cam.proj_scale_x = 0.5f * (640.0f / 360.0f);
    cam.proj_scale_y = 0.5f;
    eng.set_camera(cam);
    eng.converge(640u, 360u, 24u);

    const auto p_spine = eng.pick(235u, 180u);
    require(p_spine.ok() && p_spine.value().edit == 101u, "Contour2D pick must hit solid C spine");
    const auto p_hole = eng.pick(270u, 180u);
    require(!p_hole.ok(), "Contour2D pick through interior hole must miss");
    const auto p_notch = eng.pick(370u, 180u);
    require(!p_notch.ok(), "Contour2D pick through concave notch must miss");
    const auto p_arm = eng.pick(370u, 115u);
    require(p_arm.ok() && p_arm.value().edit == 101u, "Contour2D pick must hit upper concave arm");
    const auto p_rev_ring = eng.pick(570u, 180u);
    require(p_rev_ring.ok() && p_rev_ring.value().edit == 102u, "Contour2D pick must hit Revolve Y ring");

    const std::string obj_path = "M:/Neyrosety/Conept-Art-3D-Modeler/.work/tmp/test_contour2d.obj";
    const auto exp = eng.export_obj(obj_path);
    require(exp.ok() && exp.value().triangle_count > 200u, "Contour2D OBJ export must succeed with triangles");

    // Incremental contour update (shrink hole, trigger same_topology_and_ops false + dirty rebuild)
    segs[9].ax = -4.0f; segs[10].ax = -4.0f; segs[10].bx = -4.0f; segs[11].ax = -4.0f;
    csi.contours = segs;
    require(eng.apply_compiled_scene(csi).ok(), "Incremental Contour2D contour edit must succeed");
    eng.converge(640u, 360u, 16u);
    const auto p_filled = eng.pick(282u, 180u);
    require(p_filled.ok() && p_filled.value().edit == 101u, "Shrunken hole reveals solid spine on pick");

    std::printf("  PASS test_contour2d_concave_hole_extrude_and_revolve (tris=%llu)\n",
                static_cast<unsigned long long>(exp.value().triangle_count));

    // Reuse initialized Engine for TubeCurve Hollow Square + SmoothWave ribs GPU pick & OBJ export
    {
        const uint32_t flags23 = 3u | ((4u - 3u) << 3u) | (1u << 9u);
        std::vector<ContourSegGPU> tc_contours;
        tc_contours.push_back({static_cast<float>(flags23), 1.0f, 0.14f, 1.5f});
        tc_contours.push_back({4.0f, 0.6f, 0.50f, 24.0f});
        tc_contours.push_back({0.0f, 0.0f, 0.0f, 0.0f});
        const uint32_t span_start = static_cast<uint32_t>(tc_contours.size());
        tc_contours.push_back({-12.0f, 0.0f, 0.0f, 6.0f});
        tc_contours.push_back({12.0f, 0.0f, 0.0f, 6.0f});
        tc_contours.push_back({0.0f, 1.0f, 0.0f, 0.0f});
        tc_contours.push_back({24.0f, 0.0f, 0.0f, 0.0f});

        std::vector<Edit> tc_edits(1);
        tc_edits[0].type = PrimitiveType::TubeCurve;
        tc_edits[0].op = Operation::Union;
        tc_edits[0].blend = BlendMode::None;
        tc_edits[0].transform = sdf::make_transform({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f, 1.0f}, 1.0f);
        tc_edits[0].params[0] = static_cast<float>(span_start);
        tc_edits[0].params[1] = 4.0f;
        tc_edits[0].params[2] = 14.0f;
        tc_edits[0].params[3] = 8.0f;
        tc_edits[0].params[4] = 8.0f;
        tc_edits[0].params[5] = 0.0f;
        tc_edits[0].params[6] = 3.0f;
        tc_edits[0].params[7] = 961.0f;
        EditMaterial tm{};
        tm.rgb = {96u, 180u, 224u};
        tm.has_color = true;
        tm.affect_color = true;
        pack_edit_material(tc_edits[0], tm);

        const std::array<EditID, 1> tc_eids{201u};
        const std::array<sdf::BrickInstruction, 1> tc_ins{
            sdf::BrickInstruction{sdf::BrickInstructionKind::Edit, 0u, Operation::Union, BlendMode::None, 0.0f},
        };
        Engine::CompiledSceneInput tc_csi{};
        tc_csi.world_edits = tc_edits;
        tc_csi.gpu_to_edit_id = tc_eids;
        tc_csi.instructions = tc_ins;
        tc_csi.contours = tc_contours;
        require(eng.apply_compiled_scene(tc_csi).ok(), "TubeCurve scene submit must succeed");

        CameraView tcam{};
        tcam.eye = {-32.0f, 0.0f, 0.0f};
        tcam.right = {0.0f, 0.0f, -1.0f};
        tcam.up = {0.0f, 1.0f, 0.0f};
        tcam.forward = {1.0f, 0.0f, 0.0f};
        tcam.proj_scale_x = 0.45f * (640.0f / 360.0f);
        tcam.proj_scale_y = 0.45f;
        eng.set_camera(tcam);
        eng.converge(640u, 360u, 24u);

        const auto p_bore = eng.pick(320u, 180u);
        require(!p_bore.ok(), "Hollow TubeCurve center bore pick must pass straight through");
        const auto p_wall = eng.pick(320u, 125u);
        require(p_wall.ok() && p_wall.value().edit == 201u, "Hollow TubeCurve upper wall pick must hit edit 201");

        const std::string tc_obj = "M:/Neyrosety/Conept-Art-3D-Modeler/.work/tmp/test_tubecurve.obj";
        const auto tc_exp = eng.export_obj(tc_obj);
        require(tc_exp.ok() && tc_exp.value().triangle_count > 400u, "TubeCurve OBJ export must produce watertight mesh");
        std::printf("  PASS test_tubecurve_gpu_custom_profile_and_obj_export (tris=%llu)\n",
                    static_cast<unsigned long long>(tc_exp.value().triangle_count));
    }
}

} // namespace

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    return run_guarded_bench([](BenchGpuBudget& budget) -> int {
        std::printf("[engine_api_test] Running S6.4 public Engine API tests...\n");
        test_validation_rejects_degenerate();
        test_lifecycle_groups_undo_redo_g5_determinism(budget);
        test_pick_accuracy_and_debug_views(budget);
        test_g3_engine_single_edit_move_1440p(budget);
        test_pick_inset_and_undo_group_id_and_transform_underflow(budget);
        test_dirty_end_k_and_intersect_empty_transition_and_chamfer_fast(budget);
        test_operation_replace_and_materials(budget);
        test_progressive_path_render_glass_ibl_oidn(budget);
        test_contour2d_concave_hole_extrude_and_revolve(budget);
        std::printf("ENGINE_API_TESTS_ALL_PASSED\n");
        return 0;
    });
}
