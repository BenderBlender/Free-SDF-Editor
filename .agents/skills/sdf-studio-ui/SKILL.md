---
name: sdf-studio-ui
description: Operate SDF-Studio strictly through its live graphical interface (mouse, menus, inspector widgets, keyboard shortcuts, viewport camera & screenshots) using `tools/sdf_studio_tester/tester_cli.py` and `sdf_studio_tester_daemon.exe`, just like a human 3D concept artist.
---

# SDF-Studio UI-Only Artist Workflow

Use this skill when acting as an interactive **"human through the menu"** operator / UX tester in SDF-Studio.

## Strict Isolation Rules
- Work **ONLY** through the live UI bridge (`tools/sdf_studio_tester/tester_cli.py` talking to `sdf_studio_tester_daemon.exe`).
- **DO NOT** read C++ source code, headers, shaders, or engine docs (`engine/**`, `docs/**`).
- **DO NOT** invoke `sdf_studio_cli.exe` or `sdf-studio` MCP tools or edit `.sdfdoc` / `.mcsg` files directly. Discover everything visually via `state`, `ui`, screenshots (`shot --grid`), menus, tooltips (`hint`), and dialogs.

Always run Python with UTF-8 and project temp on `M:`:
```powershell
$env:TEMP='m:\Neyrosety\Conept-Art-3D-Modeler\.work\tmp'
$env:TMP='m:\Neyrosety\Conept-Art-3D-Modeler\.work\tmp'
$env:TMPDIR='m:\Neyrosety\Conept-Art-3D-Modeler\.work\tmp'
C:\Python310\python.exe -X utf8 tools\sdf_studio_tester\tester_cli.py <cmd> ...
```

---

## 1. Core Inspection & Input Commands (`tester_cli.py`)

| Command | Purpose |
| --- | --- |
| `state` | Live state: `win_w/h`, `viewport` rect, `workspace`, `left_tab`, `right_model_tab`, `render_tab_name`, `debug_view`, `shape_mode`, `gizmo_tool`, `gizmo_space`, `selected_object*`, `objects[]`, `active_stack[]`, `active_popup`, `camera`, `has_pending`, `status`, `windows[]`. |
| `ui [query] [--all] [--json]` | Lists visible widgets (`display_label`, `raw`, `(cx, cy)`, `rect`, `[CHK]`, `[DIS]`, `role`, `value`, `hint`, `asset_id`, `oid`, `op`). Use `--all` to see scrolled-out widgets inside child panes. |
| `click "<label>" [--window W] [--exact] [--index N] [--button 0\|1\|2] [--double] [--ctrl] [--shift] [--alt]` | Clicks a visible widget cleanly (`--button 2` opens right-click context menus in Scene Objects / CSG Stack). |
| `set-num "<label>" <value> [--window W] [--exact] [--index N]` | Enters exact numeric value into any `DragFloat`/`SliderFloat`/`DragInt`/`SliderInt` (`Ctrl+Click` -> `Ctrl+A` -> type -> `Enter`). |
| `scroll [--window W] [--label "<target>"] [--delta -3.0]` | Scrolls a panel or child container (automatically finds the scrollable window if `--label` is given) until `<target>` is visible. |
| `key <key_name> [--ctrl] [--shift] [--alt]` | Sends keyboard shortcuts (`Tab`, `Q`, `W`, `E`, `R`, `B`, `G`, `X`, `H`, `N`, `F1`..`F4`, `F9`, `Delete`, `Enter`, `Escape`, `c`, `d`, `s`, `v`, `z`, ...). |
| `type "<text>" [--select-all] [--no-enter]` | Types text into the currently focused field (rename input, search box, or in-app file path modal). |
| `wait-idle [--max-frames 64]` | Ticks until the GPU brick cache has zero pending bricks (`has_pending == 0`). Always run before judging renders. |
| `shot <out.png> [--wait 3] [--grid]` | Captures the full UI + viewport screenshot PNG (and `_grid.png` with coordinate ruler for visual viewport pointing). |
| `save-render <out.png> [--spp 64]` | Converges PathRender to `--spp` and saves clean viewport PNG without UI chrome. |
| `export-obj <out.obj> [--spacing-mm 0.35]` | Starts Dual-Contouring `.obj` export and waits cleanly until mesh file lands. |
| `act '<json>'` / `act -f steps.json` | Batch multiple steps (`click`, `drag`, `wheel`, `move`, `key`, `type`, `pen_stroke`, `wait`, `wait_idle`, `screenshot`, `save_doc`). Note `--button 2` right-drag inside viewport orbits; `Shift` + right-drag pans; `wheel` zooms; `click` in viewport picks object/shape! |

---

## 2. SDF-Studio UI Map (Artist Mental Model)

### Top Bar & Workspaces
- **Top Row 1:** `New Document`, `Open Document`, `Save Document`, `Export .mcsg`, `Export OBJ`, `Undo`, `Redo`, Center Workspaces **`Model`** (`F1`) | **`Sculpt`** (`F2`) | **`Rig`** (`F3`) | **`Render`** (`F4`/`F9`), Right **`Shading Toggle`** (`Clay`/`Shaded`), **`Shading & Diagnostics Menu`** (`Clay`, `Shaded PBR`, `Surface Normals`, `Path Render HDR`), **`Tube Profile Editor`**, **`Kitbash Library`** (`Ctrl+K`), **`Project Browser`**.
- **Top Row 2:** **`WORLD (Tab)` / `SHAPE (Tab)`** edit mode switch, Gizmos **`All` (`Q`) / `Mov` (`W`) / `Rot` (`E`) / `Scl` (`R`)**, **`Sculpt Pen (B)`**, Action Center (`Wld` / `Loc` / `Scr`), **`Snap`**, **`Srf`** (Surface Snap), **`Flr`** (Drop to Floor Y=0), CSG Quick Modes (**`UNI`/`SUB`/`INT`/`INS`/`REP`**), Blend Modes (**`Hard`/`Smooth`/`Chamfer`/`Inverted`** + **`Shape Blend k (mm)`**), Quick **`Mirror X`/`Y`/`Z`**.

### Left Outliner & Palette (`Scene`, `+Add`, `Sclpt`, `View`, `Files`)
- **`Scene` tab:**
  - `QUICK ADD` 2x6 icon strip (`+Uni`/`-Sub` mode toggle, `Box`, `Sphere`, `Cylinder`, `Torus`, `Capsule`, `3D Tube`, `-CutBox`, `RoundBox`, `Pipe`, `Gear`, `Tunnel Cut`, `+New Box Object`).
  - `OBJECTS` list: Visibility eye (`V`), Lock, Object row (right-click -> `Rename (F2)`, `Duplicate Instance`, `Make Unique`, `Delete`; click `Dup` / `Uniq` / `Del` / `...` toolbar buttons too).
  - `CSG STACK` list: Colored CSG pill button (click for Boolean/Blend popup), Primitive row (right-click -> `Rename Shape`, `Wrap in Sub-Group`, `+ Child Box`, `Copy`, `Duplicate`, `Delete`), right-edge `Blend k` pill.
- **`+Add` tab:** Full primitives & parametric Tube/Pipe/Gear/BPoly/SVG/Chr creation + Creature Rig generator (`Rest`/`Gibbon`/`Reach`).
- **`Sclpt` tab:** Sculpt Pen brush settings (Buildup, Smooth, Flatten, Clay, Paint, Radius).
- **`View` tab:** Wireframe (`Wire`), Mirror planes (`Mir`), Ground Grid (`Grd`), Bounds (`Bnd`), Ruler (`Rul`), Reference Image Planes `R1`..`R4`, Camera ViewCube presets.
- **`Files` tab:** Project Browser list.

### Right Inspector (`Model`: `Shape` | `Transform+` | `Shader`; `Render`: `Matter` | `Light` | `Camera` | `Image`)
- **Object Header:** `WORLD` / `SHAPE` toggle, `Object Resolution` slider (`16..128`), `LOD Settings`.
- **`Shape` tab:** CSG Mode, Blend style & `Blend k`, `Mirror (M)` `X/Y/Z`, `Local Sym`, `Half Clip`, `Bevel` / `Round` / `Hole` / `Cone` / `Shell`, `Profile & Segment Editor (Grid)...` & `Tube Section, Bundle & Spring` (`Tube Preset` 0..12 including Coil Spring, Wire Bundle, Steel Wire Rope 7x7, Flanged Manifold Pipe; `Tube Section`; `Tube Structure`; `Curve Path` points `#0..#N X/Y/Z`, `Radius`, `Smooth`, `+Pt`/`-Pt`, `Handle In`/`Out`, `Corrugation`, `Fittings`), Parametric `Gear` controls, `Modifiers`.
- **`Transform+` tab:** Exact `Pos (mm) X/Y/Z`, `Rot (deg) X/Y/Z`, `Scale` / `HalfSize (mm) X/Y/Z`, `Uniform Size`, `Align`, `Drop to Floor`, `Snap Surface`, `Array (Object)` (Grid / Radial / Path / Bake).
- **`Shader` tab (or `Render` -> `Matter`):** Material slot selector (`+`, preset grid: `Plastic`, `CarPaint`, `Chrome`, `Gold`, `Brushed`, `Glass`, `Wax/SSS`, `Neon`, `Velvet`, `Toon`, `WearMtl`, `Carbon`), PBR & procedural wear/bump/cavity sliders, **Shape Override / Paint Cut** toggle.
- **`Render` workspace (`Render` button):** `Matter` | `Light` (Sun+Sky, HDRI IBL `Venice Sunset` / `River Road`) | `Camera` (Focus, Aperture) | `Image` (`Target SPP`, `OIDN Denoise`, `Save Render PNG...`).

### Floating Kitbash Library (`Kitbash Library`)
- Search & filter categories (`Механика/...`, `Робототехника/...`), click a part card (`role=kitbash_card`), choose **`New Object`** vs Merge CSG op, **`Place on Surface`** (lands on center raycast hit!) or **`Insert at Origin`**, or **`Save Selection`** to create custom reusable sub-assemblies.

### File Save / Open Modal (`--no-dialogs`)
When OS native dialogs are disabled (`sdf_studio_tester_daemon`), clicking `Save Document`, `Open Document`, `Export .mcsg`, `Export OBJ`, `Save Render PNG...`, `Browse .hdr...`, or `Load Img...` opens the in-app **`Enter File Path`** modal (`File Path Input` + `Confirm`). Type the full `M:\...` path with `type "..." --select-all`! Note once a `.sdfdoc` path is set, subsequent `Save Document` clicks or `Ctrl+S` save immediately in-place without prompting!

---

## 3. Recommended Artist Checklist on Every Model
1. Orbit regularly around all sides (`drag` with `--button 2` in the viewport + ViewCube front/side/top) and run `shot --grid` to verify proportions, silhouette, floor contact (`Flr`), and clean seating (no floating limbs/bolts/hoses).
2. Always run `wait-idle` before taking final verification screenshots (`Clay`, `Shaded`, and `Render` `PathRender` + `save-render`).
3. Always inspect your saved screenshots visually before finishing!
