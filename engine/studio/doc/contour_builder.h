#pragma once

#include "scene_document.h"
#include "sdf_types.h"

#include <string>
#include <vector>

namespace sdf_studio::doc {

struct ContourBuildResult {
    std::vector<sdf_engine::ContourSegGPU> segments;
    float bbox_w = 2.0f;
    float bbox_h = 2.0f;
    bool valid = false;
};

// Multi-contour polygon (`bpoly`) with per-vertex circular filleting (`v_r`).
// Vertices are in node-local XY coordinates and scaled by `(sx_obj, sy_obj)` (matching .mcsg).
ContourBuildResult build_bpoly_contour(const CsgOpNode& node,
                                         double sx_obj,
                                         double sy_obj,
                                         bool axis_revolve_mirror = false);

// Unicode text / glyph contour (`chr`) extracted cleanly via Windows DirectWrite FontFace outlines.
// Supports system fonts ("font"), italic/bold, multi-line strings, and direct .ttf/.otf "font_path".
ContourBuildResult build_chr_contour(const CsgOpNode& node, double hx, double hy);

// SVG contour (`svg`) parsed purely in C++ from `d` paths or full `<svg>...</svg>` documents
// (`<path>`, `<polygon>`, `<polyline>`, `<rect>`, `<circle>`, `<ellipse>`), preserving sub-loops & holes.
ContourBuildResult build_svg_contour(const CsgOpNode& node, double hx, double hy);

// 2D Circle / angular sector (`circle`) contour centered at origin within [-hx, hx] x [-hy, hy].
ContourBuildResult build_circle_contour(const CsgOpNode& node, double hx, double hy);

// Curved kite / leaf / gothic shield contour (`jt` / `rhombus` with `jt_curved == true`).
ContourBuildResult build_jt_curved_contour(const CsgOpNode& node, double hx, double hy, float y_mid);

// Custom 2D outer loop + optional inner hole loops with per-vertex circular filleting (`v_r`).
ContourBuildResult build_custom_loops_contour(
    const std::vector<std::array<float, 3>>& outer_verts,
    const std::vector<std::vector<std::array<float, 3>>>& hole_loops,
    double target_hx = 1.0,
    double target_hy = 1.0,
    bool center_and_fit = false);

// Builds a bounded (<= 32 segments) closed 2D loop in normalized [-1, +1] station space for TubeCurve Loft stations.
ContourBuildResult build_loft_station_contour(
    const std::vector<std::array<float, 3>>& outer_verts,
    float station_round_v = 0.0f);

// Builds pre-wrapped periodic open top profile segments (t in [-0.55, 1.55], y in [-1, 1])
// for TubeCurve `CustomProfile` corrugation/segmentation with optional corner filleting (`v_r`).
std::vector<sdf_engine::ContourSegGPU> build_periodic_segment_profile(
    const std::vector<std::array<float, 3>>& prof_pts);

// Extracts combined SVG path data (`M/L/C/Q/A/Z`) from raw path string or SVG XML markup.
std::string extract_svg_path_spec_from_xml(const std::string& svg_text);

} // namespace sdf_studio::doc
