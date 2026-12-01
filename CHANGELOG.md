# История версий SDF-Studio

Формат основан на [Keep a Changelog](https://keepachangelog.com/ru/1.1.0/), нумерация — внутренние вехи `Beta N` с техническим semver-тегом.

## [Beta 1.1] — 2026-12-01 (`0.1.1-beta.1`)

Крупное обновление эргономики, иерархии сцен, сплайнов и 3D Loft-поверхностей поверх зафиксированной **Beta 1**.

### Новое и улучшенное
- **Разделение рабочих пространств `Model` и `Rig` (`P-043`):**
  - Выделена отдельная вкладка `LeftPanelTab::Rig` (`Rig`), освобождённая палитра моделирования `+Add` в `Model` без `Creature & Rig Generator` (вкладки `Model | Sculpt | Rig | Render`).
- **Иерархия папок в `OBJECTS` и `CSG STACK` (`P-043`):**
  - В `OBJECTS` добавлены папки (`ObjectNode::is_folder()`, `parent_id = 0`) с ролью группового пивота (`UniformOnly` без сдвига при пересчёте детей), наследованием `eff_visible` / `eff_locked`, сворачиванием вне `SceneDocument` (не портит `is_dirty()`), копированием поддеревьев в буфере обмена (`remap_op_tree_transform`), запеканием мировых матриц листьев при экспорте `.mcsg` и единым `resolve_object_hierarchy(doc)` во всех инструментах (`DocumentCompiler`, `StudioGizmo`, `DropToFloor`/`Align`/`Snap`/`CutTunnel`, `PenStrokeMachine`, `PathArray`, `QAInspector`, `AgentSession`).
  - В `CSG STACK` реализованы два режима групп на базе `CsgOpNode`: `Pass-through Folder` (`mode == ""`, `blend == 0`, без расхода глубины) и `CSG Scope` (`wants_wrap`, контроль глубины до `8`, нормализация первого операнда при `Wrap Sub`), а также Drag&Drop `Before / Inside / After`.
- **Мульти-выделение и пивот гизмо (`P-043`):**
  - Выделение `Shift` / `Ctrl` в `OBJECTS` и `CSG STACK`, совместная трансформация с заморозкой `origin_world` во время драга, переключатель пивота `Ctr` / `Act`, орбитальное вращение/масштаб группы, delta-режим инспектора и 1 шаг Undo/Redo.
- **MagicaCSG-UX для кривых и 2D-шейпов (`P-044a`):**
  - Двухуровневое выделение `Whole Op (-1) -> Point (>= 0)` для `TubeCurve`, `PipePath` и `bpoly`: по умолчанию активно общее гизмо операции и видны локальные точки.
  - Перетаскивание точки в 1 клик с порогом `>= 4 px`, приоритет осей направленных манипуляторов над `UniformCenter` (и защита edge-on квадов в `point_in_quad_px`), направленное продление открытых кривых `Ctrl+Click` от `#0` или `back()`, вставка на сегмент, возврат в `-1` по `Escape` / кнопке `Whole` / чистому клику.
  - `BPoly 2D` в Quick Add (с иконкой `PrimChr` для `3D Text`), `Size Z (Extrude)` в инспекторе, добавление (`Ctrl+Click`) и удаление (`Del`/`Backspace`) вершин, гладкие сплайн-углы через `"v_smooth"` / `"v_handles"` (`append_cubic_flatten` в [contour_builder.cpp](engine/studio/doc/contour_builder.cpp) и масштабирование касательных `ScaleKind::HandlesXY`).
- **3D Loft-поверхности по редактируемым сечениям (`P-044b`):**
  - Режим `TubeStructMode::Loft = 3` в `TubeCurve`: до `16` станций по `<= 32` замкнутых сегментов на станцию ([scene_document.cpp](engine/studio/doc/scene_document.cpp), [contour_builder.cpp](engine/studio/doc/contour_builder.cpp)), упаковка в `gContours`, оценка `loft_lip` и консервативный расчёт границ AABB/OBB ([document_compiler.cpp](engine/studio/doc/document_compiler.cpp)).
  - Единая оценка SDF-смешения соседних станций `[k, k+1]` в фрейме Бишопа с полой стенкой и Lipschitz-нормализацией `d_raw / max(1.0f, lip_L)` в [sdf_dispatch.hlsli](engine/shaders/sdf_dispatch.hlsli) и C++ API; полный round-trip `.sdfdoc` / `.mcsg` ([mcsg_codec.cpp](engine/studio/doc/mcsg_codec.cpp)).
  - Режимы `[Whole | Spine | Sections]`, штампы контура (`Circle`, `Square`, `Hex`, `Airfoil`), `+Section` / `-Section`, `Roll (deg)`, `Scale X/Y`, кольца и вершины во вьюпорте с ray-plane и camera-plane перетаскиванием и `Ctrl+Click` вставкой по кривой/контуру.
- **Direct Agent / MCP (`tools/sdf_studio_mcp/server.py`, `agent_session.cpp`, `qa_inspector.cpp`):**
  - В `studio_apply_ops` добавлены `create_folder`, `reparent_object`, `ungroup_folder`, поддержка `parent_id` / `parent_ref` и учёт `resolve_object_hierarchy(doc)` в `studio_qa` и выравнивании.
- **Версионирование и Handoff:**
  - Заголовок окна (`SDF-Studio Beta 1.1`) и бейдж верхней панели (`SDF Beta 1.1`) обновлены в [engine/include/sdf_version.h](engine/include/sdf_version.h); добавлены паспорт релиза [docs/releases/BETA1_1.md](docs/releases/BETA1_1.md) и пакет передачи работ [docs/handoffs/EXPERIMENTAL_NAV_SCULPT_HANDOFF.md](docs/handoffs/EXPERIMENTAL_NAV_SCULPT_HANDOFF.md) для экспериментальной ветки навигации и скульптинга.

## [Beta 1] — 2026-12-01 (`0.1.0-beta.1`)

Первая зафиксированная бета-сборка нативного C++20 / Direct3D 12 скульпт- и CAD-инструмента **SDF-Studio** (`engine/`).

### Основные возможности зафиксированной ветки
- **Нативное SDF-ядро и рендер (`engine/src/`, `engine/shaders/`):** разреженный `BrickAtlas` с адаптивными LOD-уровнями, `EditBVH` для инкрементального перестроения грязных регионов, режимы отображения `Clay`, `Shaded`, `PathRender` (+ шумоподавление), аналитические/числовые нормали, окклюзия и экспорт в `.obj`.
- **Документ и неразрушающий CSG-стек (`engine/studio/doc/`):** формат сцен `.sdfdoc` и совместимость с `.mcsg`, операции `Union / Subtract / Intersect`, `Smooth` / `Round` / `Bevel` / `Chamfer` / `Shell` / `Hole`, `Array` (линейный, сетка, круговой, по траектории), `Symmetry / Mirror`, `PipePath` и `TubeCurve` с 2D-редактором сечения, профилем спада, гофрой и металлическими тросами, параметрические шестерни (`Parametric Gear`) и иерархическое плавающее меню Kitbash (`Механика`, `Робототехника`).
- **Инструменты художника (`engine/studio/`):** интерфейс по стандартам MODO / MagicaCSG / Substance 3D Modeler (вкладки `Scene / Creature / Sculpt`, гизмо `Move / Rotate / Scale`, 3D-курсор попадания по SDF, окраска Sub-вырезов, референс-плоскости, ввод пером и 3D-мышью SpaceNavigator, `StudioLiveServer`).
- **Вход для агентов (`tools/sdf_studio_mcp/`, `engine/studio/agent/`, `tools/sdf_studio_tester/`):**
  - **Direct Agent:** локальный stdio MCP-сервер `sdf-studio` + безголовый CLI `sdf_studio_cli.exe` (`studio_doc_*`, `studio_apply_ops`, `studio_op_set_*`, `studio_tube_edit`, `studio_kitbash_*`, `studio_material_set`, `studio_surface_probe`, `studio_qa`, `studio_render`, `studio_export_obj`, `studio_hot_reload`, `studio_worker_control`) + скилл `sdf-studio-direct`.
  - **UI Agent:** мост реального UI-ввода `sdf_studio_tester_daemon.exe` + `tester_cli.py` с семантической разметкой ImGui и модальным вводом путей (`--no-os-dialogs`) + скилл `sdf-studio-ui`.
  - **Эталонная проверка KX-7900 (`engine/bench/results/p040-agent-kx7900/`):** тестовые сборки `kx7900_ui_agent.sdfdoc` и `kx7900_direct_agent.sdfdoc`, рендеры и сравнительный отчёт.

### Версионирование в репозитории
- Добавлены `VERSION`, `engine/include/sdf_version.h`, `CHANGELOG.md` и паспорт релиза `docs/releases/BETA1.md`.
- Заголовок окна и бейдж верхней панели (`##TopBarRow1`) отображают текущую метку сборки (`SDF-Studio Beta 1` / `SDF Beta 1`).
