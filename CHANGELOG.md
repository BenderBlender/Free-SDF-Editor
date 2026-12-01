# История версий SDF-Studio

Формат основан на [Keep a Changelog](https://keepachangelog.com/ru/1.1.0/), нумерация — внутренние вехи `Beta N` с техническим semver-тегом.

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
