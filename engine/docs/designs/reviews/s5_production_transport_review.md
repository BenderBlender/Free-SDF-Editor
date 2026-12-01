# S5: минимальный production transport после эталонных кадров

26.11.2026. Независимое review Астры 6.0. Основания: `ENGINE_DESIGN.md` Goals G1/G2 и S5; `s5_camera_frame_spec.md` §§1,3,9,10; `s5_renderer_next_plan.md` разделы Production FP32 и Oracle/масштаб; действующий `bench_guard.cpp`. GPU, код и лимиты не изменялись.

## Дополнение: конкретный compact viewport-v1 gate

Прочитана новая `s5_compact_viewport_spec.md` основной сессии. **PASS для первого64×36 transport среза.** Она сознательно уже полного production target ниже: отдельный embedded shader, четыре uint32/pixel в bounded buffer, прежние caps/guard, прежние trace/shade. Persistent textures и tiling сейчас не требуются. Вариант четырёх слов удобен для первого gate и заменяет предложенные ниже12B/pixel как конкретный ближайший ABI;12B остаётся лишь возможной дальнейшей texture representation.

| Слово viewport-v1 | Проверяемое соответствие FRM5 |
|---|---|
|0 rgba|frame_off_rgba, побитово|
|1 depth bits|frame_off_view_depth, побитово, включая диагностический ноль|
|2 status/flags|`(status<<16)|flags`, из тех же FRM5 fields|
|3 ray+1|ожидаемый global index+1; нулевой seed не является записью|

При2304pixels размер36864B верен, сокращение384→16B/pixel составляет24раза. Полная проверка markers обнаруживает skipped pixels и перемещение целых records; сравнение остальных слов ловит порчу payload. Проверять marker после общего fence/copy completion. Само понятие «store последним» не является release/acquire протоколом для будущего конкурентного consumer; для нынешнего fenced readback отдельный такой протокол не нужен.

Обязательное небольшое уточнение ABI: текущие flags занимают менее16bits, но это должно быть invariant; все flags выше0xffff и неизвестные reserved bits запрещены, status должен вмещаться в16bits и принадлежать разрешённому набору. Иначе будущее расширение flags может молча изменить packed status. Для positive ray_count и сторон<=65535 marker ray+1 не переполняется; при нынешних caps запас намного больше.

Host и shader должны использовать один **фактически выбранный** stride4/96 во всех проверках output_words, addressing и final completeness. Нельзя оставить скрытую camera_frame_words96 проверку только в одном helper. Negative mismatched mode/blob/stride обязан завершиться failed/unwritten, не корректным dump другой схемы. В manifest записать mode/schema/stride, фактический embedded DXIL/hash и source identity shared trace/shade. Имена viewport.u32/frame.u32 не заменяют проверку схемы.

Сравнение выполняется с independently verified FRM5 **того же camera/rays/scene/atlas/matcap**; shader hash и output bytes закономерно различаются и фиксируются отдельно. Exact projection comparison подтверждает compact color/depth/status transport. Поскольку compact shader не выдаёт exact root enclosures, это не новое independent Fraction доказательство именно его скрытого root; обоснование использует общую unchanged trace реализацию и прежний FRM5 proof. Для следующего большого кадра bounded exact witness gather остаётся нужной отдельной работой.

После этого gate1440p ещё невозможен в текущем allocation API:2MiB/16=131072pixels, а4MiB input с32B/ray и metadata допускает ещё немного меньше. Это ожидаемая честная граница первого среза, а не его дефект. Рекомендую сейчас реализовать именно специфицированный64×36 gate; затем отдельно добавить full-size target и bounded tiled rays по плану ниже.

## Решение

**Следующий самостоятельный проверяемый шаг — отдельный compact GPU target с сохранением текущего exact trace/shade и bounded witness gather; сначала полная parity с packet renderer на64×36.** Для rays оставить текущую CPU camera construction и передавать их bounded tiles по глобальным pixel indices. Все tiles составляют один кадр в одном guarded run. GPU ray generation и FP32 traversal не нужны, чтобы корректно убрать transport blocker; это отдельные численные/производительные шаги.

Нынешний packet96 backend остаётся reference/diagnostic path с прежними caps и ABI. Не повышать `camera_render_output_cap` и не выдавать tiled diagnostic readback за production frame renderer. Согласованный S5 уже предусматривает persistent production outputs и отдельно diagnostic gather; дополнительное решение владельца для этого продолжения не требуется. Нужны обычные source/design review и проверки новой границы.

## 1. Где текущие условия несовместимы

| Кадр | Pixels | Packet384B/pixel | Raw rays32B/pixel |
|---|---:|---:|---:|
|64×36|2304|884736B|73728B|
|96×54|5184|1990656B|165888B|
|2560×1440|3686400|1415577600B|117964800B|
|3840×2160|8294400|3185049600B|265420800B|

Input таблицы и display metadata добавляются к последнему столбцу. Текущий output cap2MiB допускает лишь floor(2097152/384)=5461 pixels. Full1440p нарушает и output2MiB, и input4MiB, а также текущий shader frame-valid contract `ray_count=width*height<=5461`. Это **структурное противоречие**, независимо от скорости RTX4090. Сохранить одновременно full1440p, packet96 на каждый pixel, единый нынешний allocation contract и caps невозможно.

96×54 помещается и полезен как больший allpixels/Fraction regression или последняя проверка около packet cap. Он не снимает contradiction и не является измерением G2. Делать его обязательным препятствием перед compact transport не нужно, если64×36 parity уже надёжна.

Временные ограничения образуют отдельный gate: весь hardware run обязан уложиться в GPU<2000ms, wall<15000ms, batch<=50ms, fence timeout250ms и прежний duty25%. Для G2 дополнительно требуется primary+fallback+shade<=4ms при1440p и<=8ms при4K. Ни один хороший малый кадр и ни одна экстраполяция не заменяют actual full-frame результат. Если full workload получает BENCH_LIMIT, G2 остаётся не пройденным; новый transport устраняет память/ABI blocker, но сам по себе не доказывает достаточную скорость.

## 2. Минимальный новый output

Разделить production representation и proof diagnostics:

- Persistent GPU color RGBA8, linear view-depth R32_FLOAT и status/flags R32_UINT на каждый global pixel. Простой первый вариант —12B/pixel:44236800B для1440p,99532800B для4K. Это расчёт размера, **не автоматически утверждённое выделение или изменение существующего cap**. Новый transport spec обязан проверить width/height, произведения, resource limits и суммарный budget до allocation.
- Status содержит terminal geometry/shade state и Written/generation semantics; отсутствие записи нельзя спутать с Miss. После кадра bounded GPU reduction собирает complete count, status totals и ошибки адресации/незавершённости. Одно знание числа dispatched threads не доказывает полноту.
- Только заранее выбранные witness ray indices получают прежний packet96 в отдельный bounded buffer<=2MiB. Сохранить exact ray bits, events/enclosures/nodes, scene revision и hashes. Отбор фиксировать до результатов: deterministic spatial/seeded выборка плюс обязательные seam/silhouette/unknown cases, без выбрасывания неудобных pixels.

Для маленьких parity кадров witness set может включать все2304pixels. Для1440p bounded выборка не является allpixels Fraction proof: в отчёте явно указать проверенное число и покрытие. Полнота status/color/depth относится ко всему кадру; независимое root доказательство — к перечисленным witnesses и regression suite. Это соответствует разделению малого полного oracle и больших проверок в renderer-next plan.

Старый2MiB cap относится к diagnostic transport и сохраняется. Для нового full target нужен отдельный reviewed allocation contract; тайминговый guard не меняется. Нельзя просто увеличить общий constant, который одновременно участвует в size-check proof и packet addressing. Новые global/tile размеры имеют свои checked products и не наследуют скрыто ограничение5461.

## 3. Rays и tiling без смены поля/лучей

На первом срезе CPU строит raw32 rays прежней формулой по **global x,y,width,height** и immutable camera snapshot. Разбиение на tiles не должно менять порядок FP-операций или использовать накопительное x+=dx; один global pixel обязан получать те же8raw words независимо от partition.

GPU input buffer содержит immutable scene metadata и текущий bounded tile rays; размер каждой actual allocation и весь одновременно живой scratch явно проверяются. Не требуется полный112.5MiB ray buffer для1440p. Можно генерировать tiles последовательно и потоково считать canonical hash rays.u32; не обязательно держать весь CPU массив. Источник ray geometry остаётся raw32 words, никаких quantized directions/origins.

Новый dispatch contract явно задаёт global frame dimensions и tile/global base/index mapping. Не маскировать каждый tile под самостоятельный кадр со сбросом counts/Written. Запись идёт в глобальный persistent compact target; witness addressing использует global id.

**Допустимый tiling:** один device/queue/scene revision/frame id, один `BenchGpuBudget`, непрерывный watchdog, один полный набор global pixels. Все dispatch, upload/copy, fallback/resume, shading и validation входят в этот run; соблюдаются rest/duty между batches. Неполный последний tile и любой skipped pixel ловятся completeness проверкой.

**Недопустимая подмена:** новые процессы/budgets для каждого tile, финализация частичных кадров, измерение одного tile×число tiles как G2, вычитание fallback, изменение camera/field между tiles, отбор только лёгких tiles. Потоковая выгрузка packet96 для всех pixels и CPU сборка картинки могла бы уменьшить peak allocation, но оставляет1.416GB diagnostic traffic на1440p и не является минимальным production решением.

## 4. Почему другие варианты отдельно

| Вариант | Роль сейчас |
|---|---|
|96×54 packet frame|Необязательный intermediate allpixels regression; не снимает production limit|
|Compact target + bounded witnesses|Минимально необходимое изменение representation/transport|
|Dispatch tiling в одном run|Штатное средство bounded input/batch; итоговый workload и guard едины|
|GPU ray generation|Позднее убирает112.5MiB cumulative CPU-ray upload1440p, но требует нового camera arithmetic/raw-bit parity и не решает output384B само по себе|
|FP32 traversal + exact fallback|Нужно исследовать для реального G2 compute cost; не prerequisite проверки compact transport и не повод менять field/first-root semantics|

FP32 может пройти fast path только с доказательными bounds; uncertainty возобновляется на original data с exact first-unknown prefix. Наличие компактного output не разрешает превращать unresolved в фон. Scene h=1, certification, raw atlas и matcap в первом transport comparison остаются теми же. G1/LOD/full-CSG остаются отдельными незавершёнными целями.

## 5. Следующий конкретный gate без владельца

1. Зафиксировать новый versioned production layout, resource budget, tile→global mapping, Written/generation и witness selection. Оставить reference packet shader/host без изменения численного алгоритма.
2. Встроить отдельный compact-output entry с теми же `camera_render_trace`/`camera_shade`, immutable scene и первым CPU ray tile. Не объединять с FP32/новой камерой.
3. На обоих64×36 видах включить все pixels в bounded witness set. Сравнить все geometry words с reference (с учётом уже явно принятых counter изменений фильтра), color/depth/status с соответствующими packet fields; выполнить прежний полный Fraction oracle.
4. В отдельных полных regression runs проверить один tile и несколько partitions одного кадра: одинаковые raw rays и final target. Добавить negative skipped/duplicated/out-of-range tile, неполный последний tile, stale generation, отсутствующий witness/overflow, malformed global sizes. Никаких дополнительных hardware запусков только ради бессодержательных smoke tests.
5. Сохранить GPU compute/copy sums, max batch, wall/PSO/resource setup, output/scratch bytes, submits и полный визуальный срез. Для timing не скрывать witness overhead; instrumentation либо одинаковая в A/B, либо явно отдельная диагностическая работа.

После этого transport действительно умеет full-size targets и bounded rays, а compute bottleneck измеряется отдельно. Только затем выбирать следующий performance срез по actual counts/timings и поднимать разрешение внутри общего guard. Если полный1440p ещё не укладывается, точный `next` — FP32 traversal/селективный exact fallback или выявленная более узкая дорогая операция; не просьба разрешить ослабление guard и не фиктивное принятие G2.
