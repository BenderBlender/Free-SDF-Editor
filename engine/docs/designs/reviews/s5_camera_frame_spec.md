# S5: первый verified camera frame реального S4 atlas

2026-11-24. **Спецификация прошла source review; реализация и аппаратная проверка ведутся отдельно.** Предыдущий gate — camera-cell adapter и его CPU/HLSL/Fraction проверки. Основание: `s5_camera_ray_spec.md` §§3–6 и закрытый R1/R2; inventory — `.work/camera-frame-integration-plan.md`. Выбранный root технический вариант: exact raw reupload конкретного `CertifiedRenderScene`, narrow guarded frame transport, два полноценных вида64×36 отдельными ordinary guarded runs. Ни FP32 path, ни LOD, ни production-ready renderer этим срезом не объявляются.

## 1. Scene и ownership

Actual fixture — существующая S4 mechanic-панель `make_oracle_scene(1000)` → native edits → BrickProgram:1456jobs,745472rawnodes, texture104×112×64, grid26×14×4, h=1, integer bbox[-91,91]×[-49,49]×[-14,14]. Полный inventory/placements/S4 checks уже перечислены в `.work/camera-frame-integration-plan.md` и не меняются.

Владелец остаётся `ResidentRenderScene`/`CertifiedRenderScene` (`engine/include/render.h`, `engine/src/render.cpp`). Последовательность одного run: existing BAKE+S4 source checks → `prepared.certify(raw)` → pack metadata из **этого** certificate → exact-byte upload `certified.raw_atlas()` в R16_SNORM → полный raw readback/equality **до render dispatch** → immutable texture → один полный64×36 frame. Между certify и render нет повторного BAKE/float conversion. Snapshot/pack/resources живут совместно до конца run; фиктивная dynamic generation не добавляется.

## 2. Минимальные source changes после review/gate

Engine `render.h/.cpp` получает только `PackedCameraScene pack_camera_scene(const CertifiedRenderScene&)`; BAKE ABI/scene ownership сохраняются. Новые `camera_render_layout.hlsli`, `camera_ray.hlsli`, `render.hlsl` содержат wire, composed traversal и trace/shade. `bench/camera_frame_readback.{h,cpp}` использует существующий `bench_d3d12`/`GuardedComputeQueue`; `render_bench.cpp` — actual fixture и dumps. Offline verifier/visualizer следуют inventory. Existing `atlas_texture_readback` с его cap8words/lane не расширяется. Production API не получает oracle/bench dependencies; persistent backend/окно/cache исключены.

## 3. Packed scene, ресурсы и bounds

Pack содержит actual byte lengths, table offsets/counts, integer bounds, first/grid/atlas extents, ray offset/count и frame constants. Все products/offsets и brick→lattice bounds checked до allocation/narrowing; float `world_lower/upper()` не задаёт DDA bounds. Jobs сохраняют32-byte `AtlasBakeJob`; summaries сериализуются явными int32 min/max и uint32 sign, без struct padding. JSON имена: `lower`,`upper`,`atlas_extent`,`first_brick`,`grid_extent`,`jobs` с `lattice_base/atlas_base/program_offset/program_count`,`lookup` X-fast (UINT_MAX missing), `summaries` с `minimum/maximum/sign`. Raw — `atlas.i16`, little-endian physicalXYZ X-fast.

Bindings: sceneInput:t0 ByteAddress, atlas:t1 Texture3D<float>, matcap:t2 Texture2D<float4>, frameOutput:u0 uint buffer, b0 constants, s0 linearClamp. Rays —8rawu32/32bytes. Все record loads checked по actual allocation lengths; texture dimensions также проверены.

Размер input в HLSL — доверенный контракт host: `b0.input_bytes` равен размеру созданного buffer и передаётся в `CameraRenderIO`. Root SRV не предоставляет второго независимого размера для этой проверки. CPU читает фактическую длину span; негативные проверки несовпадения span и b0 относятся только к CPU. Header и offsets внутри input остаются проверяемыми данными; размеры texture дополнительно берутся через GetDimensions.

Отдельные caps нового transport: **atlas transfer footprint≤2MiB и output allocation≤2MiB**. Один cap не заменяет другой. Fixture raw=1490944bytes, padded footprint=1835008bytes; output64×36×96×4=884736bytes. Input metadata/rays остаются в existing4MiB input cap. Matcap имеет фиксированный размер64×64RGBA8,16384bytes. Caps ограничивают память; они не ослабляют guard времени/нагрузки.

Copy соблюдает checked `GetCopyableFootprints`/row/slice pitches. Field nodes — только Load и прежний проверенный `round(value*32767)` decoder; sentinel−32768 неразличим после SNORM Load, поэтому raw certificate/metadata обязателен до чтения. Filtered field не участвует в roots.

## 4. Замороженный packet96u32/pixel, version1

Каждое слово — little-endian32bits. Pixel base=`rayIndex*96`. Double хранится lowword затем highword; float — raw binary32; int — signed two's-complement bits. CPU и HLSL сериализуют отдельные слова; не reinterpret_cast native struct и не требуют8-byte alignment. Поэтому нечётное смещение double допустимо. Все неиспользованные поля и reservedwords равны0; absent job=UINT_MAX.

| Word offsets inclusive | Поле | Формат/семантика |
|---|---|---|
| 0–1 | magic/version | word0=`0x354D5246` (LE `FRM5`); word1=1 |
| 2–5 | status/stage/reason/detail | word2=0Miss/1Hit/2Coincident/3Unresolved/4Invalid; word3=0None/1DDA/2Lookup/3Cell/4Shade; word4=reason; word5=underlying detail по §5 |
| 6–7 | rayIndex/job | word6=`x+width*y` (x вправо,y вниз); word7=current/winning job либо UINT_MAX |
| 8–11 | counters | word8=достигнутые Active bricks, включая lookup refusal; word9=сумма CameraCellHit.cells; word10=сумма local.visited; word11=max(local.depth) |
| 12–13 | flags/enclosureValid | word12=биты ниже; word13=0/1, одновременно валидны U/time/обе position boxes текущего cell result |
| 14–16 | cellLower | 3i32 текущей cell, при Hit/Coincident победившей;0 без HasCellSegment |
| 17–18 | uLo | binary64 |
| 19–20 | uHi | binary64 |
| 21–22 | tLo | binary64 global parameter |
| 23–24 | tHi | binary64 global parameter |
| 25–28 | localPosition.x | lo.double,hi.double |
| 29–32 | localPosition.y | lo.double,hi.double |
| 33–36 | localPosition.z | lo.double,hi.double |
| 37–40 | latticePosition.x | lo.double,hi.double |
| 41–44 | latticePosition.y | lo.double,hi.double |
| 45–48 | latticePosition.z | lo.double,hi.double |
| 49–55 | Entry | numerator_hi.double49–50, numerator_lo.double51–52, denominator.double53–54, valid55 |
| 56–62 | Exit | numerator_hi.double56–57, numerator_lo.double58–59, denominator.double60–61, valid62 |
| 63 | provenanceKind | 0None/1Entry/2Exit/3InteriorDyadic |
| 64–65 | provenanceU | Exact dyadic binary64,0 без provenance |
| 66 | rgba8 | R в bits0..7, G8..15, B16..23, A24..31 |
| 67 | viewDepth | binary32 linear view-space depth,0 без успешного depth |
| 68–70 | viewNormal | 3binary32,0 без ShadeValid |
| 71–73 | representativePosition | 3binary32 lattice coordinates, диагностическая округлённая копия §7 |
| 74–81 | nodes | 8i32 winning/current raw nodes; corner bit0=x,bit1=y,bit2=z;0 без NodesValid |
| 82–95 | reserved | Все14слов0 |

Поля покрывают0..95 ровно один раз. Полный record384bytes. Flags:

| Bit | Имя | Значение |
|---:|---|---|
| 0 | Written | Полный packet записан shader; выставляется в конце serialization |
| 1 | HasCellSegment | Entry/Exit/cellLower — текущий verified Active child segment |
| 2 | NodesValid | Все8 nodes загружены из проверенного job и входят[-32767,32767] |
| 3 | GlobalTimeValid | tLo/tHi — verified global region; может быть1 при brick-level refusal и enclosureValid0 |
| 4 | NormalRegular | Interval analytic gradient доказанно не равен нулю на всей local-position box |
| 5 | NormalUncertain | Regularity не доказана, exact singularity также не доказана |
| 6 | NormalSingular | Все3 gradient intervals exact[0,0] |
| 7 | ShadeValid | Есть regular finite view normal и matcap color |
| 8 | RepresentativeValid | Представитель и viewDepth вычислены finite по §7 |
| 9–31 | reserved | 0 |

Written отсутствует у заранее seeded packet; отсутствие хотя бы у одного pixel — failed run, не фон. HasCellSegment не доказывает успешный adapter: события сохраняются **при каждом реально обрабатываемом Active child segment**, включая отказ controls/search. При HasCellSegment Entry/Exit всегда являются исходными symbolic событиями state, даже для Crossing/Miss/Unresolved. Они одновременно служат свидетелями provenanceKind1..3; отдельная скрытая пара событий не нужна.

Если отказ случился до child cell (Missing/invalid metadata/domain grazing), HasCellSegment/NodesValid=0 и cell/events/nodes/provenance нулевые. Brick-level global region при возможности строится из verified event enclosures и отмечается только GlobalTimeValid; local/position поля нулевые и enclosureValid0. Если terminal ray Miss получен после обработки cells, разрешено сохранить **последний** HasCellSegment/nodes как debug, но root/provenance/position/time bounds обнуляются, enclosureValid/GlobalTimeValid=0; uLo/uHi также0. Это не «winning cell» и не hit position.

При Hit local U/global/positions соответствуют `CameraCellHit`; при Coincident legacy localU=[0,1] сохраняется, global/positions относятся Entry. При cell Unresolved сохраняются его local region и доступные enclosures; Invalid не получает фиктивной геометрической валидности. Несуществующие значения инициализируются0 с false flags, а не NaN.

## 5. Status/stage/reason

Stage разделяет namespaces: одинаковые числа в DDA/Lookup/Cell не смешиваются. Successful hit/shading имеет stageCell и прежний cell reason. Shade diagnostic сохраняет **геометрический status Hit/Coincident**, stageShade объясняет цвет; detail сохраняет исходный cell reason, чтобы не потерять Crossing/ExactBoundary. Shading никогда не меняет Hit на Miss.

| Stage | reason | status/смысл | detail |
|---|---:|---|---|
| None0 | 0 | Только seeded Invalid/Unwritten; запрещён в complete frame | 0 |
| DDA1 | 1Outside,3Finished | Miss | 0 |
| DDA1 | 2ZeroSlab | UnresolvedGrazing, не zero-length cell | 0 |
| DDA1 | 10Ray,11Grid,12EventArithmetic,13Ownership,14Nonprogress | Invalid; исходные DDA reasons | 0 |
| DDA1 | 20SegmentBudget | Unresolved | 0 |
| DDA1 | 30ChildEntryMismatch,31ChildExitMismatch | Invalid exact parent/child seam | 0 |
| DDA1 | 32CounterOverflow | Unresolved; счётчики не переполняются молча | 0 |
| DDA1 | 33RegionQuotient | Unresolved при невозможности получить требуемую global region | underlying quotient reason |
| Lookup2 | 1Missing | Unresolved до Load | 0 |
| Lookup2 | 2Metadata,3SnapshotBinding,4RawCode | Invalid | 0 |
| Cell3 | Все причины `CameraCellHit.local.reason` | Статус `local.status`; legacy и adapter100–124 не перенумеровываются | `CameraCellHit.detail` |
| Shade4 | 1NormalUncertain | Исходный Hit/Coincident; diagnostic color | исходный cell reason |
| Shade4 | 2NormalSingular | Исходный Hit/Coincident; diagnostic color | исходный cell reason |
| Shade4 | 3Arithmetic | Исходный Hit/Coincident; nonfinite/невозможность normal/color/depth | исходный cell reason |

Refusal precedence сохраняет first unknown. При LookupMissing и отказе optional region quotient stageLookup/Missing сохраняется, GlobalTimeValid=0. DDA33 применяется только когда вычисление region — причина остановки. Counter overflow проверяется до additions: это отдельный Unresolved/DDA32, даже если solver только что получил Hit; сохраняются последние представимые counts без wrap/saturation. На actual fixture переполнение недостижимо.

## 6. Brick pitch7 → child pitch1

Существующие DDA/closed membership правила не меняются. Logical brick=`first_brick+state.index` (без отрицательного division). Lookup/job/full-record/physical bounds/lattice-base проверяются до summary/Load; Missing останавливает prefix. Только certified strict sign512nodes разрешает whole closed brick skip.

MayContainRoot запускает child grid `[job.lattice_base,job.lattice_base+7]`,pitch1 **с теми же raw O,D,near,far**. Exact child Entry==parent Entry проверяется comparator. Каждая cell сохраняет witnesses, грузит8nodes с проверенным local offset0..6 и вызывает adapter: Miss→advance, любой иной статус→немедленный return. После childDone exact lastExit==parentExit проверяется до parentadvance. Closed right Hit возвращается до nextmissing; true segment не обрезается quotient interiors.

Bounds из metadata: fixture42brick/306globalcell/19childcell; synthetic64 запрещён. DomainGrazing→Unresolved; point-onlycells исключены. Stationary ownership и ties — из approved DDA, обязательные seam cases §9. Prefix-resume/FP32 здесь не добавляются.

## 7. Камера, representative, depth и analytic normal

Два именованных camera fixture: произвольный ortho и perspective, каждый64×36 и rawray для каждого pixel. Host сохраняет eye/target/up, ortho span/FOV/aspect, pixel centre convention и результирующие8rawu32/ray. D не обязан нормироваться. Математический root contract начинается от итоговых raw32 lattice O,D/near/far; ошибка предшествующей camera construction не объявляется ошибкой solver.

Camera display metadata содержит finite raw32 eye/right/up/forward и spacing; после exact decoder они используются в double arithmetic. Host проверяет невырожденность view basis. Fixture h=1; расширение преобразования world→lattice для production не доказывается этим кадром.

Для Hit/Coincident с enclosureValid:

- Для каждой оси вычислить `r=lo+(hi-lo)*0.5` от **localPosition interval** в указанном порядке double операций. Это representative внутри box, не обязательно exactroot и не новая геометрическая оценка.
- Lattice representative=`double(cellLower)+r`; world representative=`spacing*latticeRepresentative`. Word71–73 хранит его lattice binary32 copy; её округление не меняет исходные enclosures. CPU восстанавливает рабочий double representative из local interval тем же порядком, а не из округлённой copy.
- Linear viewDepth=`dot(worldRepresentative−eye,forward)`, порядок sum=`(x+y)+z`, затем binary32. Это depth в view-space, **не t при ненормированном D**. Global t interval остаётся геометрическим доказательством.

От победивших integer nodes взять тот же trilinear polynomial и analytic gradient:

```
gx = k1 + k4*y + k5*z + k7*y*z
gy = k2 + k4*x + k6*z + k7*x*z
gz = k3 + k5*x + k6*y + k7*x*y
```

Регулярность вычисляется interval arithmetic на всей localPosition box, включая guarded multiplication. Если хотя бы один компонент исключает0, NormalRegular=1. Если все3 exact[0,0], NormalSingular=1. Иначе NormalUncertain=1. Эти три flags взаимоисключающие; singular/uncertain дают diagnostic color и stageShade, **Hit остаётся Hit**. Проверка маленького |gradient| или epsilon не заменяет этот certificate.

Для Regular: gradient в representative вычислить в double (одинаковая фиксированная ассоциативность с offline verifier); world gradient=gradient/spacing, общий положительный SNORM scale для direction сокращается. View gradient — dot с right/up/forward. Перед float normalization делить double vector на его max(abs component): полученные компоненты ограничены[-1,1], хотя бы одна по модулю1; это предотвращает исчезновение tiny normal при cast. Затем normalize binary32, finite/zero check, записать viewNormal. Отказ арифметики сохраняет Hit и diagnosticShadeArithmetic; NaN в output не разрешён.

## 8. Matcap и проверки отображения

Фиксированная **64²RGBA8 matcap texture** с сохранёнными bytes/SHA256 загружается в `t2`. Это самостоятельный fixture asset; она не генерируется shader из освещения. Sampling: `u=0.5*nx+0.5`, `v=0.5−0.5*ny`, linear clamp, mip0. CPU reference bilinear coordinates=`64*(u,v)−0.5`, четыре clamp texels, channels/255. Выход RGB saturate, quantization=`floor(255*channel+0.5)`, alpha255.

Все output colors определены:

| Состояние | RGBA bytes |
|---|---|
| Miss | (24,29,33,255) |
| Unresolved | (255,0,255,255) |
| Invalid | (255,64,0,255) |
| Hit + NormalUncertain | (255,210,0,255) |
| Hit + NormalSingular | (0,220,255,255) |
| Hit + ShadeArithmetic | (255,0,0,255) |
| Regular Hit/Coincident | Matcap sampled RGBA |

Reference display checks относятся к выбранному representative, не к exact root. Raw64 fields/root/provenance проверяются exact Fraction containment без shading tolerance. Для float display допускаются: representativePosition и viewDepth максимум2binary32 ULP от указанного CPU double вычисления; viewNormal max absolute component error2e−5 от CPU normalized analytic direction; matcap каждыйRGB byte отличается максимум2 от CPU bilinear reference, alpha exact255. Диагностические/background colors проверяются побитово. Эти допуски — техническая проверка float normalization/texture interpolation/quantization; они не являются новым G1/G2 threshold или разрешением приблизительного Hit. В отчёте сохранить actual max errors, а не только pass.

При NormalUncertain/Singular viewNormal=0, ShadeValid=0; RepresentativeValid/viewDepth могут оставаться валидными. Для failed representative/depth их fields=0, RepresentativeValid=0. Geometry enclosures/provenance при этом остаются прежними. Pixel counters и root statistics включают все diagnostic shades.

## 9. Независимая полная проверка и артефакты

Dump одного run: `atlas.i16`, `scene.json` с jobs/lookup/minmax/sign/layout, `rays.u32`, `camera.json`, `frame.u32`, matcap asset, `timing.json`, `run-status.json`, `source-sha256.json`. Hash manifest связывает program/BAKE input, captured/certified/uploaded/readback raw, metadata, rays, matcap, shader bytecode и output. Signed rawphysical XYZ с быстрымX не смешивается с logical cell order.

Полная2304pixel Fraction проверка следует approved `s5_camera_ray_spec.md` §6: независимые closed AABB enumeration/midpoint ownership, positive coverage, true polynomial/Sturm, earliest prefix/root/position containment и symbolic witnesses. Helpers перечислены в inventory; DDA/Bernstein не копируются в oracle. Coincident требует identically zero polynomial и firstEntry; Miss — отсутствие roots всего domain; Unresolved/Invalid включены в denominator, а parity лишь дополнительна.

Обязательны raw-upload equality, packet magic/version/Written/id/reserved0/stage/flags/finite/stale-field checks и ровно2304records. Focused integration: stationary brickface/edge/outermax, ties и overlapping unequal events, Missing до root/после closed right root, bad full-record bounds, zero faces, ранний Unresolved перед поздним простым root, internaldyadic t=1/6. Прежние161/1178 и camera corpora сохраняются.

Полноценные color/depth/status/normal/cell PNG и самостоятельный HTML содержат identity/counts/displayerrors/timings. Нельзя скрыть unresolved pixels. Проверка h=1 decodedcache не объявляется screenG1/fullCSG proof.

## 10. Guard, измерения и граница завершения

Каждый из двух видов — отдельный **полный** guarded run, без secondviewcache и дробления кадра по процессам. Прежние GPU2000ms/wall15000ms/batch50ms/fence250ms/duty25% сохраняются. Conservative group/batch допустим при полном workload; суммировать все trace+shade batches. BAKE, copy/equality, CPU preparation и readback показывать отдельно; guard охватывает hardware целиком. Fraction verifier — отдельный offline процесс после run, вне hardware wall budget.

Gate этого среза: regression+binding/equality+два actual64×36dump+independent all-pixel результаты+HTML. BENCH_LIMIT/неполный packet не pass. Honest Unresolved считается и показывается, кадр не объявляется полностью resolved. Production FP32/fallback, persistent backend/window, G1/LOD/1440p/4K/G2 остаются дальнейшими шагами.
