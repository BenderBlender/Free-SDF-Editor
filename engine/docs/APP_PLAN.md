# План приложения SDF-Studio (`P-005`)

**Статус документа:** Утверждённый архитектурный и инженерный план (`R-015`, консилиум `2026-11-29_p005-sdf-studio-plan` по правилам `R-017`).  
**Базовый движок:** `sdf_engine` / `sdf_runtime` (`P-004`, C++20 / DirectX 12 / HLSL SM 6.0–6.5, `233/233` CTest Release PASSED).  
**Цель продукта:** Нативный десктопный инструмент концепт-художника «цифровой воксельный пластилин + точный CSG» с текстовым документом сцены как источником истины (по образу и рабочему процессу **MagicaCSG**), перьевой лепкой **Wacom**, навигацией **SpaceNavigator**, конструктором существ (`pose-lab-ragdoll`) и многоуровневым Dual Contouring экспортом OBJ.

---

## 1. Цели, инварианты и ограничения

1. **Единицы измерения и точность:** базовая единица сцены `SceneDocument` и движка — миллиметры (`1 unit = 1 mm`), точность оценки полей `G6 <= 0.0001 mm`, нормали `G1 <= 2°` медиана, экспорт OBJ `G8`: `99%` вершин в пределах `<= 0.5 h`.
2. **Производительность (интерактив на RTX 4090 / desktop GPU):**
   - Рендер 1440p — `<= 4 ms` GPU (`G2`), UI + композитинг вьюпорта без `wait_idle()` и CPU readback кадра (60–120 FPS).
   - Отклик перетаскивания гизмо и мазка пера — `<= 3 ms` GPU/frame (`G3`/`G4`), без раздувания памяти и синхронных пересборок всей сцены при мелких правках.
3. **Текстовый источник истины (`R-015`):**
   - Первичный формат проекта — `.sdfdoc` (UTF-8 JSONC с полями совместимости).
   - Импорт/экспорт `.mcsg` (формат `MagicaCSG` v2 / Demo 0.7.3 v730) с round-trip сохранением неизвестных секций (`render`, `asset`, неизвестные ключи внутри объектов/операций) и палитры `palette[256]`.
   - Единственная история **Undo/Redo живёт в `SceneDocument`**, а не в `Engine::undo_stack`.
4. **Среда и сборочные ограничения (`R-001`, `R-008`):**
   - Все временные файлы, кэши и сборки строго на `M:` (`.work/`, `build/`), сторонние SDK/инструменты — `X:\_Soft_For_SDF\`, запрет записи на `C:`.
   - Не изменять пороги `bench_guard` и не ломать контракты `233/233` CTest движка.
   - `Dear ImGui v1.93.0` (`engine/third_party/imgui`, master-ветка) используется штатно с адаптивной схемой сплиттер-панелей и вкладок без зависимости от несовместимых флагов отсутствующей `docking`-ветки.

---

## 2. Модульная архитектура (`engine/` + `studio/`)

Рекомендуемая структура каталогов и библиотек CMake:

| Модуль / Target | Назначение | Ключевые классы и зависимости |
| --- | --- | --- |
| `sdf_engine` + `sdf_runtime` | Ядро SDF, BVH, LOD FP32 рендер, мазки, DC OBJ экспорт (`P-004`) | `sdf_engine::Engine`, минимальные non-breaking расширения для Zero-Copy UI и `live` sync |
| `sdf_studio_doc` (STATIC lib, тестируемая без GUI) | Текстовая модель сцены, кодек `.sdfdoc`/`.mcsg`, история Undo/Redo, компилятор CSG | `SceneDocument`, `McsgCodec`, `StudioHistory`, `DocumentCompiler`, `RigGraph` |
| `sdf_studio_core` (STATIC lib) | Контроллер приложения, мост синхронизации с `Engine`, камера, 3D-гизмо, ввод Wacom/SpaceNavigator, экспорт-поток | `EngineSync`, `CameraController`, `GizmoSystem`, `InputRouter`, `PenStrokeMachine`, `SpaceNavHid`, `ExportWorker` |
| `sdf_studio` (`WIN32` exe) | Главное Win32 + D3D12 (Waitable SwapChain) + Dear ImGui v1.93.0 приложение | `StudioApp`, `ViewportWindow`, `OutlinerPanel`, `InspectorPanel`, `PalettePanel`, `RigPanel`, `ExportDialog` |
| `sdf_studio_tests` (CTest) | Автономные unit + GPU интеграционные тесты каждой фазы | `sdf_doc_test`, `sdf_compiler_test`, `sdf_studio_bridge_hardware`, `sdf_studio_workflow_test` |

---

## 3. Технические контракты подсистем

### 3.1. Интеграция D3D12 + `Engine` + Dear ImGui (Zero-Copy Viewport)

**Проблема базового `P-004` API:** `Engine::present()` и `LodFp32Renderer::present()`/`present_async()` самостоятельно копируют `frame_tex` в `backbuffer` и вызывают `swapchain->Present(0, 0)`, а `frame_tex` создаётся лишь с `D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS`.

**Контракт интеграции (`Engine` <-> `SDF-Studio`):**
1. **Владение SwapChain на стороне `SDF-Studio`:**
   - Приложение создаёт `ID3D12Device`, `ID3D12CommandQueue (DIRECT)`, `IDXGISwapChain3` (2–3 `FrameSlot`, `DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT`, `SetMaximumFrameLatency(1)`), RTV heap, и передаёт `d3d12_device` и `d3d12_queue` в `Engine::CreateParams` с `dxgi_swapchain = nullptr`, `non_blocking_frames = true`, `wait_on_edit_sync = false`, `coarse_domain_pad_mm = 32.0f`.
   - `ImGui` получает shader-visible `CBV_SRV_UAV` кучу на `>= 64` дескрипторов (слот `0` — шрифт через `SrvDescriptorAllocFn` / legacy slot, фиксированный слот `1` — `frame_tex` SRV, остальные для пиктограмм/matcap-превью) и `ImGui_ImplWin32_EnableDpiAwareness()`.
2. **Минимальные безопасные расширения `Engine` / `LodFp32Renderer`:**
   - `void* d3d12_output_texture() const noexcept` — возвращает `ID3D12Resource*` (`frame_tex`, `DXGI_FORMAT_R8G8B8A8_UNORM`).
   - `uint64_t output_generation() const noexcept` — монотонно инкрементируется в `resize()` при пересоздании `frame_tex`.
   - `void transition_output_for_ui_read(void* graphics_cmd_list)` — записывает `ResourceBarrier` для `frame_tex` (`frame_state -> D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE`) и обновляет внутренний `impl_->frame_state`, чтобы следующий `render_step_async()` автоматически вернул ресурс в `UNORDERED_ACCESS` через `set_state()`.
   - `void wait_gpu_idle()` — обёртка над `renderer->wait_idle()` для безопасного `resize`/завершения.
3. **Порядок одного кадра:**
   - Проверка размера вьюпорта (`vp_w > 0 && vp_h > 0`, debounce при драге сплиттера; при изменении размера предварительно `wait_gpu_idle()`).
   - `engine.render(vp_w, vp_h)` — запускает compute-рендер + LOD-подгрузку в общую `DIRECT` очередь (без stall и без `Present()`).
   - Если `engine.output_generation() != cached_srv_gen`: пересоздать SRV в слоте `1` UI descriptor heap.
   - В UI command list (`frame_slot`): `engine.transition_output_for_ui_read(cmd_list)` -> barrier `backbuffer: PRESENT -> RENDER_TARGET` -> Clear RTV -> `ImGui::Render()` (`ImGui::Image((ImTextureID)srv_gpu_ptr, viewport_size)`) -> `ImGui_ImplDX12_RenderDrawData` -> barrier `backbuffer: RENDER_TARGET -> PRESENT` -> Execute -> `swapchain->Present(1, 0)` (или `0, 0` в uncapped режиме) -> Signal fence `FrameSlot`.

### 3.2. Текстовый формат `SceneDocument`, `.mcsg` и `DocumentCompiler`

**Данные документа (`sdf_studio_doc`):**
- `DocumentMeta`: формат/версия (`sdfdoc_v1` / `mcsg_v2` / `mcsg_v730`), единицы (`mm`), параметры камеры, настройки сетки/экспозиции, неизвестные корневые секции (`extra_root`).
- `MaterialPalette`: таблица `mtl[]` (поверхность, металл, шероховатость, тип: clay/metal/glass/emit) и `palette[256]` (RGBA).
- `GroupDef` (`id`, `name`, `csg_ops[]`, `bone_id`, `extra_fields`): упорядоченный список CSG-операций/штрихов с полями `op` (`union`, `sub`, `extrude`, `revolve`, `intersect`, `replace`...), `type` (`cube`, `cylinder`, `sphere`, `cone`, `torus`, `capsule`, `roundcone`, `link`, `hexprism`, `coin`, `ellipsoid`, `polygon`, `bpoly`, `bezier`, `jt`...), `t[3]`, `r[9]`, `s[3]`, `blend_mode`, `k`, `res`, `mid`, `mid2`, `rgb`, `half` (X/Y/Z зеркалирование), `stroke_samples` (для перьевых групп), `extra_fields`.
- `ObjectNode` (`id`, `cid -> GroupDefId`, `name`, `parent_id`, `visible`, `locked`, `t[3]`, `r[9]`, `s[3]`, `pivot_t[3]`, `pivot_r[9]`, `res`, `mid`, `mid2`, `half`, `bone_id`, `extra_fields`). Инстансинг MagicaCSG (`car.mcsg`: `91 GroupDef -> 155 ObjectNode`) реализуется нативно: правка `GroupDef` мгновенно перекомпилирует все инстансы, `Make Unique` клонирует `GroupDef` для выбранного `ObjectNode`.
- `RigGraph`: граф костей в формате `pose-lab-ragdoll` (совместимом с `voxel-clay/src/creature.js`) с привязками `bone_id`.

**Лексика `.mcsg` и совместимость:**
- Текстовый поток без внешних корневых `{}` на верхнем уровне, допускает `//` однострочные комментарии и JSON-узлы без запятых между соседними полями/объектами; числа в старых версиях могут быть строками (`"1.0 -0.5 0.0"`).
- `McsgCodec`: собственный детерминированный токенизатор + AST-парсер, сохраняющий порядок/состав неизвестных ключей и не допускающий падений на пустых `csg[]`, пропущенных секциях или `NaN/Inf` (строгая валидация до принятия документа).

**Компиляция `DocumentCompiler -> Engine`:**
1. **Нормализация матриц и `det < 0` (`88` матриц в 5 фикстурах):**
   - `validate_transform()` в `Engine` сегодня требует `det >= 0.9`, хотя `sdf_transform.hlsli` использует ортонормированные строки `to_local` и корректно оценивает SDF даже для отражений (`det = -1`).
   - В `Engine` добавляется разрешённый путь для ортогональных трансформов с `|det| == 1` (`validate_transform_allow_reflection`), при сохранении старых unit-контрактов; для `Capsule`/`RoundCone` отражение также применяется к локальным точкам `a, b`. Для принципиально асимметричных незеркалируемых примитивов выставляется диагностика `DiagnosticKind::MirroredPrimitive`.
2. **Анизотропный масштаб `s = (sx, sy, sz)`:**
   - Для `cube -> Box/RoundedBox` анизотропный масштаб умножает размеры `(hx, hy, hz)` в `params[0..2]` при `uniform_scale = 1` без потери точности.
   - Для радиальных/сплайновых форм в `P5.1–P5.2` применяется геометрически корректный допуск/аппроксимация с пометкой `DiagnosticKind::AnisotropicApproximation`, а в `P5.4` вводятся нативные `Ellipsoid` и дополнительные профили в HLSL/CPU.
3. **Пивоты (`t, r, s, pivot_t, pivot_r`) и `half`:**
   - Составная мировая матрица объекта строится строго в согласованном порядке (проверяется юнит-тестом по `car.mcsg`, включая `wheel`-инстансы и оси симметрии `half`), причём `half` (зеркалирование MagicaCSG) разворачивается либо как инстанс-копия с отражённой матрицей (без потерь и при произвольных поворотах).
4. **Инструкции `BrickInstruction` и лимиты (`depth <= 8`, `max_groups`):**
   - Режим `Begin/End` испускается только при необходимости скоупа (ненулевой `blend`, нетривиальная булева операция объекта или сложная группа) — это экономит глубину стека (`<= 8`) и бюджет групп. При большом числе независимых штрихов/групп лимит `max_groups` в `Engine::CreateParams` поднимается (после проверки адресной разрядности групповых индексов в шейдере в `P5.1`).
5. **Быстрая синхронизация без `Engine::undo_stack`:**
   - Новый метод `Engine::apply_compiled_scene(std::span<const Edit> edits, std::span<const BrickInstruction> instructions, const SceneSyncHints& hints)`:
     * при совпадающей топологии инструкций патчет изменившиеся `Edit` через `update_edits_incremental()` (`EditBVH::refit` при `coarse_domain_pad_mm >= 32.0f`);
     * при структурных правках вычисляет `DirtyRegion` и вызывает `apply_scene_dirty()`.
   - Карта соответствия `DocMapping` (`ObjectId + OpId <-> vector<gpu_edit_idx>`) обеспечивает мгновенный переход от `Engine::pick()` обратно к узлу в Outliner и Гизмо.

### 3.3. История (`Undo/Redo`), Выбор, 3D-Гизмо и Ввод

1. **Единое Undo/Redo (`StudioHistory`):**
   - Команды хранят компактные диффы/снимки затрагиваемых `GroupDef` / `ObjectNode` / `RigGraph` и текущее выделение.
   - Непрерывный drag гизмо или ползунок в инспекторе работает в режиме *Live Preview* (`apply_compiled_scene` на 60–120 Hz без записи в историю) и фиксирует **ровно 1 запись Undo** на `MouseUp` (или откат при `Esc`).
   - Весь мазок Wacom записывается одной `StrokeCommand` по завершении штриха (`end_stroke()`).
2. **Выделение и 3D-Гизмо:**
   - Клиентские координаты ImGui viewport переводятся в физические пиксели `frame_tex` с учётом Per-Monitor DPI (`viewport_origin`, `viewport_size` -> `[0..vp_w, 0..vp_h]`).
   - Приоритет нажатия: `ImGui WantCapture` (вне канвы) -> **CPU тест осей/колец 3D-Гизмо** (Translation / Rotation / Scale в локальных или мировых осях, `Tab` переключает **World / Shape** режим по MagicaCSG) -> `Engine::pick(px, py)`.
   - Навигация камеры строго как в `hotkey.txt` MagicaCSG (`ПКМ` — орбита, `СКМ` — панорамирование, `Колесо` / `Alt+ПКМ` — зум, `F` — фокус на выделении, `1/3/5/7` или орто-переключатель), плюс свободная 6-DoF камера.
3. **Перо Wacom (`WM_POINTER`) — state machine без зависаний:**
   - Обработка `WM_POINTERDOWN`, `WM_POINTERUPDATE`, `WM_POINTERUP`, `WM_POINTERCAPTURECHANGED`, `WM_POINTERLEAVE`, `WM_KILLFOCUS` и `GetPointerPenInfoHistory()` (полная частота опроса пера Wacom `>= 200 Hz` с `pressure`, `tilt`, `barrel button`).
   - **Гарантия от блокировки движка:** уход окна из фокуса, потеря захвата или перемещение пера на UI-панель немедленно переводят автомат в состояние завершённого мазка с вызовом `engine.end_stroke()` и коммитом `StrokeCommand`, чтобы `has_active_stroke()` никогда не зависал в `true`.
   - Кривые радиуса и сглаживания от давления пера конвертируются в `StrokeSample` и подаются через `begin_stroke / add_stroke_samples / end_stroke`, не раздувая `max_groups`.
   - Для 3D-курсора пера и быстрого приземления на поверхность (`pick_surface_fast`) в `P5.3` исключается перестройка полного `BrickProgram` BVH на каждый промежуточный сегмент (опора на хвостовые сегменты + опциональный локальный depth-пробник).
4. **3D-мышь `SpaceNavigator` (`WM_INPUT` HID):**
   - Регистрация `RAWINPUTDEVICE` для `UsagePage = 0x01, Usage = 0x08` (Multi-axis Controller, фильтр VID `0x046D` Logitech / `0x256F` 3Dconnexion).
   - Разбор раздельных HID-репортов (`Report ID 1`: 3×`int16` трансляция, `Report ID 2`: 3×`int16` вращение, `Report ID 3`: биты кнопок), мёртвая зона, экспоненциальная кривая отклика, обязательная фильтрация по фокусу окна и независимая от FPS интеграция по `dt` (`ImGui::GetIO().DeltaTime`).

### 3.4. Многопоточный `export_obj` и Конструктор существ

1. **Неблокирующий экспорт OBJ (`P5.4`):**
   - Метод `Engine::snapshot_program()` снимает потокобезопасную копию `{world_edits, instructions}`.
   - Расширение `export_program_to_obj(..., ExportProgressCallback, std::atomic<bool>* cancel)` запускается в фоновом `std::jthread`, передаёт проценты и количество треугольников в UI-прогрессбар и корректно прерывается по кнопке «Отмена» (с удалением незавершённого `.tmp`), не трогая `Renderer` на основном потоке.
2. **Конструктор существ (`pose-lab-ragdoll`, `P5.5`):**
   - Поддержка импорта/редактирования графа костей `pose-lab-ragdoll` из `voxel-clay/src/creature.js`.
   - Привязка деталей/групп к `bone_id`: поворот сустава в позе пересчитывает `Transform` привязанных фрагментов в `DocumentCompiler` и обновляет сцену через `update_edits_incremental` (`EditBVH::refit`) с бюджетом `< 3 ms`.

---

## 4. Фазы разработки и критерии готовности (`P5.0 .. P5.5`)

Каждая фаза завершается сборкой `Release`, прогоном **всех** существующих 233+ тестов движка + новых тестов фазы, проверкой визуального результата и обновлением прогресса в Прорабе.

### Фаза P5.0 — Каркас приложения и Zero-Copy D3D12/ImGui Viewport
- **Состав работ:**
  1. Добавить `d3d12_output_texture()`, `output_generation()`, `transition_output_for_ui_read()`, `wait_gpu_idle()` в `LodFp32Renderer` и `Engine`.
  2. Создать таргет `sdf_studio` (`engine/studio/`), `WIN32` окно с Per-Monitor DPI, Waitable SwapChain (2 `FrameSlot`), расширенную `ImGui` SRV-кучу (`>= 64`), обработку `WM_SIZE = 0` и `DEVICE_REMOVED`.
  3. Построить 3-панельный адаптивный интерфейс на штатном `Dear ImGui v1.93.0`: вверху меню/тулбар и FPS/GPU метрики, слева Outliner/стек, по центру Zero-Copy `ImGui::Image` вьюпорт (оставляя прямую проекцию без CPU readback), справа инспектор + палитра.
  4. Базовая орбитальная камера MagicaCSG (`ПКМ`/`СКМ`/`Колесо`/`F`), тестовая сцена-примитив при старте, горячие клавиши отладочных видов (`Clay / Bricks / LOD / Normals`).
- **Критерии приёмки P5.0:**
  - `233/233` старых CTest зелёные + новый `sdf_studio_viewport_hardware` тест: `100` циклов `resize` (включая `0x0` и переход `720p <-> 1440p`) без утечек и ошибок D3D12 Debug Layer (`0` warnings/errors), стабильный вывод кадра без CPU `readback_frame`.
  - Визуальный PNG-скриншот интерфейса приложения с живым вьюпортом на `1440p`.

### Фаза P5.1 — Контракт синхронизации `EngineSync`, `SceneDocument` и `.mcsg` кодек
- **Состав работ:**
  1. Добавить `Engine::apply_compiled_scene()` (минуя `Engine::undo_stack`) и поддержку ортогональных отражений `det < 0` в `Transform` для `DocumentCompiler`, установить дефолтный `coarse_domain_pad_mm >= 32.0f` для редактора.
  2. Реализовать библиотеку `sdf_studio_doc`: `SceneDocument`, `McsgCodec` (парсер/писатель `.mcsg` v2/v730 + `.sdfdoc` JSONC), валидатор документа и сохранение всех неизвестных полей/`palette[256]`.
  3. Реализовать `DocumentCompiler`: разворачивание `cid`-инстансов, `half`-симметрии, расчёт `t/r/s` и `pivot_t/pivot_r`, контроль `depth <= 8` и диагностику неподдерживаемых/аппроксимированных конструкций.
- **Критерии приёмки P5.1:**
  - Новый CTest `sdf_doc_test`: безошибочный парсинг, компиляция и round-trip сохранение всех **5 фикстур** `.mcsg` (`car`, `tachikoma`, `tire`, `cat`, `castle`) с проверкой количества групп/объектов (`car`: `91 -> 155`), неизвестных полей и `det < 0` матриц (`88/408`).
  - Тест детерминизма `EngineSync`: загрузка сцены -> модификация через `apply_compiled_scene` -> откат -> побитовое совпадение хэша `test_only_hash_k4_bricks()` + визуальный рендер `car.mcsg` и `tachikoma.mcsg` в отчёте.

### Фаза P5.2 — Ядро редактора MagicaCSG (Outliner, `Tab` World/Shape, 3D-Гизмо, `Undo/Redo`)
- **Состав работ:**
  1. Полноценный Outliner (дерево `ObjectNode`, группировка, видимость/замок, фильтр поиска) и CSG-стек операций (`OpNode`: `Union/Sub/Intersect`, `Blend None/Smooth/Chamfer`, `k`, примитивы).
  2. Операции с инстансами: перетаскивание порядка, дублирование как инстанс vs **Make Unique**, переключатель `res` на группе/объекте с отображением влияния на LOD.
  3. Переключатель `Tab` (**World / Shape**), точный `Engine::pick()` с DPI-преобразованием и CPU 3D-Гизмо (`T / R / S`, локальные/мировые оси, шаг привязки `Snap`), перехватываемое до пикинга модели.
  4. Единая командная система `StudioHistory` (`Undo/Redo`, `Ctrl+Z` / `Ctrl+Shift+Z`) с объединением live-драга в 1 команду на `MouseUp`.
- **Критерии приёмки P5.2:**
  - Сквозной сценарий (CTest `sdf_studio_workflow_test` + интерактив): загрузка `car.mcsg` -> клик по колесу (`Pick` находит нужный `ObjectNode` и общую `GroupDef`) -> сдвиг 3D-гизмо (все инстансы колеса или выбранный объект меняются за `< 3 ms`) -> `Undo`/`Redo` -> `Make Unique` -> сохранение в `.sdfdoc` / `.mcsg` и повторная загрузка с совпадением сцены.

### Фаза P5.3 — Перо Wacom (`WM_POINTER`), `SpaceNavigator` (`WM_INPUT`) и быстрый Pick
- **Состав работ:**
  1. Интеграция `WM_POINTER*` и `GetPointerPenInfoHistory()` в Win32 цикл окна с корректным арбитражем против `ImGui` и обязательным авто-завершением штриха при потере захвата/фокуса.
  2. `PenStrokeMachine`: сэмплирование мазка от давления пера, маппинг на `Engine::begin_stroke / add_stroke_samples / end_stroke`, 1 `StrokeCommand` в `StudioHistory`, поддержка `sub`-вычитания (кнопка пера / Alt) и сглаживания `k`.
  3. Оптимизация `pick_surface_fast` во время штриха (исключение O(N) пересборки `BrickProgram` BVH на каждый промежуточный сегмент; быстрый hit-plane / хвостовой BVH).
  4. `SpaceNavHid`: нативный RawInput HID-драйвер для `SpaceNavigator` (Report ID `1/2/3` `int16`, мёртвая зона, `dt`-интеграция, настраиваемые оси и пороги).
- **Критерии приёмки P5.3:**
  - Аппаратно-симулированный тест `WM_POINTER` серии из 200 отсчётов: средний `edit_to_ready_ms <= 3 ms`, ни одного потерянного `end_stroke()` при прерывании фокусом/UI, откат всего штриха одним `Ctrl+Z`.
  - Unit-тест декодера RawInput HID-пакетов SpaceNavigator на детерминированных байтовых кадрах.

### Фаза P5.4 — Материалы/цвет в шейдере, Async `export_obj` и расширение SDF-форм
- **Состав работ:**
  1. Кодирование индекса материала/цвета палитры в `Edit::_pad[0..2]` + легковесный буфер/оценка цвета ближайшего активного примитива поверхности в `render_fp32_lod.hlsl` (без увеличения веса `gAtlas R16_SNORM`). Панель `Palette[256]` + `Material` редактор в UI.
  2. `Engine::snapshot_program()` + `std::jthread` обёртка `ExportWorker` над `export_program_to_obj()` с прогрессом и флагом отмены в диалоге экспорта OBJ.
  3. Новые аналитические примитивы из нужд `.mcsg` (минимум `Ellipsoid` и точное вращение профилей/цилиндров с анизотропией) с полной проверкой `G6 <= 0.0001 mm` и `ConservativeAll` BVH-баундами.
- **Критерии приёмки P5.4:**
  - Тест отмены экспорта OBJ (запуск 5M-поли экспортной задачи и отмена через 50 мс — корректный выход потока без падений и мусорных файлов).
  - Точность `G6 <= 0.0001 mm` для новых примитивов, цветные рендеры `car.mcsg` / `tachikoma.mcsg` с разными `mtl[]`.

### Фаза P5.5 — Конструктор существ (`pose-lab-ragdoll`), приёмка `P-005` и отчёт
- **Состав работ:**
  1. Подсистема `RigGraph`: загрузка/сохранение графа суставов `pose-lab-ragdoll` (из `voxel-clay/src/creature.js`), редактор пропорций/костей и панель позы в UI.
  2. Привязка `GroupDef` / `ObjectNode` к `bone_id` и пересчёт локально-мировых трансформов через `EditBVH::refit` при вращении сустава (`< 3 ms`).
  3. Сквозное тестирование всего приложения `SDF-Studio`, проверка сценариев лепки мех-концепта / импорта `.mcsg`, сборка финального интерактивного HTML-отчёта (`http://127.0.0.1:8790/p005-sdf-studio/report_p005.html`) и предъявление `P-005`.
- **Критерии приёмки P5.5:**
  - Поворот костей графа обновляет композитную модель за `<= 3 ms` GPU (пока активные изменённые кости укладываются в порог `apply_scene` без полного сброса).
  - `100%` зелёный `CTest` всей линейки (`P-004` + `SDF-Studio`), подтверждённый HTML-отчёт с серией визуалов и метриками, предъявление `P-005` в `waiting`.
