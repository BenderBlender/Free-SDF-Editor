#include "pen_stroke_machine.h"
#include "doc/document_compiler.h"

#include <algorithm>
#include <cmath>

namespace sdf_studio::input {

namespace {

float dot3(const std::array<float, 3>& a, const std::array<float, 3>& b) noexcept {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

bool ray_plane_intersect(const std::array<float, 3>& ray_o,
                         const std::array<float, 3>& ray_d,
                         const std::array<float, 3>& plane_pt,
                         const std::array<float, 3>& plane_n,
                         float max_t,
                         std::array<float, 3>* out_pt) noexcept {
    const float denom = dot3(ray_d, plane_n);
    if (std::abs(denom) < 1e-5f) return false;
    const std::array<float, 3> diff{plane_pt[0] - ray_o[0], plane_pt[1] - ray_o[1], plane_pt[2] - ray_o[2]};
    const float t = dot3(diff, plane_n) / denom;
    if (!std::isfinite(t) || t < 0.05f || t > max_t) return false;
    *out_pt = {ray_o[0] + t * ray_d[0], ray_o[1] + t * ray_d[1], ray_o[2] + t * ray_d[2]};
    return true;
}

} // namespace

float PenStrokeMachine::pressure_to_radius(float pressure) const noexcept {
    const float lo = std::clamp(cfg_.min_radius_mm, 0.05f, 32.0f);
    const float hi = std::max(lo, std::clamp(cfg_.max_radius_mm, 0.05f, 64.0f));
    const float p = std::clamp(pressure, 0.0f, 1.0f);
    const float curved = (p > 0.0f) ? std::pow(p, std::clamp(cfg_.pressure_gamma, 0.2f, 3.0f)) : 0.0f;
    return lo + curved * (hi - lo);
}

bool PenStrokeMachine::eval_sample_world(const PenPointerEvent& ev,
                                         sdf_engine::Engine& engine,
                                         const StudioCamera& camera,
                                         const StudioViewportRect& vp_rect,
                                         std::array<float, 3>* out_pos,
                                         bool* out_used_fallback,
                                         bool force_pick_surface) {
    *out_used_fallback = false;
    if (!vp_rect.valid()) return false;
    const uint32_t ew = engine.output_width();
    const uint32_t eh = engine.output_height();
    if (ew == 0u || eh == 0u) return false;

    uint32_t px = 0u, py = 0u;
    const bool inside_vp = viewport_to_engine_pixel(vp_rect, ew, eh, ev.client_x, ev.client_y, px, py);
    const float cx = std::clamp(ev.client_x, vp_rect.x, vp_rect.x + vp_rect.w - 0.5f);
    const float cy = std::clamp(ev.client_y, vp_rect.y, vp_rect.y + vp_rect.h - 0.5f);
    if (!inside_vp) {
        viewport_to_engine_pixel(vp_rect, ew, eh, cx, cy, px, py);
    }

    if (!cfg_.lock_hit_plane || force_pick_surface) {
        const auto hit = engine.pick_surface_fast(px, py);
        if (hit.ok()) {
            const auto& pt = hit.value().point;
            *out_pos = {static_cast<float>(pt.x), static_cast<float>(pt.y), static_cast<float>(pt.z)};
            plane_origin_ = *out_pos;
            return true;
        }
    }

    const auto cam_view = camera.to_camera_view(ew, eh);
    const auto ray = screen_ray(cam_view, vp_rect, cx, cy);
    if (ray_plane_intersect(ray.o, ray.d, plane_origin_, plane_normal_, cam_view.far_t, out_pos)) {
        *out_used_fallback = true;
        return true;
    }
    return false;
}

PenFinishResult PenStrokeMachine::process_events(std::span<const PenPointerEvent> events,
                                                 sdf_engine::Engine& engine,
                                                 const StudioCamera& camera,
                                                 const StudioViewportRect& vp_rect,
                                                 doc::SceneDocument& doc,
                                                 doc::StudioHistory& history,
                                                 doc::SelectionState& sel,
                                                 bool ui_blocking,
                                                 std::string* out_error) {
    PenFinishResult last_finish{};
    if (events.empty()) return last_finish;

    if (active_ && ui_blocking) {
        return force_end(engine, doc, history, sel, out_error);
    }

    std::vector<sdf_engine::StrokeSample> batched_samples;
    batched_samples.reserve(events.size());

    auto sync_live_paint = [&]() {
        if (!active_paint_) return;
        std::vector<sdf_engine::PaintStamp> live = base_paint_stamps_;
        if (world_doc_samples_.size() == 1u) {
            const auto& ws = world_doc_samples_[0];
            live.push_back(sdf_engine::make_paint_stamp(
                ws.p, ws.p, ws.r, cfg_.paint_softness, stroke_rgb_, cfg_.paint_opacity,
                cfg_.paint_rough, cfg_.paint_metal, cfg_.paint_affect_pbr));
        } else {
            for (size_t si = 0; si + 1u < world_doc_samples_.size(); ++si) {
                const auto& a = world_doc_samples_[si];
                const auto& b = world_doc_samples_[si + 1u];
                const float rm = 0.5f * (a.r + b.r);
                live.push_back(sdf_engine::make_paint_stamp(
                    a.p, b.p, rm, cfg_.paint_softness, stroke_rgb_, cfg_.paint_opacity,
                    cfg_.paint_rough, cfg_.paint_metal, cfg_.paint_affect_pbr));
            }
        }
        engine.set_paint_stamps(live);
    };

    auto flush_batch = [&]() {
        if (active_paint_) {
            sync_live_paint();
            batched_samples.clear();
            return;
        }
        if (batched_samples.empty()) return;
        const auto res = engine.add_stroke_samples(batched_samples);
        batched_samples.clear();
        if (!res.ok() && out_error) {
            *out_error = res.error();
        }
    };

    for (const auto& ev : events) {
        if (ev.kind == PenPointerEvent::Kind::Down) {
            if (!cfg_.enabled || ui_blocking || !vp_rect.contains(ev.client_x, ev.client_y)) {
                continue;
            }
            if (active_) {
                last_finish = force_end(engine, doc, history, sel, out_error);
            }

            const uint32_t ew = engine.output_width();
            const uint32_t eh = engine.output_height();
            const auto cam_view = camera.to_camera_view(std::max(1u, ew), std::max(1u, eh));
            plane_origin_ = camera.target();
            plane_normal_ = {-cam_view.forward[0], -cam_view.forward[1], -cam_view.forward[2]};

            before_doc_ = doc;
            before_sel_ = sel;
            world_doc_samples_.clear();
            fallback_plane_hits_ = 0u;
            has_last_doc_pt_ = false;
            started_on_surface_ = false;
            down_client_x_ = ev.client_x;
            down_client_y_ = ev.client_y;
            max_drag_px_ = 0.0f;
            active_paint_ = cfg_.paint_only;
            active_subtract_ = !active_paint_ && (cfg_.default_subtract || ev.barrel_or_eraser || ev.alt_held);
            target_obj_id_ = sel.object_id;

            std::array<float, 3> p0{};
            bool fb = false;
            if (!eval_sample_world(ev, engine, camera, vp_rect, &p0, &fb, true) ||
                (fb && (active_paint_ || !cfg_.allow_air_sculpt))) {
                active_paint_ = false;
                last_finish.finished = true;
                last_finish.missed_surface = true;
                last_finish.was_paint_only = cfg_.paint_only;
                continue;
            }
            started_on_surface_ = !fb;
            if (fb) ++fallback_plane_hits_;

            stroke_has_rgb_ = cfg_.use_brush_color || active_paint_;
            stroke_rgb_ = cfg_.brush_rgb;

            if (active_paint_) {
                base_paint_stamps_ = doc::compile_document(before_doc_).paint_stamps;
            } else {
                sdf_engine::StrokeDesc sd{};
                sd.op = active_subtract_ ? sdf_engine::Operation::Difference : sdf_engine::Operation::Union;
                sd.blend = (cfg_.blend_k_mm > 1e-4f)
                    ? (cfg_.blend_chamfer ? sdf_engine::BlendMode::Chamfer : sdf_engine::BlendMode::Smooth)
                    : sdf_engine::BlendMode::None;
                sd.blend_radius_k = std::clamp(cfg_.blend_k_mm, 0.0f, 64.0f);
                sd.step_ratio = 0.45f;
                sd.min_step_mm = 0.25f;
                sd.max_step_mm = 8.0f;
                if (const auto* obj = doc::find_object(doc, target_obj_id_)) {
                    if (obj->mid < doc.materials.size()) {
                        const auto& md = doc.materials[obj->mid];
                        sd.material.rough = md.rough;
                        sd.material.metal = md.metal;
                        sd.material.emit = md.emit;
                        sd.material.ior = md.ior;
                        sd.material.material_id = static_cast<uint16_t>(std::min<uint32_t>(obj->mid, 65535u));
                        sd.material.has_pbr = true;
                    }
                }
                if (stroke_has_rgb_) {
                    sd.material.has_color = true;
                    sd.material.rgb = stroke_rgb_;
                    sd.material.has_pbr = true;
                    sd.material.affect_color = true;
                } else {
                    sd.material.affect_color = !active_subtract_;
                }

                const auto begin_res = engine.begin_stroke(sd);
                if (!begin_res.ok()) {
                    if (out_error) *out_error = begin_res.error();
                    continue;
                }
            }

            active_ = true;
            active_pointer_id_ = ev.pointer_id;

            const float r0 = pressure_to_radius(ev.pressure);
            batched_samples.push_back(sdf_engine::StrokeSample{
                sdf_engine::float3(p0[0], p0[1], p0[2]), r0, ev.timestamp_qpc});
            world_doc_samples_.push_back(doc::StrokeSampleNode{p0, r0});
            last_doc_pt_ = p0;
            last_doc_r_ = r0;
            has_last_doc_pt_ = true;
        } else if (ev.kind == PenPointerEvent::Kind::Move) {
            if (!active_ || ev.pointer_id != active_pointer_id_) continue;
            max_drag_px_ = std::max(max_drag_px_, std::hypot(ev.client_x - down_client_x_, ev.client_y - down_client_y_));
            if (ev.pressure <= 1e-5f) continue;

            std::array<float, 3> pt{};
            bool fb = false;
            if (!eval_sample_world(ev, engine, camera, vp_rect, &pt, &fb)) {
                continue;
            }
            if (fb) ++fallback_plane_hits_;

            const float r = pressure_to_radius(ev.pressure);
            batched_samples.push_back(sdf_engine::StrokeSample{
                sdf_engine::float3(pt[0], pt[1], pt[2]), r, ev.timestamp_qpc});

            const float dx = pt[0] - last_doc_pt_[0];
            const float dy = pt[1] - last_doc_pt_[1];
            const float dz = pt[2] - last_doc_pt_[2];
            const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
            const float step_min = std::max(0.20f, 0.35f * std::min(r, last_doc_r_));
            if (!has_last_doc_pt_ || dist >= step_min || std::abs(r - last_doc_r_) >= 0.20f * last_doc_r_) {
                world_doc_samples_.push_back(doc::StrokeSampleNode{pt, r});
                last_doc_pt_ = pt;
                last_doc_r_ = r;
                has_last_doc_pt_ = true;
            }
        } else { // Up or Cancel
            if (!active_ || (ev.kind == PenPointerEvent::Kind::Up && ev.pointer_id != active_pointer_id_)) {
                continue;
            }
            if (ev.kind == PenPointerEvent::Kind::Up) {
                max_drag_px_ = std::max(max_drag_px_, std::hypot(ev.client_x - down_client_x_, ev.client_y - down_client_y_));
            }
            if (ev.kind == PenPointerEvent::Kind::Up && ev.pressure > 1e-5f) {
                std::array<float, 3> pt{};
                bool fb = false;
                if (eval_sample_world(ev, engine, camera, vp_rect, &pt, &fb)) {
                    const float r = pressure_to_radius(ev.pressure);
                    batched_samples.push_back(sdf_engine::StrokeSample{
                        sdf_engine::float3(pt[0], pt[1], pt[2]), r, ev.timestamp_qpc});
                    const float dx = pt[0] - last_doc_pt_[0];
                    const float dy = pt[1] - last_doc_pt_[1];
                    const float dz = pt[2] - last_doc_pt_[2];
                    if (std::sqrt(dx * dx + dy * dy + dz * dz) > 0.05f || std::abs(r - last_doc_r_) > 0.05f) {
                        world_doc_samples_.push_back(doc::StrokeSampleNode{pt, r});
                    }
                }
            }
            flush_batch();
            last_finish = force_end(engine, doc, history, sel, out_error);
        }
    }

    flush_batch();
    return last_finish;
}

PenFinishResult PenStrokeMachine::force_end(sdf_engine::Engine& engine,
                                            doc::SceneDocument& doc,
                                            doc::StudioHistory& history,
                                            doc::SelectionState& sel,
                                            std::string* out_error) {
    PenFinishResult out{};
    out.fallback_plane_samples = fallback_plane_hits_;
    if (!active_ && !engine.has_active_stroke()) {
        return out;
    }

    out.finished = true;
    const bool was_paint = active_paint_;
    const bool allow_commit =
        started_on_surface_ || (!was_paint && cfg_.allow_air_sculpt && max_drag_px_ >= cfg_.min_click_drag_px);
    active_ = false;
    active_paint_ = false;
    active_pointer_id_ = 0u;

    if (!allow_commit) {
        if (!was_paint && engine.has_active_stroke()) {
            engine.cancel_stroke();
        } else if (was_paint) {
            engine.set_paint_stamps(base_paint_stamps_);
        }
        out.missed_surface = true;
        out.was_paint_only = was_paint;
        base_paint_stamps_.clear();
        world_doc_samples_.clear();
        fallback_plane_hits_ = 0u;
        has_last_doc_pt_ = false;
        started_on_surface_ = false;
        max_drag_px_ = 0.0f;
        return out;
    }

    if (!was_paint && engine.has_active_stroke()) {
        const auto end_res = engine.end_stroke();
        if (end_res.ok()) {
            out.engine_segments = end_res.value();
        } else if (out_error) {
            *out_error = end_res.error();
        }
    }

    if (!world_doc_samples_.empty()) {
        uint32_t committed_obj = target_obj_id_;
        uint32_t op_id = 0u;
        if (was_paint) {
            op_id = doc::add_paint_op_to_object(
                doc, target_obj_id_, stroke_rgb_, cfg_.paint_opacity, cfg_.paint_softness,
                cfg_.paint_rough, cfg_.paint_metal, cfg_.paint_affect_pbr,
                world_doc_samples_, &committed_obj);
            if (op_id == 0u) {
                engine.set_paint_stamps(base_paint_stamps_);
            }
        } else {
            const std::string mode_str = active_subtract_ ? "sub" : "";
            op_id = doc::add_stroke_op_to_object(
                doc, target_obj_id_, mode_str, cfg_.blend_k_mm, cfg_.blend_chamfer, world_doc_samples_, &committed_obj,
                stroke_has_rgb_, stroke_rgb_);
        }
        if (op_id != 0u) {
            doc::SelectionState after_sel = sel;
            after_sel.object_id = committed_obj;
            after_sel.op_id = op_id;
            if (!was_paint) {
                after_sel.shape_mode = true;
            }
            const char* undo_lbl = was_paint ? "Paint stroke"
                                             : (active_subtract_ ? "Sculpt subtract stroke" : "Sculpt stroke");
            history.begin_drag(undo_lbl, before_doc_, before_sel_);
            history.commit_drag(doc, after_sel);
            sel = after_sel;
            out.committed = true;
            out.object_id = committed_obj;
            out.op_id = op_id;
        }
    }

    base_paint_stamps_.clear();
    world_doc_samples_.clear();
    fallback_plane_hits_ = 0u;
    has_last_doc_pt_ = false;
    started_on_surface_ = false;
    max_drag_px_ = 0.0f;
    return out;
}

} // namespace sdf_studio::input
