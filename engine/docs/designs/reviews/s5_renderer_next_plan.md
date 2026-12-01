# S5: от проверенного атласа к кадровому renderer

2026-11-24. Draft для review. Основание: `ENGINE_DESIGN.md` §4/7, S5/S7; `research/sdf-ref/paper-lowres.txt` §2/3/4; реальные S4/S5 исходники. **Рекомендация: начать сейчас с reusable ResidentRenderScene preparation, затем довести её до первого кадра произвольной камеры с matcap.** Это уже согласованный S5; отдельного решения владельца для продолжения не требуется. Полный renderer не объявляется реализованным этим первым изменением.

## Что действительно готово

| Источник | Переиспользовать | Ограничение |
|---|---|---|
| `brick_atlas_layout.*`, `bake.hlsl`, `BrickProgram` | Проверенный pack, выбранные программы, 8³ nodes/7³ cells, R16_SNORM, произвольные physical slots | Сами по себе не дают renderer residency/LOD |
| `oracle_frame_bench.cpp`, `oracle_native_scene.*`, `oracle_scene.*` | Реальная сцена1000 операций,1456 jobs, grid26×14×4, atlas104×112×64, domain[−91,91]×[−49,49]×[−14,14], h=1, сертификаты BAKE | Камера+Z, shading — простой свет; exact S2 first-hit тоже+Z |
| `cell_intersection.hlsli` | Точный integer node contract, nodal rejection, FP64 interval Bernstein, first-root/status semantics | Вход — точные binary32 endpoints; это не автоматически solver исходного camera ray |
| `atlas_dda.hlsli`, traversal bench | Правила closed segments/ownership, metadata/status/raw/seams, independent trace/oracle | D∈{−1,0,1}, integer ticks, bbox14³; generic DDA не готов |
| `atlas_texture_readback.*`, `bench_d3d12.*` | Root/PSO, FP64 check, barriers, timestamps, guard, raw readback; новый context кеширует pipeline | Ресурсы создаются заново; caps1440p/64MiB diagnostic outputs; не persistent render backend |

Запланированные `engine/shaders/render.hlsl`, `engine/src/render.cpp`, `bench/render_bench.cpp` пока отсутствуют. Старые `raymarcher.hlsl`, `raymarch_ps.hlsl` и window bench — pilots: float brick buffer, pitch8, threshold hit, missing→large distance; их нельзя связать с новым R16 атласом заменой имени shader. `brick_cache.hlsli` имеет другую базовую сетку/ключи и упрощённую вставку; `OctreeAtlas::upload_to_gpu`/`GPUMemoryManager::upload_hash_table` — stubs. Действительная sparse/LOD-интеграция ещё нужна.

## Ближайшая реализация: ResidentRenderScene preparation

**Один отдельный законченный PR/срез:** `engine/include/render.h`, `engine/src/render.cpp`, CPU tests и использование объекта существующим S4 hardware fixture. Без camera solver, нового FP32 kernel или объявления готового render(view,target).

### Inputs / ownership / outputs

**Prepare input:** проверенный `BrickProgram` (или edits+ordered instructions, через существующий constructor), положительные `spacing/band`, placements `{logical brick, physical slot}`, texture extent. Данные `OracleEdit` остаются в bench: адаптер строит native edits и вызывает общий engine API. В production header не переносить зависимости от oracle bench.

**Prepare output:** владеющий immutable CPU snapshot:

- `PackedAtlasBake` с **побитово прежними bytes/constants**; новые metadata лежат отдельно и не меняют offsets/32-byte BAKE ABI;
- доверенные jobs, logical brick bounds и dense lookup `coordinate→jobIndex` текущего ограниченного resident объёма; `UINT_MAX` означает Missing/Unknown, никогда доказанную пустоту;
- physical ownership, atlas extent, spacing/band/evaluationBand, число nodes/jobs и проверенные размеры GPU views;
- состояния resident/sign certificate. До получения данных конкретного BAKE знак **Unknown**, даже если CPU SDF предполагает пустоту.

Векторные входы копируются или перемещаются во владение snapshot; не хранить spans/pointers на временный fixture. Изменение edits/program/placements/spacing создаёт новый snapshot и аннулирует старый certificate. CPU preparation не владеет внешним ID3D12Device/queue; будущий renderer будет владеть своим GPU resource set, ссылающимся на immutable scene revision. h=1 этого fixture хранится буквально: он не является уровнем k сетки0.0125·2^k и не должен получать фиктивный номер такого уровня.

**Finalize/certify input:** полный raw `int16` snapshot R16 атласа, полученный после BAKE именно этой prepared revision, и trusted association с запуском. Проверить размер/ownership/valid codes/seams/unused sentinel. **Output:** immutable certified metadata: для каждого brick min/max его512 **фактических** integer codes; класс StrictPositive, StrictNegative либо MayContainRoot. До финализации запрещён sign skip. min>0 или max<0 — точный сертификат отсутствия нуля интерполированного кэша во всём brick; наличие zero запрещает strict skip. Resident и NoRoot — разные понятия.

На этом первом срезе финализация из уже существующего preflight readback допустима: это подготовка статической сцены, не readback на каждый pixel/frame. Следующая GPU-интеграция создаст те же summaries после BAKE на GPU в той же revision и с UAV barrier. Эта замена не требует смены metadata semantics.

### Проверки metadata, размеров и ошибок

- Проверять и logical uniqueness, и physical uniqueness; нынешний pack проверяет физическую, поэтому duplicate logical key нужно отклонить явно. Missing внутри bounding grid сохранить как unknown. Не вводить произвольное ограничение камеры/направлений ради этого CPU API.
- Все grid products, atlas texel products, offsets и bytes считать checked size_t/uint64 до выделения/сужения. Bounds каждой view/load охватывают всю запись; от root descriptor нельзя получать длину через GetDimensions. Действующие ограничения конкретного hardware helper сохраняются; engine layout не выдаёт malformed allocation за resident.
- Lattice bounds — целочисленные; world bounds получать по принятому S4 преобразованию, не по другой арифметической формуле. Uniform spacing и conversion error для будущего camera ray описать в следующем численном spec.
- Integer min/max имеет **нулевую арифметическую ошибку относительно decoded cache**. Это не сертификат ошибки относительно исходного SDF. Проверка selected/full source field, SNORM quantization и outward `node_error` остаётся отдельным S4 certificate; не выдумывать новый допуск и не смешивать его с доказательством nodal sign.
- Проверять все occupied raw nodes!=−32768, unused==−32768, дубликаты logical nodes совпадают. Сам по себе этот storage certificate не доказывает соответствие программе: сохранить существующие независимые S4 field checks.

### Перенос и измеримые проверки

1. Вынести из `oracle_frame_bench.cpp` построение placements/jobs/lookup и generic чтение/проверку raw layout; формулы камеры, режимы A/B/C, S2-only domain/16-instruction checks оставить в bench. Не переносить ограничения S2 как ограничения общего API.
2. CPU: prepared BAKE bytes/constants побитово равны прямому `pack_atlas_bake` на реальном1000-edit fixture;1456 logical lookups дают прежние jobs; permutation physical slots меняет только физическую раскладку. Проверить duplicate logical/slot, out-of-range, checked size overflow и sparse hole→Unknown.
3. GPU, существующий BAKE: те же745472 occupied raw codes и независимые S4 source checks; prepared/certified metadata правильно адресует каждый node. CPU summary min/max сравнить с прямым перебором всех512rawcodes каждого brick; all-positive/all-negative/zero/mixed примеры дают точные классы. Negative sentinel/seam отклоняет всю revision. После появления GPU summary сравнить все min/max/class bits с этим эталоном.
4. Сохранить counts classes/unknown, layout и raw hashes, CPU prepare/finalize time и BAKE time отдельно. Никакого нового threshold acceptance для этого вспомогательного шага.

## Следующие исполнимые срезы до первого renderer

**A. Camera и общий intersection adapter, затем сразу небольшой законченный кадр.** `render.hlsl` получает произвольные ortho/perspective camera rays и resident prepared scene; `render.cpp` хранит atlas/lookup/outputs между кадрами. Определить фактический луч raw binary32 lattice O,D, near/far и преобразование world/depth. Обходить brick, затем cell, пропуская только certified NoRoot. Boundary events считать от исходного луча без epsilon shifts; доказанные ties обрабатываются совместно. Неопределённый порядок отправлять на более точный путь.

**Критический blocker:** `(face−O)/D` произвольной камеры обычно рационален; округление концов участка в float с последующим текущим `cell_first_hit` доказывает пересечение другого отрезка. Нужен reviewed adapter, строящий огибающие polynomial/controls **из исходных O,D и t interval**; FP64 fallback пересчитывает от этих данных, не от уже округлённого FP32 polynomial. Closed endpoints/inside starts сохраняют принятый first-root contract. Сначала небольшой кадр с этим доказанным adapter, analytic trilinear gradient, matcap texture и depth/status; не останавливать направление работы на ещё одном isolated solver benchmark.

**B. Production FP32 + выборочный FP64.** Основной shader: integer brick/cell sign certificates → FP32 огибающие и ordered root search. На uncertainty сохранять ray/cell/t-prefix в bounded queue и завершать эту lane; следующий dispatch FP64 уточняет **первое неизвестное событие**, при Miss продолжает луч. Переполнение queue — явный незавершённый результат, не скрытый Miss. После разрешения hit выполнить analytic gradient и matcap в отдельном простом проходе. Так FP64 не исполняется для каждого production pixel и не увеличивает регистры каждой обычной lane. Времена обоих dispatch и shading суммируются.

Начать FP32 с той же доказательной логики Bernstein, короткого fast budget и явного fallback. Производные/защищённый Newton статьи позднее могут предлагать subdivisions/refinement, но приближённые extrema сами не доказывают отсутствие раннего корня. Нельзя механически заменить double→float в TwoSum/FMA: [HLSL fma](https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/dx-graphics-hlsl-fma) — double; [mad](https://learn.microsoft.com/en-us/windows/win32/direct3dhlsl/mad) допускает fused и unfused реализации; [FP32 rules](https://learn.microsoft.com/en-us/windows/win32/direct3d11/floating-point-rules) включают FTZ. FP32 spec обязан дать error bounds/FTZ handling или эскалацию, а не произвольный epsilon-zero.

**C. Нормали и отображение.** Использовать analytic gradient текущего trilinear polynomial с учётом spacing/object transform, повернуть нормаль в view space, sample matcap. Нулевая/неопределённая нормаль имеет diagnostic flag, а не NaN. S7 continuous normals остаются отдельным улучшением; six external texture samples сейчас не нужны. Цвет/depth сохранять полноценным кадром. Подключение к существующему окну — тонкий consumer готового output texture после headless проверки; старый pilot marcher не переносить.

## Oracle, масштаб и оставшиеся зависимости

Для нового ray contract расширить independent Fraction box enumeration + Sturm: actual raw integer atlas, raw O/D, exact rational slab/полином без DDA/Bernstein-копии. Малый кадр проверять полностью, большие — предусмотренными дизайном независимыми лучами и targeted seams/silhouette/holes, с явным числом проверенных. Записывать реальные ray bits и globally first root brackets; FP64/GPU parity не заменяет этот oracle. +Z primitive interval validator нельзя выдавать за arbitrary-ray oracle; для G1 сравнение с полным исходным CSG расширяется отдельно. Принятый corpus161/1178 сохраняется как regression.

Подключить `bench_render_1440p` и `bench_render_4k`: целиком2560×1440 и3840×2160, одна сцена/camera/config, GPU timings primary fast+fallback+shade, counts fallback/Unresolved/Loads и side-by-side/depth error images. **G2 остаётся4/8ms**, G1 — прежние0.5px/99% и1px/all, visual criterion — заданный S5; дополнительных gate не вводится. h=1 cache и текущая hard-CSG сцена1000 edits дают первый рабочий срез, но их известная потеря мелких деталей не доказывает G1/полный mechanic_1k с фасками.

Существующий readback helper ограничен1440p и64MiB. Для согласованного4K нужны persistent color/depth resources и отдельно компактный diagnostic gather; это явная работа над resource layout, не изменение нагрузочного guard. Полный frame считается одной измеряемой работой даже при штатном пакетировании. Все batches, fallback и shading учитываются; при BENCH_LIMIT результат фиксируется и причина устраняется, без обхода через независимые процессы/обрезку кадра. Пороги wall/GPU/batch/duty не повышаются.

**Sparse/LOD после этого подключаются к тому же PreparedScene interface:** полноценные valid/generation/known-empty/missing states, level lookup, requests/residency. Level выбирается на coarse brick по экранному размеру; при descent — restart от coarse entry, соседний coarse fallback и запрос мелкого согласно §7. Отсутствующий кирпич не равен пустоте. Динамическая validity не заменяется runtime host readback. Open screen G1/LOD не блокирует подготовку и корректный одноуровневый кадр; их отсутствие вместе с незавершёнными1440p/4K означает, что S5 ещё не готов.
