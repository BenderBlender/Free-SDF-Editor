# Handoff для экспериментальной ветки: Навигация и Скульптинг

> **Базовая точка фиксации:** ветка `main`, релиз **Beta 1.1** (`0.1.1-beta.1`), тег `v0.1.1-beta.1` (GitHub: `https://github.com/BenderBlender/Free-SDF-Editor`).  
> Если эксперимент не взлетит, чистый откат: `git checkout main` (или `git reset --hard v0.1.1-beta.1`).

---

## 1. Старт ветки и рабочее окружение

1. **Создать изолированную ветку (или git worktree) от `v0.1.1-beta.1`:**
   ```powershell
   git checkout -b exp/nav-sculpt v0.1.1-beta.1
   ```
2. **Обязательные ограничения среды (Windows / диск `M:`):**
   - Во всех командах сборки, тестов и запусков задавать `TEMP`, `TMP`, `TMPDIR` на `m:\Neyrosety\Conept-Art-3D-Modeler\.work\tmp` (не использовать диск `C:` для временных файлов, кэшей и сборок).
   - В PowerShell 5.1 связывать команды через `;`, а не `&&`.
   - CMake / CTest лежит локально в `.work\cmake-3.28.1-windows-x86_64\bin\` (`cmake.exe`, `ctest.exe`), DXC — в `X:\_Soft_For_SDF\dxc-1.9.2609\bin\x64`.
3. **Сборка `Release` (включая `sdf_studio_tester_daemon` для живого UI-теста):**
   ```powershell
   $env:TEMP='m:\Neyrosety\Conept-Art-3D-Modeler\.work\tmp'; $env:TMP=$env:TEMP; $env:TMPDIR=$env:TEMP
   .\.work\cmake-3.28.1-windows-x86_64\bin\cmake.exe --build build --config Release -- /m:8
   .\.work\cmake-3.28.1-windows-x86_64\bin\cmake.exe --build build --config Release --target sdf_studio_tester_daemon -- /m:8
   ```
4. **Проверка:**
   ```powershell
   .\.work\cmake-3.28.1-windows-x86_64\bin\ctest.exe --test-dir build -C Release --output-on-failure
   ```
   - Запускать UI-тест без системных диалогов: `.\build\bin\Release\sdf_studio_tester_daemon.exe --blank --port 8792` + `python -X utf8 tools/sdf_studio_tester/tester_cli.py --url http://127.0.0.1:8792 ...`.
   - **Важно про Windows:** процессы из `run_command` стартуют на скрытом десктопе (`WinSta0\exebox-*`), пользователь их на своём экране не видит; живой UI проверяется скриншотами `tester_cli.py shot` / `save-render`.

---

## 2. Текущая архитектура: Навигация (Что есть сейчас и где менять)

### Карта файлов и ключевых символов
- **[engine/studio/studio_camera.h](../../engine/studio/studio_camera.h)** и **[engine/studio/studio_camera.cpp](../../engine/studio/studio_camera.cpp)**:
  - Класс `StudioCamera`: хранит сферическую позу вокруг цели: `target_` (`0, 4, 0`), `yaw_rad_`, `pitch_rad_` (жёсткий clamp `±kMaxPitch = ±1.54f`), `distance_mm_` (clamp `4.0f .. 6000.0f`), `fov_y_deg_ = 40.0f`, `lod_scale_ = 1.0f`, `ortho_ = false`.
  - Методы: `orbit(dx, dy)`, `orbit_around_point(pivot_world, dx, dy)` (`Alt+RMB`), `pan(dx, dy, vp_h)`, `zoom(wheel_steps)` (`0.88^steps` вокруг `target_`), `fly(fwd, right, up, dt, fast)`, `apply_spacenav(tx, ty, tz, rx, ry, rz, dt_sec)`, `focus_bounds(min, max)`, `to_camera_view(w, h)`.
- **[engine/studio/input/space_nav_hid.h](../../engine/studio/input/space_nav_hid.h)** и **[engine/studio/input/space_nav_hid.cpp](../../engine/studio/input/space_nav_hid.cpp)**:
  - `SpaceNavHid`: регистрация `WM_INPUT` (`register_raw_input`, `process_wm_input`, `feed_hid_report`, `update`), поддержка Win32 HID Report ID `1` (`T`/`T+R int16`), `2` (`R int16`), `3` (кнопки) и компактного 6/7-байтового фрейма через `decode_spacenav_hid_packet`.
  - `SpaceNavConfig`: `enabled`, `deadzone = 0.06`, `expo = 1.6`, `trans_speed = 0.9`, `rot_speed = 1.8`, `zoom_speed = 1.4`, `raw_full_scale = 350.0`, `stale_timeout_sec = 0.35`, `dominant_axis_only`, `invert_axes[6]`.
  - В [engine/studio/studio_host.cpp](../../engine/studio/studio_host.cpp) (~строки `744`, `759`, `773`, `922`, `1552`): обработка `WM_INPUT` и сброс при потере фокуса.
- **[engine/studio/studio_app.cpp](../../engine/studio/studio_app.cpp)**:
  - Навигация мышью (строки `11404–11451`): `RMB` -> `orbit`, `Alt+RMB` -> `begin_alt_orbit_at_pixel` -> `orbit_around_point`, `RMB` без драга -> контекстное меню `##ViewportCtx`, `MMB` -> `pan`, `MouseWheel` -> `zoom`.
  - Полёт `WASD/QE` (строки `3962–3979`, `handle_viewport_fly`): активен при зажатой `RMB` на hovered viewport или `freecam_enabled_`.
  - Опрос SpaceNavigator (строки `11470–11485`): `apply_spacenav`, левая кнопка 3D-мыши -> `focus_bounds`, правая кнопка -> `toggle_shape_mode()`.
  - ViewCube и приоритет ввода во вьюпорте (строки `11571–11639`): `ViewCube -> 3D Gizmo (<=10 px) -> Ruler -> Curve/Loft/BPoly -> Pen/Pick`.
  - Динамический LOD при навигации/драге (строки `3948–3960`, `effective_lod_scale()`).

### Известные ограничения текущей навигации (пространство для эксперимента)
1. **Euler gimbal clamp + нет Roll / Free Tumble:** `pitch_rad_` зажат в `±1.54 rad`, `to_camera_view` строит базис через `{0, 1, 0}` (`world up`); полноценный кватернионный Trackball / Free 6DoF tumble и наклон камеры (`roll`) сейчас не поддерживаются.
2. **Ось `ry` в `apply_spacenav` игнорируется** (`float /*ry*/` в [studio_camera.cpp](../../engine/studio/studio_camera.cpp#L152)): работает только `yaw -= rz * dt` и `pitch += rx * dt`, нет переключения режимов *Camera-centric* / *Object-centric* / *Target-pivot* / *Horizon Lock* / автофокуса глубины под курсором.
3. **Zoom и Orbit по умолчанию:** `MouseWheel` зумит к `target_`, а не к точке попадания луча под курсором (`pick_surface_fast`); нет плавной инерции/демпфирования и пресетов схем навигации (Blender / ZBrush / CAD / Substance VR-like).

---

## 3. Текущая архитектура: Скульптинг и Ввод пера (Что есть сейчас и где менять)

### Карта файлов и ключевых символов
- **Аппаратный ввод пера Windows Ink / Wacom:**
  - [engine/studio/studio_host.cpp](../../engine/studio/studio_host.cpp) (~строки `776–830`, `1558`): `WM_POINTERDOWN/UPDATE/UP` + `GetPointerPenInfo` + чтение полной истории между кадрами через `GetPointerPenInfoHistory` (`newest->oldest`, разворот в хронологический порядок), `PenPointerEvent` (`pressure [0..1]`, `barrel_or_eraser`, `alt_held`, `timestamp_qpc`), `drain_pen_events()`.
  - [engine/studio/studio_app.cpp](../../engine/studio/studio_app.cpp) (строки `11498–11509` для `hw_pen`, и строки `11740–11769` fallback мышью с `pointer_id = 999`, `pressure = 0.65f`).
- **Машина состояний штриха и проекция на поверхность:**
  - [engine/studio/input/pen_stroke_machine.h](../../engine/studio/input/pen_stroke_machine.h) и **[engine/studio/input/pen_stroke_machine.cpp](../../engine/studio/input/pen_stroke_machine.cpp)**:
  - `PenToolConfig`: `enabled`, `min_radius_mm`, `max_radius_mm`, `blend_k_mm`, `blend_chamfer`, `default_subtract`, `pressure_gamma = 0.85`, `lock_hit_plane`, `allow_air_sculpt = false`, `min_click_drag_px = 4.0f`, `use_brush_color`, `brush_rgb`, `paint_only`, `paint_opacity`, `paint_softness`, `paint_rough`, `paint_metal`, `paint_affect_pbr`.
  - `eval_sample_world`: бьёт по поверхности через `engine.pick_surface_fast(px, py)` (при промахе или `lock_hit_plane` — пересечение с плоскостью `plane_origin_` / `plane_normal_`, заданной от камеры).
  - Защита от случайного клика в воздухе (`L298-319`): при `!started_on_surface_` коммит разрешён только при `!was_paint && cfg_.allow_air_sculpt && max_drag_px_ >= cfg_.min_click_drag_px`.
  - **Путь геометрии:** `engine.begin_stroke(StrokeDesc)` -> `engine.add_stroke_samples(...)` -> `engine.end_stroke()` -> `doc::add_stroke_op_to_object(...)` -> `StudioHistory` (`begin_drag`/`commit_drag`) -> `sync_document_to_engine(...)`.
  - **Путь покраски:** `engine.set_paint_stamps(...)` -> `doc::add_paint_op_to_object(...)` без ребейка геометрии.
- **UI скульптинга и GPU-кольцо кисти:**
  - Левая вкладка `Sculpt` в [studio_app.cpp](../../engine/studio/studio_app.cpp#L6155-L6245): сейчас только 3 режима (`Sculpt Add`, `Sub`, `Spray Paint`) + секция `SpaceNav 6DoF HID`.
  - Быстрая плашка вьюпорта при активном пере: [studio_app.cpp](../../engine/studio/studio_app.cpp#L12270-L12328).
  - 3D-курсор / кольцо кисти: `overlay_cfg_.show_brush_ring` читает GPU-буфер `diag_buf` без CPU-raymarch stall ([studio_app.cpp](../../engine/studio/studio_app.cpp#L11941-L11960)).
- **Публичный API ядра и тесты:**
  - [engine/include/engine.h](../../engine/include/engine.h#L28-L48) (`StrokeDesc`, `StrokeSample`, `SurfaceHit`), [engine/include/engine.h](../../engine/include/engine.h#L258-L315) (`begin_stroke`, `add_stroke_samples`, `end_stroke`, `cancel_stroke`, `set_paint_stamps`, `pick_surface_fast`).
  - Концепт и спецификации: [docs/designs/VR_SUBSTANCE_BRUSH_ANALYSIS.md](../designs/VR_SUBSTANCE_BRUSH_ANALYSIS.md), [docs/designs/VOXEL_CLAY_DESIGN.md](../designs/VOXEL_CLAY_DESIGN.md), [engine/docs/designs/ENGINE_DESIGN.md](../../engine/docs/designs/ENGINE_DESIGN.md) (`S8 / G4`), эталонный ранний прототип кистей — `voxel-clay/src/clay.js` (для идей, но не копировать Marching Cubes).
  - Целевые тесты: `engine/tests/test_pen_strokes_g4.cpp` (`pen_strokes_g4_tests`), `engine/tests/test_studio_input.cpp` (`sdf_studio_input_test`), `engine/tests/test_studio_workflow.cpp` (`sdf_studio_workflow_test`).

### Известные ограничения текущего скульптинга (пространство для эксперимента)
1. **Только RoundCone-капсулы (`Add`/`Sub`) и `PaintStamp` (`Spray Paint`):** в нативном движке C++/D3D12 ещё нет кистей `Smooth`, `Flatten / Scrape`, `Inflate / Pinch`, `Crease`, `Grab / Move (Elastic Warp)`, 3D-формы кисти (Cube/Cylinder/Disc по нормали), `Lazy / Steady Stroke` сглаживания траектории и кривой спада жёсткости.
2. **Отображение курсора кисти:** сейчас рисуется кольцо `show_brush_ring` на глубине `diag_buf`, но нет ориентированной по нормали 3D-проекции формы кисти и предпросмотра радиуса затухания / `Smooth` зоны.
3. **Масштабирование сцены под детализированную лепку:** штрихи пишутся в дерево операций `SceneDocument` и перестраиваются через `EditBVH` + `BrickAtlas`; для настоящих deform/smooth-кистей потребуется продумать локальный кэш поля / SDF-слои или прокси-воксельный слой, не ломающий детерминизм `G5` и бюджет `G4`.

---

## 4. Жёсткие инварианты (Что нельзя сломать)

1. **GPU-бюджет `G4` и ограничитель `bench_guard`:**
   - В `pen_strokes_g4_tests`: медианное время кадра штриха `med_total_gpu <= 3.0 ms` @ `2560x1440`, `select_overflow == 0`, точность `G1 >= 99%`.
   - `bench_guard` (`engine/bench/bench_guard.cpp`): `max_batch_ms = 50.0 ms`, `max_gpu_ms = 2000 ms`, `max_wall_ms = 15000 ms`, `duty_fraction = 0.25`.
   - **Внимание на baseline Beta 1.1:** на `10k` диагностическом `g1_verify` (`run_error_sweep_16`) в `pen_strokes_g4_tests` замер одного батча на RTX 4090 WDDM уже лежит на границе ~`48–54 ms` (зафиксировано `BENCH_LIMIT SLOW_BATCH 53.987 ms` при лимите `50.0 ms` на базовом пути `SDF_BAKE_BASIC_ONLY`). При изменении шейдеров следите за числом VGPR и не раздувайте путь `#ifdef SDF_BAKE_BASIC_ONLY`!
2. **Детерминизм `G5` и Undo/Redo:** инкрементальный пересчёт кэша и `undo`/`redo` обязаны давать состояние, согласованное с полным перестроением (`g5_determinism_tests`).
3. **Совместимость документа `.sdfdoc`:** новые поля кистей/слоёв/навигации делать опциональными при чтении, чтобы сцены `Beta 1.1` открывались без регрессий и не ломались `sdf_doc_test` и `sdf_studio_agent_test`.
4. **Чистота проверок:** сохраняйте совместимость `sdf_studio_input_test` (`LeftPanelTab`, `SpaceNavHid`, `PenStrokeMachine`), `sdf_studio_workflow_test` и `sdf_studio_tester_daemon` (и не запускайте диалоги ОС при `--no-os-dialogs`).
