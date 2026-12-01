---
name: sdf-studio-direct
description: Build, edit, shade, inspect, QA-check, render (Clay/Shaded/PathRender+OIDN), export (.obj), and hot-reload 3D SDF models in SDF-Studio via the sanctioned `sdf-studio` MCP server or `sdf_studio_cli.exe`.
---

# SDF-Studio Direct Programmatic Modeling

Use this skill whenever an agent creates, modifies, inspects, renders, exports, or QA-checks `.sdfdoc` / `.mcsg` scenes in `M:\Neyrosety\Conept-Art-3D-Modeler` via the `sdf-studio` MCP server (`tools/sdf_studio_mcp/server.py`) or `build/bin/Release/sdf_studio_cli.exe`.
**Never hand-edit raw `.sdfdoc` / `.mcsg` JSON.** All document edits go through the transaction API so native coordinates, CSG invariants, Kitbash transforms, and undo history stay exact.

---

## 1. Non-Negotiable Coordinate & Environment Rules

1. **World Space = Engine World Y-Up (mm):**
   - `+Y` is UP (`floor Y = 0.0 mm`).
   - `+X` is Right, `+Z` is Front toward viewer (`-Z` is Back).
   - Native `.sdfdoc` files store `z_up = true` internally; `sdf-studio` MCP / `sdf_studio_cli` defaults `coord_space = "world_yup"` and handles bidirectional conversion automatically.
   - Inside an existing parent group/op, child ops can pass `coord_space: "world_yup"` (exact world placement) OR `"op_local"` (parent-local).
2. **Keep Temps & Outputs on `M:`:** Always ensure `TEMP`, `TMP`, `TMPDIR` point to `M:\Neyrosety\Conept-Art-3D-Modeler\.work\tmp` and store scenes/renders on `M:`.
3. **Single Heavy GPU Workload at a Time:** When done rendering in a worker session, call `studio_worker_control(action="release_gpu")` if CTests or another D3D12 process will run afterward.

---

## 2. Standard Modeling Workflow (Blockout -> Detail -> QA -> Render)

### Phase 1: Initialize & Architect Proportions
1. Call `studio_doc_create(path, preset="blank", empty=True, overwrite=True)`.
2. Inspect `studio_kitbash_list(include_bounds=True)` early to reuse precision hardware (bolts, bearings, shock absorbers, hydraulic cylinders, mechanical joints, servo drives, sensors, claw fingers).
3. Plan every major sub-assembly as its own `ObjectNode` (`create_object`) with `res` scaled to detail density:
   - Coarse chassis/base structural plates: `res = 56..64`.
   - Detailed hero hubs, claws, cockpits, gears, fine conduits: `res = 80..96` (or up to `128` for micro fasteners).
4. **Shared Instances (`cid`):** Use `duplicate_instance` for symmetric/repeated assemblies (left/right legs, twin claws, identical forks/lamps). Notice editing any shared group requires either `isolate_instance: true` or `allow_shared_group_edit: true` — explicit by design so shared sub-assemblies are never corrupted accidentally.

### Phase 2: Construct Geometry & CSG Hierarchy
Use batched `studio_apply_ops` transactions:
- Primitives: `"cube"` (box), `"sphere"`, `"cylinder"`, `"capsule"`, `"torus"`, `"roundbox"`, `"cone"`, `"trapezoid"`, `"triangular"`, `"prism"`, `"octahedron"`, `"bpoly"`, `"svg"`, `"chr"`, `"circle"`, `"tube"`, `"pipe"`, `"gear"`, `"group"`.
- Primitive neutral axes (when `euler_deg_yup = [0, 0, 0]`):
  - `cylinder`, `cone`, `capsule`, `gear`, `tube`/`pipe`: vertical along `+Y` (`radius_mm` + `height_mm` or `half_size_mm`). Rotate via `euler_deg_yup: [90, 0, 0]` for front-back `+Z` axis or `[0, 0, 90]` for left-right `+X` axis!
- `cube` / `box` `size_mm` vs `half_size_mm`: in `apply_ops` (`coord_space="world_yup"`), prefer **`half_size_mm: [hx, hy, hz]`** or **`size_mm: [hx, hy, hz]`** (`tr.s` = half-extents in mm! e.g. `half_size_mm: [20, 10, 15]` produces a 40 × 20 × 30 mm box). Verify with `studio_doc_open_inspect` bounds immediately!
- **CSG Mode & Blend (`mode`, `blend_mm`, `blend_style`):**
  - `union` (`""`), `sub`, `intersect`, `inset`, `rep`.
  - Use `sub` + `paint_cut: true` + `rgb` or `mtl_slot` (`studio_op_set_modifiers`) for recessed vents, grille cavities, panel reveals, and contrasting interior recesses!
  - Use nested `wrap_group` (`action: "wrap_group"`) to subtract a combined union of cutouts cleanly without partial seams.
- **2D Extrusions / Revolves (`studio_op_set_contour`):**
  - `"bpoly"` with `verts_2d: [[x, y, fillet_mm], ...]`: ideal for custom armored gussets, scissor links, excavator arms, fork mast profiles, roll-cage ribs, lathe collars (`sweep: "revolve"`), or tire rims (`sweep: "torus"`).
- **Parametric Mechanical Gears (`studio_op_set_gear`):**
  - Supports `SpurHelical`, `Herringbone`, `InternalRing`, `Rack` with involute/trapezoid teeth, `hub_radius_mm`, `keyway_width_mm`, `web_depth_mm`, `lighten_holes`!

### Phase 3: Hydraulic Hoses, Braided Cables, Springs & Pipes (`studio_tube_edit`)
- Always pass `curve_is_3d: true` unless intentionally planar 2D.
- Use `curve_mode: "BezierCubic"` or `"CatmullRom"` for hydraulic hoses; `"PipePath"` (with `pipe_fillet_mm` + `pipe_auto_joints: true` + `pipe_joint_kind`) for bent rigid steel hydraulic manifolds!
- Use `struct_mode: "WireBundle"` (`layout: 2`, `count: 7`, `twist_mm`, `sub_twist_mm`) for **7x7 braided steel winch wire rope**!
- Use `struct_mode: "CoilSpring"` (`pitch_mm`, `wire_r_mm`, `flat_ends: true`) for suspension/shock springs!
- **Zero Floating Hoses:** Use **`anchor_start`** and **`anchor_end`** with `{target_object_id, hint_world_yup, embed_mm: 1.5, auto_fitting_kind: "hexnut" | "flange" | "collar" | "thimbleeye"}`! That projects exact SDF closest-point seating onto the target port + adds a collar/hex fitting at `u=0` / `u=1`.

### Phase 4: Surface Probe & Kitbash Placement
- Query exact surface coordinates and normals anytime via `studio_surface_probe` (`kind: "ray" | "closest_point" | "sdf_eval"`).
- Insert hardware onto surfaces with `studio_kitbash_insert`:
  - `placement: "surface_ray"` (pass `ray_origin_yup`, `ray_dir_yup`, `embed_mm`) or `"surface_closest"` (`target_hint_yup`).
  - Pass `exclude_object_ids` when snapping parts onto one specific sub-assembly so rays do not hit neighboring hoses or cages.
  - Check each asset's `scale_policy` (`Free` vs `UniformOnly`) and `pivot_kind` from `studio_kitbash_list`.

### Phase 5: Materials & Procedural Shaders (`studio_material_set`)
- Use presets (`Plastic`, `CarPaint`, `Chrome`, `Gold`, `Brushed`, `Glass`, `Wax/SSS`, `Neon`, `Velvet`, `Toon`, `WearMtl`, `Carbon`) OR customize PBR + procedural wear/bump/cavity/dual-tone fields:
  - Painted weathered machinery yellow: `albedo_rgb: [0.86, 0.56, 0.09]`, `rough: 0.42`, `metal: 0.15`, `edge_wear: 0.55`, `cavity_strength: 0.65`, `bump_strength: 0.18`.
  - Raw cast graphite iron: `albedo_rgb: [0.16, 0.17, 0.19]`, `rough: 0.58`, `metal: 0.72`, `cavity_strength: 0.6`.
  - Machined chrome piston rods: `preset: "Chrome"` (`rough: 0.04, metal: 1.0`).
  - Rubber hoses / tread pads: `albedo_rgb: [0.06, 0.065, 0.07]`, `rough: 0.85`, `metal: 0.0`.
  - Worklight glass/emission lens: `preset: "Glass"` + `preset: "Neon"` (warm white `emit: 3.5`).

### Phase 6: Mathematical QA + Visual Verification + Export
1. **Run `studio_qa(path)`:**
   - Gate requires:
     - `empty_csg_count == 0`
     - `floating_count == 0` (fix using `floating_parts[i].recommended_shift_yup`!)
     - `unseated_tube_endpoint_count == 0`
     - `excessive_collision_count == 0`
     - `floor_penetration_count == 0` (check feet at `Y = 0`)
     - `mirror_seam_warning_count == 0` (adjust center gap or bridge across seam)
2. **Inspect Multi-View & Close-Up Renders (`studio_render`):**
   - Always render orthogonal + isometric + `turntable_360` + `focus_object_id` close-ups + final `PathRender` (`target_spp >= 32..64`, `use_oidn: true`, `ibl_preset: 1` or `2`), then visually inspect PNGs (`contact_sheet.png` and close-ups) via image reading!
3. **Export `.obj` (`studio_export_obj`)** and **Push Live (`studio_hot_reload`)** if a desktop SDF-Studio session is open.
4. Call **`studio_worker_control(action="release_gpu")`** when finished.

See `references/tool_cheatsheet.md` for full JSON parameter schemas across all 19 tools.
