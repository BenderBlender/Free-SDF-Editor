# Паспорт релиза SDF-Studio Beta 1.1 (`0.1.1-beta.1`)

- **Версия:** `Beta 1.1` (`0.1.1-beta.1`)
- **Дата фиксации:** `2026-12-01`
- **Git-метка и база отката:** ветка `main`, тег `v0.1.1-beta.1` (поверх `Beta 1` @ `36c320c` / `v0.1.0-beta.1`)
- **Связанные задачи:** `P-043`, `P-044` (`a`/`b`), `P-045`
- **Согласованная архитектура:** [.foreman/panel/2026-12-01_p043-hierarchy-multisel/DECISION.md](../../.foreman/panel/2026-12-01_p043-hierarchy-multisel/DECISION.md)

## 1. Ключевые доработки относительно Beta 1

1. **Волна 1 — Вкладки `Model`/`Rig`, папки иерархии и мульти-выделение (`P-043`):**
   - `LeftPanelTab::Rig` отделена от палитры моделирования (`+Add` в `Model`), согласована матрица вкладок в автотестах и UI-демоне.
   - `ObjectNode` расширен поддержкой папок (`is_folder()`, `parent_id = 0`, `UniformOnly` пивот, без `cid`/`has_array`), наследованием `eff_visible`/`eff_locked`, сворачиванием вне `SceneDocument` и единым обходом `resolve_object_hierarchy(doc)` в `DocumentCompiler`, `StudioGizmo`, `DropToFloor`/`Align`/`Snap`/`CutTunnel`, `PenStrokeMachine`, `PathArray`, `StudioClipboard`, `QAInspector` и `AgentSession` (плюс MCP `create_folder`, `reparent_object`, `ungroup_folder`).
   - `CSG STACK` поддерживает `Pass-through Folder` и `CSG Scope` (глубина <= 8, нормализация первого ребёнка), Drag&Drop `Before / Inside / After`.
   - Мульти-выделение `Shift`/`Ctrl`, общий гизмо-центр (`Ctr` / `Act`) с заморозкой `origin_world` на время перетаскивания, delta-ввод инспектора, 1 шаг Undo/Redo.

2. **Волна 2 — MagicaCSG-UX для кривых/верёвок и плавные `bpoly` (`P-044a`):**
   - Единый 2-уровневый выбор (`Whole Op -1 -> Point >= 0`) с показом локальных точек при активном общем гизмо операции.
   - Перетаскивание точки в 1 клик (порог `>= 4 px`), приоритет точек при наведении без поломки направленных осей гизмо и защита `point_in_quad_px` от вырожденных квадов (`area2 < 16.0f`).
   - Направленное продление `Ctrl+Click` от `#0` или `back()`, вставка на сегмент (`<= 12 px`), ступенчатый возврат по `Escape` / кнопке `Whole` / чистому клику.
   - `BPoly 2D` в Quick Add (иконка `PrimChr` на `3D Text`), `Size Z (Extrude)`, добавление/удаление точек, плавные сплайн-углы (`v_smooth`, `v_handles`, `append_cubic_flatten`, `ScaleKind::HandlesXY`).

3. **Волна 3 — 3D Loft-поверхности с редактируемыми сечениями (`P-044b`):**
   - `TubeStructMode::Loft = 3` в `PrimitiveType::TubeCurve`: до `16` станций по `<= 32` замкнутых сегментов, интерполяция и добавление станций, мировой кадр сечения на базе фрейма Бишопа.
   - Контурная упаковка в `gContours`, оценка `loft_lip` (`1.0..8.0`) и консервативное расширение границ AABB/OBB в `DocumentCompiler` и `sdf_bounds`.
   - Единый HLSL+C++ путь `sdf_tube_loft_section` (`<= 16` станций, активный пролёт `[k0, k1]`, замкнутая петля, полая стенка `wall_mm`, Lipschitz-нормализация `d_raw / max(1.0f, lip_L)`).
   - Поддержка `[Whole | Spine | Sections]`, штампов сечений (`Circle`, `Square`, `Hex`, `Airfoil`), `+Section`/`-Section`, `Roll (deg)`, `Scale X/Y`, вьюпорт-оверлея с `ray-plane` и `camera-plane` редактированием и `Ctrl+Click` вставкой.

## 2. Информация для параллельного эксперимента

Подробная карта кода, ограничений GPU (`G4`, `bench_guard`) и точек расширения для соседней ветки (экспериментальная система навигации и скульптинга) собрана в:
- [docs/handoffs/EXPERIMENTAL_NAV_SCULPT_HANDOFF.md](../handoffs/EXPERIMENTAL_NAV_SCULPT_HANDOFF.md)

## 3. Проверочный статус перед публикацией (`Beta 1.1`)

- Пересборка всех целей `Release` и `sdf_studio_tester_daemon` (включая HLSL-шейдеры `dxc`) завершена с кодом `0` с метками `Beta 1.1` (`0.1.1-beta.1`).
- Полный непрерывный прогон `ctest --test-dir build -C Release --output-on-failure`: **`243/243` Passed (`100%`, `127.64 sec`)**, в том числе `sdf_doc_test` (`3.52 s`), `sdf_studio_workflow_test` (`22.64 s`), `sdf_studio_input_test` (`0.86 s`), `sdf_studio_materials_export_test` (`4.17 s`), `sdf_studio_creature_test` (`0.56 s`), `sdf_studio_agent_test` (`1.18 s`), `g5_determinism_tests` (`10.33 s`), `pen_strokes_g4_tests` (`12.68 s`) и `export_obj_g8_tests` (`12.11 s`).
- Ранее для сборки Wave 3 с теми же исходниками (до смены строковой метки версии) выполнен живой UI-прогон `sdf_studio_tester_daemon` + `tester_cli.py` в режимах `Clay` и `PathRender 64 SPP` с `OIDN`.
