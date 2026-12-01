# S5 camera cell — ревью стенда и независимой проверки

24.11.2026. Ревьюер: `camera_dda_review`.

**LGTM по итоговым исходникам integration harness. Открытых блокирующих замечаний нет.** Source review разрешает focused build/run; численный gate требует фактического JSON и успешного `check_camera_cell.py --selftest`. Ревьюер не запускал сборку, native CPU tests или GPU и не утверждает их результаты.

Прочитаны trace/fixture/CS/bench/test, CMake hooks, `compute_readback` transport, независимые generator/checker и corpus. Integrated adapter/core hashes совпадают с отдельным принятым source review; guard/math во время этого ревью не менялись.

## Wire и transport

- Input —32 uint32/128bytes. Ray words1…8, lower9…11, upper12…14, pitch15, segment16, nodes17…24,tau25. В итоговом fixture words26…31 нулевые; mul input хранит kind и два double в0…4, words5…31 нулевые. Это совпадает с parser. Найденное при промежуточном чтении расхождение spare slots закрыто до настоящего вердикта; expected flags остаются в отдельном JSON metadata, shader их не использует.
- Output —138uint32/552bytes. Header/prepared/hit fields0…31; prepared events32…45 по7слов (valid+3doubles), event time intervals46…53; A/B54…77; four controls78…93; hit time94…97; local/lattice position98…121; provenance events122…135,u136…137. Overlap/gap в payload отсутствуют; reserved23,28…31 проверяются. Mul использует первые14слов того же fixed stride; остальные обязаны быть0.
- CPU packets value-initialized; GPU сначала обнуляет весь outputStride, затем пишет вычисленные поля. Каждая lane ограничена caseCount, writer с kind trace/mul использует верные offsets и double low/high order. HLSL field accesses соответствуют CPU serializer; C++ struct padding не копируется. Итог101records занимает55752bytes, ниже2MiB readback guard; input/output addressing не приближается к uint overflow.
- Compute constants `{total,packet_words}` получают injected firstLane впереди и совпадают с cbuffer. GPU результат передаётся через float storage исключительно побитным memcpy/bit_cast, без численного преобразования. Host проверяет CPU packets перед hardware dispatch, требует FP64 и сохраняет все actual CPU/GPU слова, inputs, expected metadata и parity в JSON.
- Один guarded run, максимум одна64-lane group за batch; существующий GPU lock, duty/wall/fence limits не расширены. CMake включает shader/trace и пять math headers, `/fp:strict` для bench, CPU test source и hardware CTest `RESOURCE_LOCK sdf_gpu`, TIMEOUT20. Конкретную успешность компиляции проверяет root.

## Независимость gate

C++ `verify()` — структурная проверка и smoke ожиданий статуса/provenance/сертификатов, **не полная проверка numerical bounds**. Она также получает expected cell через production DDA, поэтому alone недостаточна. Полная численная проверка вынесена правильно: `check_camera_cell.py` использует corpus, raw64→Fraction, отдельную polynomial/Sturm арифметику и проверяет каждый CPU и GPU packet самостоятельно перед parity.

Generator получает segment через exact closed-AABB oracle с midpoint ownership. Trilinear polynomial строится суммой восьми tensor corner weights после exact A+(B−A)u substitution; controls переводятся из power coefficients, а не копируются из adapter mixed-evaluation формулы. Это достаточно независимые пути. Read-only `make_camera_cell_cases.py --check` прошёл: **78ray cases,23multiplication cases**, corpus SHA-256 `89985c7796379353f4bca30676afa49e1bb9a5ad823b901c9608b83663f40465`.

По исходникам checker проверяет:

- inputs/record names/counts/schema/magic/payload length, reserved/tail, status expectations и per-record parity;
- rational event=(hi+lo)/denominator, finite positive denominator, exact Entry/Exit; quotient brackets и true endpoint A/B enclosures;
- все four Bernstein controls относительно независимых exact coefficients, certified zero controls и zero-face mask;
- первое попадание через отсутствие предшествующего root, наличие root в local bracket и local width≤2^-tau; Crossing требует реальной strict sign change;
- Coincident/Miss против независимого expected polynomial результата; Unresolved не считается false Miss/Hit, не допускает пропущенного раннего root и запрещён для must_resolve fixtures;
- global time, local/lattice positions относительно true affine ray; ExactBoundary/Coincident provenance, включая u=1/2,t=1/6 и отсутствие fabricated raw32 global event;
- exact products из raw double operands, enclosing bounds, zero/±1 identities и запрет false-zero при ненулевом произведении.

Checker selftest содержит целевые повреждения events/times/coordinates/controls/certificates, false Hit/Miss, позднего root, provenance, input/reserved/tail, signed-zero parity и underflow bounds; также missing case, GPU-not-executed и truncated JSON. Наличие этих mutation checks подтверждено чтением, **их фактический PASS не заявлен этим ревью**.

## Tests и предел покрытия

CPU source содержит corpus/primitive smoke, точную защиту `cell_mid(minsubdouble,0)` от false zero, отдельные InvalidNodes/InvalidTau/InvalidMask проверки. Это содержательные assertions, не имитация implementation. После первого root build выражение с `||` в Catch REQUIRE заключено во внешние скобки; итоговая строка прочитана, математическая проверка не меняется, hash ниже обновлён. Результат повторной сборки к данному review не относится.

GPU corpus ориентирован на valid geometry/primitive inputs. Перечень его результатов не следует объявлять full refusal branch coverage: InvalidRay/Grid/Event/Nonprogress, seeded quotient refusal и search budget не все представлены этим harness. Часть основ уже проверяется отдельными frozen event/quotient/DDA стендами; нынешний gate добавляет true-ray controls/provenance и общий underflow guard. Реальный resident frame/loads/missing остаётся следующим integration step.

Нужно приложить focused build/CPU/GPU JSON, independent checker+selftest report и legacy161/1178 regression после изменения общего mul. Один parity-only PASS не завершает gate.

## Дополнение: phase markers для Debug WALL_TIME

После сообщения root о Debug WALL_TIME перечитаны обновлённые `camera_cell_bench.cpp` и общий `compute_readback.cpp`, а также консультация `.work/camera-cell-debug-astra60.md`. **Source LGTM сохраняется:** изменения добавляют только `steady_clock` elapsed markers в stderr с `fflush`; в общем helper лог включается строго при `SDF_BENCH_TRACE=1` через `GetEnvironmentVariableW`. Матрица fixture, параметры dispatch, sizes/offsets, CPU/GPU verification, JSON payload, barriers/copies, `gpu.submit(budget)` и duty sleep не изменены.

Условие вывода не управляет полезной работой и не выносит device/PSO/CPU generation за guarded callback. GPU timestamps и общий watchdog не заменяются диагностическими часами; издержки печати также остаются внутри прежнего wall budget. Markers вокруг device, resources/root/pipeline, submit/readback и bench CPU/GPU/dump фаз позволяют уточнить место остановки. Их наличие не доказывает причину предыдущего WALL_TIME и не объявляет новый Debug run успешным. Фактические диагностика/приёмка остаются отдельными runtime evidence root.

## SHA-256 итоговых исходников

| Файл | SHA-256 |
| --- | --- |
| `engine/bench/camera_cell_trace.hlsli` | `a53b29b17c164b337f26f4b2e8f5d62a42846d37e7c99515133e47ec28299219` |
| `engine/bench/camera_cell_fixture.h` | `85a9f1e4228a012dc88dac239d4e423040adf95d685fcb84bcfec0bf502725d6` |
| `engine/bench/camera_cell_cs.hlsl` | `a66a03e0e2ef1c08ed2a443a2e9d9e71436da813a5ba45a220dc9d59b1a322b6` |
| `engine/bench/camera_cell_bench.cpp` | `d4ac337b1979824829b2c39b53d604c3f66f42e5661d81327d1f5ca914b4740b` |
| `engine/bench/compute_readback.cpp` | `f1c42df87271955910059f570193a02ca7f74ac1cfde16a4f9d10430d0b54901` |
| `engine/tests/test_camera_cell.cpp` | `23af0d85d456b73e10a759b4dc495504c20dee07f1dffdb31efb76b7000769ea` |
| `engine/bench/offline/check_camera_cell.py` | `1e789a9b585057f497b502b0a19df2c4ac7fc1aef9b58f4f7ef7d64f0afca0e0` |
| `engine/bench/offline/make_camera_cell_cases.py` | `10220bfeaa8c36e2d8fea3e12226551d12f81f9c1589b52b3fe7bc81d4878ad1` |
| `engine/shaders/camera_cell.hlsli` | `0b960359f02cbdb52911b838c8b143c5e03a0aa95c54eaad819b426c5c15cfa9` |
| `engine/shaders/cell_intersection.hlsli` | `57e96f54edb8ee9039931803a8e9face3c4ff063813d8d8cdc76ee4454bdd546` |
