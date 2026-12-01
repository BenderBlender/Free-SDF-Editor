# S5: плиточный native transport — design review

2026-11-26. Независимое ревью Астры 6.0 по R-014. Только проектирование и чтение исходников; сборка и GPU не запускались. **Условный LGTM для transport и проверки 64×36/96×54. Текущий workload 2560×1440 не обоснован как завершающийся hardware gate.** Реализация менялась во время чтения; этот документ не является code sign-off.

## Память и адресация

Допустим один полный viewport target до 64 MiB, один PSO и один atlas на полный run; повторно используемые input ≤4 MiB, tile output и каждый readback ≤2 MiB. Это отдельные caps. Старые FRM5/нетайловые пределы не следует поднимать вместе с resident viewport cap. 2560×1440×16 = **56.25 MiB**, помещается; 3840×2160×16 = **126.5625 MiB**, не помещается. План 4K на CPU допустим как демонстрация отказа по target cap, не как разрешение allocation.

Размер плитки ограничивается одновременно `floor((4 MiB − metadata − 52)/32)` и `floor(2 MiB/16)`. Если tile передаётся как кадр `count×1` через существующую проверку размеров, нужен ещё `count ≤65535` — это уже отражено в прочитанном planner. Нельзя использовать только transfer cap и получить недопустимую ширину. Все host-произведения считать в 64 битах; сохранить safe-side bound 65535 и не возвращать динамическое uint-деление, ранее вызвавшее проблему PSO.

Для каждого tile задаются global origin и local count; по умолчанию origin=0. Host доказывает `origin≤N`, `count≤N−origin`, положительный count и точное покрытие `[0,N)` без разрывов/пересечений. Shader обращается к local rays/output только при `local<count`, проверяет допустимый origin и пишет **global marker `origin+local+1` последним store**. Origin не изменяет сами O/D лучи. Вариант с tile-local UAV и последующим `CopyBufferRegion` в resident target по global origin допустим наравне с прямой записью в resident UAV; CPU не переписывает marker.

Частичная последняя плитка не читает оставшийся input предыдущей плитки и не копирует stale output suffix. Tile output предварительно обнуляется для фактически копируемого диапазона; fence предшествует reuse/map. Полное покрытие tile ranges и проверка всех Written/markers обязательны. Upload, tile→resident и resident→readback copies проходят timestamps, общий budget и duty sleep. Каждый readback ограничен 2 MiB, даже когда resident больше. Канонический полный input dump на диске может быть больше 4 MiB, но manifest должен отличать его от реально загружаемых tile inputs и связывать диапазоны/хэши; это не скрытая GPU allocation.

## Guard: размер target не разрешает дополнительную работу

`bench_guard.cpp:17–20,44–50,67–84` задаёт GPU **2000 ms суммарно**, wall **15000 ms**, batch **50 ms**, duty **25%**; fence **250 ms** задан в `bench_guard.h:15`. `after_batch` останавливает уже при сумме `>=2000`; переменные среды разрешают только меньшие пределы. Watchdog начинается до callback и охватывает PSO/setup, копии, ожидания и sleep внутри полного run. `s5_camera_frame_spec.md:168` прямо сохраняет эти пределы и запрещает дробление полного кадра по процессам. Один budget/watchdog на весь кадр, без reset по плиткам и без вынесения PSO за guard.

В guard нет отдельного фиксированного лимита количества rays, но time caps фактически ограничивают полный workload. Из существующего `engine/bench/results/s5-camera-frame/size-96x54/{ortho-viewport,perspective-viewport}/timing.json`: dispatch **197.949440 / 142.327808 ms**, PSO около **4.6 s**. Линейная оценка для той же сцены в 1440p — **140.76 / 101.21 s GPU**, против 2 s; это оценка, не замер. Tiling сокращает staging, но сам по себе не сокращает tracing workload. Поэтому завершённый actual-scene 1440p gate сейчас недостижим по имеющимся данным. Guarded запуск способен корректно остановиться, но такая остановка не является успешной валидацией кадра. Для полноценного запуска сначала нужны новые замеры производительности с достаточным запасом по GPU и wall; повышать cap, сбрасывать budget или собирать кадр несколькими процессами нельзя.

## Достижимая аппаратная проверка

1. После source/CPU review запустить полные 64×36 и затем 96×54 для каждого вида, последовательно, с прежним guard и одним PSO внутри каждого run. Принудительный tile size **511** даёт соответственно **5 tiles, последний 260**, и **11 tiles, последний 74**. Проверяются неполные tile и thread-group tails, ненулевые origins и многократный reuse. Это достаточно мало относительно прежних успешных полных кадров; фактическое прохождение guard всё равно требуется.
2. Сравнить все четыре слова каждого пикселя побитово с ранее independently verified untiled viewport того же вида/размера; raw atlas, rays, camera/display должны совпасть. Проверить manifest/closed files и итоговый complete только после всего run и offline проверки. Добавить отрицательные CPU/verifier cases: неверный origin, пропуск/дубликат/перестановка плиток, повреждённый global marker, stale suffix, выход диапазона за N, переполнение и превышение transfer/resident caps. Shader/host bounds проверять на самом неполном dispatch, не только на последнем tile.
3. Для 1440p сейчас выполнить CPU-only layout/coverage/address/manifest checks под 64 MiB resident cap. Аппаратное завершение отложить до подтверждённой достижимости в прежнем общем guard. Это transport milestone, не G2 и не доказательство интерактивной скорости 1440p.

## Прочитанный snapshot

Хэши зафиксированы до повторного чтения, обнаружившего параллельное появление tiled implementation; выводы о новом коде ограничены проектными требованиями выше.

| Файл | SHA-256 |
|---|---|
| `engine/bench/bench_guard.cpp` | `4548693b1eeb315fdda8197352af6d5563fe9042fbc5d133e69f603152d743d3` |
| `engine/bench/bench_guard.h` | `45960d04adc2809190c4bdd48c2966b429ef7e394045904709bf30f272224ff7` |
| `engine/docs/designs/reviews/s5_compact_viewport_spec.md` | `0cbeeda53972f2031a2e87c9f4bd3cb26e1e2eca9f2f00f115edd9c91f469fa3` |
| `engine/docs/designs/reviews/s5_camera_frame_spec.md` | `61ec39243edcc0a8e2f26c3e6e71520f3a34793d44666d2c8d5ac85bcf1b96fe` |
| `engine/bench/offline/plan_viewport_tiles.py` | `89dfd1c8ac845e8c5dfc96a2c1dc4f480f1657cdefa5dd7901eef0d12170df80` |

Риски, блокирующие приёмку реализации: reset guard на tile; full resident без отдельного cap; непроверенные global ranges; CPU-подмена marker; неучтённые copies; заявление об успешном 1440p по одному CPU partition plan. Концептуальных блокеров bounded transport при соблюдении указанных условий нет.

## Дополнение R-014: остановка 512×288 и bounded probes

Факт из `engine/bench/results/s5-camera-frame/adaptive/512x288-ortho.log` и `512x288-ortho-launch.json`: native exit **3**, wall **15.062 s**, `BENCH_LIMIT WALL_TIME limit_ms=15000`. PSO готов на **4655.329 ms** внутреннего frame clock, raw equality завершена на **4711.354 ms**; frame вызван на **368.174 ms** внешнего clock. Следовательно, перед дальнейшей обработкой оставалось около **9.92 s** общего wall budget. Это не повтор прежнего PSO failure. Последний журнал не содержит tile/batch progress, поэтому не доказывает ни исчерпание GPU budget, ни зависание конкретного dispatch, ни доминирование copies. `WALL_TIME` означает именно общий watchdog; absence другого сообщения не доказывает, где находился поток при остановке.

В прочитанном `camera_frame_readback.cpp:297–303,341–369` каждая отправка проходит общий `queue.submit(budget)` и обязательный sleep. Viewport начинает с 8 групп, удваивает до 64 после полной порции быстрее 4 ms и уменьшает вдвое после порции дольше 8 ms. Это обратная связь по предыдущей порции, а не доказательство верхней стоимости следующей: при переходе в сложную область лучей стоимость может вырасти скачком. Batch guard 50 ms остаётся необходим. Tile4096 содержит до восьми полных порций по 512 rays после разгона; input/copy/resource transitions также остаются внутри guard. Сам по себе рост tile не гарантирует пропорционального ускорения шейдера.

Во время ревью появились уже завершённые **256×144**, tile4096, тем же exe SHA-256 `b44c6f9b476bffe3773d3a562dbc580cc0894839f63a5d0a89286faa46070e1e`:

| Вид | GPU dispatch, ms | Порций / max groups | Max batch, ms | Submit wall, ms | Полный launch wall, s |
|---|---:|---:|---:|---:|---:|
| ortho | 209.732608 | 75 / 64 | 5.066752 | 1252.3134 | 6.375 |
| perspective | 173.500416 | 75 / 64 | 4.268032 | 1012.0395 | 6.093 |

Источник: `adaptive/256x144-{ortho,perspective}/{timing.json}` и соседние `*-launch.json`; оба launch exit0. Это подтверждает завершение native run; independent verification требует отдельного verifier result. Линейная оценка 512 ortho по этому новому baseline — около **839 ms GPU**, то есть одной старой оценки GPU нагрузки недостаточно для объяснения wall stop. При изменении resolution меняется и набор лучей; линейность не доказана. Новая оценка 1440p — **20.97/17.35 s GPU**, всё ещё выше 2 s. Старые 101–141 s выше относятся к прежнему batching и не являются актуальным прогнозом adaptive path.

Доступные диагностические шаги с прежними пределами:

1. Использовать завершённые 256×144 как baseline, выполнить их offline verification. Не повторять успешный hardware run только ради ещё одного числа.
2. До следующего увеличения размера добавить редкий flushed progress на начало/конец tile и на медленную порцию: global origin, local first, groups, cumulative dispatch/copy GPU, cumulative submit wall, elapsed полного run. Перед dispatch сохранять его диапазон; после submit отдельно видеть реальное ожидание и запрошенный/фактический sleep. Это host instrumentation, не изменение геометрии/шейдера. Последний завершённый checkpoint локализует остановку; telemetry не должна иметь отдельного watchdog/budget.
3. Если требуется следующий аппаратный probe — один полный **384×216 ortho, tile4096** после instrumentation/source review, в неизменном guard. Это 2.25× rays относительно успешного 256; линейная прикидка около472 ms GPU, поэтому probe обоснован, но успех не гарантирован. При остановке не увеличивать срок и не повторять тот же слепой запуск. 512 повторять лишь когда progress/новая проверка объяснили расход wall и дали запас.
4. Для локализации именно shader workload можно отдельно исследовать до **5461** исходных лучей проблемного размера через существующий checked FRM5 transport (2 MiB / 384), сохранив их исходные O/D и параметры камеры. FRM5 уже сериализует bricks/cells/visited/depth и refusal reasons (`camera_render_layout.hlsli:85–88`); эти числа отличают дорогой trace от транспорта. Выбор диапазона должен опираться на progress, а не на случайный crop. Сейчас CLI не предоставляет произвольный subset: для такого probe нужен небольшой явно диагностический harness и review; ресайз до256 не воспроизводит те же лучи. Такой subset — диагностический запуск, никогда не часть приёмки полного512 кадра, собранного по процессам. Менять proof/refusal limits, tau или арифметику для ускорения нельзя.

Вердикт: guard сработал штатно; причина дополнительного wall расхода пока **не установлена**. Native adaptive integration допускает дальнейшие bounded probes, но логирования достаточно только для успешного полного кадра, не для локализации этой остановки. Для следующего масштабирования нужны progress и отдельная проверка exact output. Изменений кода/GPU запусков в этом ревью нет.

Snapshot дополнительного чтения: `camera_frame_readback.cpp` SHA-256 `ceefd51a314b408ffa341c6845a6caa323c47941eecc622c2889ef256f7e9b97`; `bench_d3d12.cpp` `ab4c98869f1acadb051c0aa9bc6a0edbc87d18d5a1bf490e4e403cd6acdaf1f5`; `render.hlsl` `5745acd9bf4e04d8c76dd4ab203fb2a86011a3a3999571c5ab2479beae6a6d3f`; guard hash прежний. Runtime exe hash взят из launch manifests; принадлежность текущего source snapshot именно этому exe данным ревью не устанавливалась.

### Уточнение по instrumented run

`adaptive/512x288-ortho-progress.log` локализует резкое увеличение стоимости **между завершением плиток24 и32 из36**: GPU dispatch растёт с542.834 до1518.857 ms (**+976.023 ms**), submit wall с3741.608 до9014.918 ms (**+5273.310 ms**), число dispatches195→365 (**+170**), next groups64→16; наблюдаемый max batch достигает18.613 ms, оставаясь ниже50 ms. На checkpoint32 внутренний frame clock13762.194 ms плюс внешний offset364.279 ms оставляет примерно **874 ms** до общего15s лимита. Затем штатный `WALL_TIME`, exit3. Это доказывает рост измеренной GPU стоимости и числа отправок на указанном участке; **не устанавливает его точную причину** (сложность лучей, изменение производительности устройства и другие факторы отдельно не изолированы). Утверждать только host/copy bottleneck теперь нельзя; приписывать всё конкретному shader branch тоже нельзя.

Два других instrumented run завершились тем же exe `eb444a181c6cf9668f80b8010c4bbd4726b44cbe0f41aa19eac89df8ea83a9aa`:

| Полный кадр | Native / transport | Dispatch GPU, ms | Max batch, ms | Launch wall, s | Tiles |
|---|---|---:|---:|---:|---:|
| 384×216 ortho | PASS / PASS | 439.098368 | 5.475328 | 8.250 | 21, хвост1024 |
| 512×288 perspective | PASS / PASS | 1548.146688 | 15.236096 | 13.750 | 36 |

Основание: `adaptive/{384x216-ortho,512x288-perspective}-progress-launch.json` и соответствующие `*-progress/viewport-transport.json`. Оба отчёта явно содержат `transport_verified:true`, **`geometry_verified:false`, `viewport_verified:false`**. Это приёмка передачи и адресации, не полная независимая геометрическая верификация. Perspective512 также проверил canonical input4788660bytes (>4MiB) при реальном input stage201140bytes, target2359296bytes (>2MiB) и readback chunks65536bytes; тем самым подтверждён смысл разных transfer/resident caps.

Для полного1440p измеримый необходимый порог при неизменном guard — **3 686 400 rays менее чем за2000ms**, то есть более **1 843 200 rays/s** или менее **0.542535 µs/ray** в среднем, причём BAKE/copies тоже расходуют этот budget. У успешного384 ortho измерено5.293914 µs/ray, у512 perspective10.499042 µs/ray — примерно9.76×/19.35× медленнее уже этого оптимистичного порога. Следовательно, штатный завершённый1440p при нынешней измеренной производительности не обоснован; нужен существенно более быстрый kernel/путь с проверенной геометрией. Это **практическое основание отложить полный нагрузочный run, а не математическое доказательство невозможности любого1440p**: набор лучей и масштабирование меняются. Линейная экстраполяция и эти transport runs **не являются hardware G2 measurement**. Scratch ramp25 candidate здесь не оценивался; исход не заявляется.

## Итоговое обновление: actual1440p и следующий архитектурный шаг

Свежие фактические результаты заменяют прежнее «ramp25 в процессе». По `adaptive/512x288-{ortho,perspective}-ramp25-launch.json` оба полных кадра512×288 завершились с native exit0 и36tiles: ortho **1461.784576 ms GPU / 13.719 s launch wall**, perspective **1036.417024 ms GPU / 11.078 s wall**; max batch19.812352/13.985792ms. Scratch exe SHA-256 `d609a955b77fc83fa2d4610e22e18777e1b4c6017b1911d3068747567df91b48`. Оба `viewport-transport.json` подтверждают `transport_verified:true`, сохраняя `geometry_verified:false` и `viewport_verified:false`. Это улучшение завершения512, не приёмка геометрии этого размера.

Один actual **2560×1440 perspective** штатным Release exe `53f3aaa02c1c71bc9fa573d787935b90de5487374666d9e29e7750b266f26154` завершился **WALL_TIME15000, native exit3**, launch wall15.093s. Источники: `engine/bench/results/s5-camera-frame/adaptive/2560x1440-perspective.log` и `2560x1440-perspective-launch.json`. Последний завершённый checkpoint — **983040/3686400 пикселей (26.67%), 240/900tiles, cumulative dispatch1424.607ms**, max batch10.925ms. Полного кадра нет. Уже checkpoint98304pixels (2.67%) содержал **4.586ms dispatch**, что выше целевых4ms до завершения кадра. Таким образом, **полный аппаратный результат G2 в текущем варианте не измерен и G2 не закрыт**, хотя измеренная часть работы этого пути уже превышает его временную цель. WALL_TIME — ограничение всего guarded run с setup/паузами, не измеренное время полного кадра; число15s нельзя выдавать за frame time.

Следующий шаг следует существующей зависимости P-004 в `.foreman/promises.jsonl`: после аппаратного exact ray/AABB mask — **GPU append/compaction индексов оставшихся лучей**, затем прежний solver по этому списку. Реестр фиксирует побитовую правильность mask на обеих96×54 проекциях:6276ранних Miss и4092оставшихся луча суммарно. Этот факт здесь взят из реестра; повторный GPU запуск ревью не выполнялся. Прототип append должен сохранить исходный rayID; solver/shade записывают результат scatter по этому ID, чтобы перестановка compact list не переставила пиксели или global markers. Ранние Miss сохраняют тот же точный итоговый packet.

Для уже согласованной приёмки этого изменения остаются **равенство результатов в обеих проекциях** с независимым эталоном и измерение **полной цепочки setup/classification + append/prefix + solver + shade** с общим guard и отдельной видимостью фаз. Нельзя предъявить только более короткий solver как время всего пути. Выбор append либо prefix как механизма compaction не меняет это требование. Это продолжение существующего плана, **новых стоп-условий или требований к приёмке данным ревью не добавлено**. Полноценный1440p/G2 остаётся последующей целью; результаты mask/append сами по себе его не заменяют.
