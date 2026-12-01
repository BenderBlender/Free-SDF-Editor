# S5 composed camera ray — независимое source review

24.11.2026. Ревьюер: `camera_dda_review`.

**LGTM по рассмотренному geometry candidate и layout; блокирующих дефектов не найдено.** Минимальное расширение `GuardedComputeQueue::begin_timing/end_timing` также допустимо по исходникам. Это source gate: native compiler, CPU/Fraction integration, shader/transport и actual frame ещё требуют собственных проверок. Ревьюер не менял production-код, не интегрировал кандидат и не запускал сборки/GPU.

Прочитаны `.work/camera_ray_candidate.hlsli`, `engine/shaders/camera_render_layout.hlsli`, `bench_d3d12.{h,cpp}`, accepted frame/wire документы и используемые DDA/cell contracts. Geometry scope — read/check scene, original-ray brick/cell composition, resident nodes/sign skips, statuses/witnesses. Frame output serialization, camera/shading, actual upload/binding и host allocation validation не находятся в данном header и не считаются проверенными этим verdict.

## Geometry и memory contract

| Проверка | Вывод |
| --- | --- |
| Actual lengths | C++ получает фактические readonly spans; size_t→uint narrowing проверяется. HLSL input length приходит из доверенного host b0.input_bytes, равного размеру input vector и выделенного root-SRV buffer; texture extent получается через GetDimensions. Недоверенные sceneBytes/table offsets проверяются относительно этих границ. `word` проверяет alignment, limit≤actual length и4bytes≤limit−address до Load/memcpy. Ни сложение адресов, ни короткий record не используются раньше range proof. |
| Table boundaries | Job32,lookup4,summary12 tables целиком ограничены sceneBytes, не appended rays. Stride products разрешаются только после division bounds; disjoint ends вычисляются уже в проверенном диапазоне. Header magic/version/length/reserved, count/extent agreement проверяются. |
| Frame ranges | Width×height проверяется до multiplication, ray count ограничен output cap, outputWords соответствует count×96. Ray/display offsets лежат после scene prefix, их полные диапазоны проверены и не пересекаются. Metadata validation не расширяет свои bounds до общего input length. |
| Signed/extreme coordinates | First/count и произведение7 вычисляются в double, где эти int32/uint32 операции точны и остаются существенно меньше2^53. Сравнение с сохранёнными int32 bounds исключает signed overflow. Cell→job local offset использует unsigned difference и допускает только0…6; corner offsets поэтому0…7. Negative coordinates не делятся с truncation к нулю. |
| Texture/physical bounds | Проверяются8-node alignment/dimensions, накопленный texel count, exact raw count, IO extent и HLSL `GetDimensions`. Logical/physical flattening ограничено уже проверенным product, поэтому uint multiplication/addition не переполняются. Job slot проверяется до summary/Load; nodes загружаются только из текущего проверенного job. |
| Job/summary identity | Lookup index должен быть resident или явным Missing; full32byte job должен помещаться в metadata. Каждая lattice_base совпадает с текущей coarse cell. Summary min/max допустимы и sign обязан соответствовать им; zero boundary запрещает strict skip. Семантическая принадлежность этих summaries raw snapshot основана на immutable PackedCameraScene/certificate, не на одном совпадении dimensions. |
| Empty scene | JobCount0 требует нулевых logical first/grid/bounds/lookup. Допускается пустой logical scene с корректным physical atlas/raw, либо полностью нулевой texture domain без reads. Raw ray и tau валидируются до empty Miss; zero direction/NaN/invalid clip не скрываются фоном. |

Уточнённые с root внутренние preconditions обязательны при интеграции: HLSL `io.input_bytes` копируется из **доверенного host b0.input_bytes**, который transport строит из фактической длины собственного input vector и использует для allocation. Это не недоверенное поле scene header. Для root SRV ByteAddressBuffer второй независимый shader length source не требуется; CPU получает независимую фактическую длину через span. HLSL texture extent получается через GetDimensions, raw count соответствует проверенному произведению extent. `CameraRenderScene` — немодифицированный результат reader для того же неизменяемого IO. Summary/raw proof обеспечивается единственным PackedCameraScene и exact upload/readback equality. Shader проверяет layout/ranges, но не сканирует512nodes для повторной сертификации каждого skip. Эта конкретизация не меняет wire из10constants или математический контракт.

Geometry texel cap ограничивает **raw bytes**, а transport обязан отдельно проверять **padded footprint≤2MiB**. Они не эквивалентны: raw8×128×1024×2=2MiB, но при256-byte row pitch footprint=32MiB и обязан быть отвергнут transport. Это разделение уже предусмотрено reviewed frame spec; header не выделяет transfer buffers и не заменяет host footprint gate. Аналогично actual output allocation проверяется transport/serializer, а geometry header только проверяет согласованный размер words.

## Composed traversal и результаты

- Brick pitch7 и child pitch1 используют одни исходные raw O,D,near,far. Child bounds берутся из точных parent faces; Entry сравнивается с parent Entry, last child Exit — с parent Exit через exact comparator. Rounded parameters и epsilon не вводятся.
- StrictPositive/StrictNegative пропускают весь закрытый brick по certificate. MayContainRoot читает8nodes текущей cell и вызывает прежний public adapter. Любой Hit/Coincident/Invalid/Unresolved возвращается немедленно; только Miss разрешает advance. Right-endpoint Hit поэтому возвращается до lookup следующего Missing.
- Missing останавливает текущий prefix до Load и сохраняет optional verified brick region. Отказ optional quotient не подменяет первичную причину Missing/Invalid. Child/brick DDA отказ не превращается в геометрический Miss. Для DDA budget unknown region начинается на уже достигнутом exit и заканчивается domain_exit, а не включает ранее разрешённую cell.
- Full initialization проверена: empty/clear задают cell result, witnesses, nodes, flags/job; counters намеренно сохраняются между cells/bricks. Verified Active child witnesses устанавливаются до loads/adapter; node flag выставляется только после всех8 успешных loads. Failed nodes очищают частичный массив. Final Miss очищает root metadata/positions/time, не оставляя stale Hit.
- Child cellLower сохраняется даже при adapter prepare refusal, поскольку сам Active DDA segment уже известен. HasCellSegment и enclosure_valid не смешиваются; optional brick time может быть valid при отсутствии cell enclosure. Counters складываются checked; overflow имеет явный Unresolved/DDA32, без wrap/saturation.
- Дополнительного synthetic64/work cap нет. Termination/strict progress и directional/stationary ownership наследуются от reviewed DDA. Local19/coarse42/global306 для fixture сохраняются; root-search budget остаётся внутри прежнего adapter.

Полезные focused fixtures перед frame: Missing сразу после первого brick и boundary root t=7 у последней cell первого brick; strict-positive первый brick и тот же Missing без ложного Hit; stationary y=7 между bricks и outer-max y=14; короткий job record у sceneBytes при наличии appended rays; invalid ray в empty logical scene. Это проверки реализации уже принятого контракта, не новые threshold или архитектура.

## Guarded copy-only timestamps

`begin_timing()` пишет timestamp0; `end_timing()` пишет timestamp1 и ResolveQueryData той же пары. `dispatch(groups)` вызывает begin→тот же Dispatch(groups,1,1)→end. `submit(budget)` сохраняет Close/Execute/Signal/fence guard, timestamp readback, `budget.after_batch`, accumulated ticks и возвращаемый rest_ms. Dummy dispatch для измерения копии не нужен.

Новый transport обязан поставить **ровно одну согласованную begin/end пару вокруг всей измеряемой copy-only command list**, вызвать прежний submit(budget), а затем соблюсти его duty rest. Reset допустим после завершившегося submit/fence. Public timing methods сами не предотвращают пропущенные/вложенные pairs; это внутренний caller contract, который нужно проверить по окончательному transport source. Извлечение методов не расширяет budget и не разрешает unmeasured upload/final copy.

## SHA-256 проверенного состояния

| Файл | SHA-256 |
| --- | --- |
| `.work/camera_ray_candidate.hlsli` | `4959282abe73adc54ac5361c4bfe01b519a1d2e04a599906768e64db1f33e22b` |
| `engine/shaders/camera_render_layout.hlsli` | `4da36035d694535285dca808c4022af879c161f7494d7becef3fd011f16eeac7` |
| `engine/bench/bench_d3d12.h` | `f56614e1fb0cd4078b050e9fa5c5c193696c35eb1357d7695ae402aeb2e8a494` |
| `engine/bench/bench_d3d12.cpp` | `bc36e0ee51dfe26c36eb90505d7d3d92863f23b592dc0af42674840dcc69a117` |
