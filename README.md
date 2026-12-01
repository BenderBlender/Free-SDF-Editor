# Free-SDF-Editor (SDF-Studio) — **Beta 1.1** (`0.1.1-beta.1`)

> **Статус релиза:** Текущий `main` и тег `v0.1.1-beta.1` фиксируют **обновление `Beta 1.1` (`0.1.1-beta.1`)** поверх первой бета-версии `Beta 1` (`v0.1.0-beta.1`).  
> Для параллельного эксперимента по новой системе **навигации и скульптинга** подготовлен подробный handoff-документ: [docs/handoffs/EXPERIMENTAL_NAV_SCULPT_HANDOFF.md](docs/handoffs/EXPERIMENTAL_NAV_SCULPT_HANDOFF.md).

### Что добавлено в `Beta 1.1` (относительно `Beta 1`)
- Разделены вкладки `Model` и `Rig` (`F3`, `LeftPanelTab::Rig`), добавлены папки с пивотом в `OBJECTS` и `Pass-through` / `CSG Scope` группы в `CSG STACK`, мульти-выделение `Shift`/`Ctrl`, переключатель пивота `Ctr`/`Act` и поддержка `create_folder` / `reparent_object` / `ungroup_folder` в MCP (`studio_apply_ops`).
- Реализован 2-уровневый UX MagicaCSG (`Whole Op -> Point`) и 1-кликовый drag для `TubeCurve` / `PipePath` / `bpoly`, направленное `Ctrl+Click` продление кривых и сплайн-углы `bpoly` (`v_smooth` / `v_handles`).
- Реализованы 3D **Loft-поверхности с редактируемыми сечениями** (`TubeStructMode::Loft`, до `16` станций × `<= 32` сегментов, режим `[Whole | Spine | Sections]`, штампы `Circle / Square / Hex / Airfoil`, `PathRender + OIDN` и round-trip `.sdfdoc` / `.mcsg`).
- Полный список изменений и проверок: [docs/releases/BETA1_1.md](docs/releases/BETA1_1.md) и [CHANGELOG.md](CHANGELOG.md).

<p align="center">
  <img src="docs/media/beta1_studio_kx7900_ui.jpg" alt="SDF-Studio Beta 1 Viewport & UI (KX-7900)" width="49%" />
  <img src="docs/media/kx7900_pathrender_oidn.jpg" alt="KX-7900 PathRender + OIDN" width="49%" />
</p>

## О проекте / Overview

**Free-SDF-Editor (SDF-Studio)** — десктопный инструмент 3D-концептинга сложных механических и органических форм без треугольной топологии на этапе лепки и моделирования:

- **Нативное SDF-ядро (`engine/`):** разреженный кэш расстояний `BrickAtlas` на GPU (Direct3D 12), инкрементальное перестроение грязных регионов через `EditBVH`, трилинейное пересечение и непрерывные нормали с единым общим математическим ядром HLSL/C++ (`hlsl++`).
- **Режимы визуализации и рендера:** `Clay`, `Shaded` (PBR + HDRI IBL + материалы палитры и на объект/операцию), `PathRender` (накопительный трассировщик путей с поддержкой шумоподавления Intel OIDN 1.x / GPU Bilateral) и отладочные виды кэша (`Bricks`, `LOD Levels`, `Steps`, `Error`, `Normals`).
- **Неразрушающий CSG-стек (`engine/studio/doc/`):**
  - Операции `Union`, `Subtract`, `Intersect` с настраиваемым `Smooth`, `Round`, `Bevel`, `Chamfer`, `Shell`, `Hole` и окраской вырезов (`Paint Cut` / override материала);
  - Примитивы: `Box`, `Sphere`, `Cylinder`, `Torus`, `Capsule`, `Cone`, `Link`, `HexPrism`, `PipePath`, `TubeCurve` (многоточечные кривые с 2D-редактором сечения, профилем спада, гофрой и металлическими тросами), параметрические шестерни (`Parametric Gear`), `Symmetry / Mirror`, `Array` (1D/2D/3D, круговой, по кривой), иерархическое меню `Kitbash` (`Механика`, `Робототехника`);
  - Родной формат сцен `.sdfdoc`, импорт/экспорт `.mcsg` и экспорт геометрии в `.obj` (Dual Contouring с сохранением острых кромок).
- **Ввод и эргономика (`engine/studio/input/`):** интерфейс в духе MODO / MagicaCSG / Substance 3D Modeler, 3D-гизмо `Move / Rotate / Scale`, 3D-курсор попадания по поверхности, референс-плоскости, поддержка пера (Wacom) и 3D-мыши SpaceNavigator, а также горячая перезагрузка сцены в открытую студию (`StudioLiveServer`).
- **Два санкционированных входа для AI-агентов:**
  1. **Direct Agent (`tools/sdf_studio_mcp/` + `sdf_studio_cli.exe`):** локальный stdio MCP-сервер `sdf-studio` и JSON-интерфейс поверх движка (CRUD CSG-стека, `PipePath`/`TubeCurve`, `Gear`, `Kitbash`, материалы, `surface_probe`, математический QA зазоров/контактов, безголовый `render`, `.obj`-экспорт и `studio_hot_reload`).
  2. **UI Agent (`tools/sdf_studio_tester/` + `sdf_studio_tester_daemon.exe`):** мост реального пользовательского интерфейса ImGui (`--no-dialogs`, семантическая разметка виджетов, клики/перетаскивание, скриншоты).

<p align="center">
  <img src="docs/media/kx7900_shaded_iso.jpg" alt="KX-7900 Shaded Isometric View" width="70%" />
</p>

## Структура репозитория

| Директория / Файл | Описание |
| --- | --- |
| `engine/` | C++20 / Direct3D 12 движок, HLSL-шейдеры (`shaders/`), `SDF-Studio` UI и агентский CLI (`studio/`), автотесты (`tests/`), спецификации архитектуры (`docs/designs/`) |
| `bench/` | Общие цели бенчмарков и проверок точности/производительности |
| `tools/sdf_studio_mcp/` | Zero-dependency MCP-сервер `sdf-studio` поверх `sdf_studio_cli.exe` |
| `tools/sdf_studio_tester/` | Клиент UI-моста `tester_cli.py` для работы со студией через реальный GUI |
| `.agents/skills/`, `.claude/skills/` | Навыки и регламенты для Direct-агента (`sdf-studio-direct`) и UI-агента (`sdf-studio-ui`) |
| `examples/kx7900/` | Эталонные сцены робота KX-7900 (`kx7900_direct_agent.sdfdoc`, `kx7900_ui_agent.sdfdoc`), QA-отчёты и рендеры из Beta 1 |
| `voxel-clay/` | Ранний веб-прототип и тесты на Three.js (`src/`, `qa/`) |
| `docs/releases/BETA1.md`, `CHANGELOG.md`, `VERSION` | Паспорт выпуска Beta 1, история изменений и маркер версии |
| `.mcp.json.example` | Шаблон подключения MCP-сервера `sdf-studio` |

## Сборка из исходников (Windows)

### Требования
- Windows 10/11 (x64) и GPU с поддержкой **Direct3D 12**
- Visual Studio 2022 (`MSVC` с поддержкой `C++20`) и Windows 10 SDK
- `CMake >= 3.28`
- `dxc` (DirectX Shader Compiler; путь можно задать через `-DDXC_PATH=...`)
- Python 3.10+ (для MCP-сервера `tools/sdf_studio_mcp/server.py` и `tester_cli.py`)
- *(Опционально)* Intel Open Image Denoise 1.x (`OpenImageDenoise.dll`, `tbb.dll`, `tbbmalloc.dll` рядом с `sdf_studio.exe`) и `.hdr`-файлы окружения

### Конфигурация, сборка и тесты

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release -- /m:8
cmake --build build --config Release --target sdf_studio_tester_daemon -- /m:8
ctest --test-dir build -C Release --output-on-failure
```

Запуск студии с примером KX-7900:

```powershell
.\build\bin\Release\sdf_studio.exe --load examples\kx7900\kx7900_direct_agent.sdfdoc
```

## Подключение AI-агентов (MCP и UI-мост)

1. Скопируйте [.mcp.json.example](.mcp.json.example) в `.mcp.json` и при необходимости скорректируйте путь к `--cli` (`build/bin/Release/sdf_studio_cli.exe`).
2. Инструкции для программного агента описаны в [.agents/skills/sdf-studio-direct/SKILL.md](.agents/skills/sdf-studio-direct/SKILL.md), для агента через меню — в [.agents/skills/sdf-studio-ui/SKILL.md](.agents/skills/sdf-studio-ui/SKILL.md).

## Известные заметки версии **Beta 1.1** (`0.1.1-beta.1`)
- На полном прогоне `ctest --test-dir build -C Release --output-on-failure` перед фиксацией `Beta 1.1` прошли все **`243/243`** тестов (`127.64 sec`, включая `pen_strokes_g4_tests`, `sdf_doc_test`, `sdf_studio_workflow_test`, `sdf_studio_input_test` и `sdf_studio_agent_test`). *(Примечание: при повышенной фоновой нагрузке на GPU Windows WDDM диагностический `10k g1_verify` в `pen_strokes_g4_tests` работает близко к лимиту `50 ms` `bench_guard`.)*
- См. также [docs/releases/BETA1_1.md](docs/releases/BETA1_1.md), [docs/releases/BETA1.md](docs/releases/BETA1.md), [CHANGELOG.md](CHANGELOG.md) и [docs/handoffs/EXPERIMENTAL_NAV_SCULPT_HANDOFF.md](docs/handoffs/EXPERIMENTAL_NAV_SCULPT_HANDOFF.md).
