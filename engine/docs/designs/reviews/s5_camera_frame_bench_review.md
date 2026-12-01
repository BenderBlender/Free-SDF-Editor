# S5 native camera frame bench — независимое source review

24.11.2026. Ревьюер: `camera_dda_review`.

**LGTM по текущему `render_bench.cpp` после исправления schema и выбора white-clay matcap.** Блокеров для первого обычного guarded native run по этому исходнику не найдено. Это source verdict: reviewer не запускал сборки, CPU/native tests или GPU. Полная числовая приёмка требует двух actual dumps и независимой проверки каждого2304pixel кадра.

Рассмотрен весь native bench: CLI, камера, raw rays, matcap bytes, BAKE/source checks, snapshot binding, транспорт, дампы, timing и run status. JSON contract сверен с `verify_camera_frame.py`; companion `report_camera_frame.py` прочитан для границы manifest/visual report. Математический Fraction/Sturm oracle целиком этим review не сертифицируется. Предыдущее `s5_camera_frame_transport_review.md` покрывает pack, transport, geometry/shader и перенос S4 fixture; его старый частичный hash native bench не следует применять к новой версии.

## Камера и raw input

| Свойство | Проверенный source contract |
| --- | --- |
| Размер/параметры | Каждый вызов строит весь64×36 кадр; tauPower20, near0, far1000. CLI не переопределяет размеры, caps, guard или точность. |
| Basis | eye=(145,105,180), target=(0,0,0); forward=normalize(target−eye), right=normalize(cross(forward,worldUp)), up=cross(right,forward), worldUp=(0,1,0). Fixed basis невырожден; host transport повторно проверяет finite/raw basis determinant. |
| Pixel convention | nx=2(x+0.5)/64−1; ny=1−2(y+0.5)/36. Порядок rayIndex=x+64y, X вправо, Y вниз, без пропуска/повтора pixel. |
| Ortho | Origin=eye+right·nx·120+up·ny·67.5; D=forward. Span width240 и aspect64/36 согласованы. |
| Perspective | Origin=eye; D=forward+right·nx·tan20°·aspect+up·ny·tan20°. Нормировка D не нужна и намеренно не меняет исходный параметр t. |
| Raw contract | Construction выполняется в double; каждая окончательная O/D/near/far компонента округляется один раз до binary32 и сохраняется как raw uint32. Shader получает эти bytes, а не реконструирует луч из camera JSON. Геометрическое доказательство начинается от сохранённых raw32. |
| Lattice/world | Этот benchmark использует fixture h=1; O,D совпадают с lattice coordinates именно в этом scope. Это не реализация общей world→lattice камеры для произвольного spacing. |
| Display |13words в порядке spacing,eye,right,up,forward происходят от той же камеры. Shader/CPU display используют их raw32 декодирование; construction JSON сохраняет исходные double параметры. |

White-clay matcap строится на CPU как самостоятельная64²RGBA8 texture с заданными key/fill и именем fixture. Все ветви finite, RGB перед cast находится в0…255, alpha255. GPU получает сохранённые bytes через t2; root geometry и field sampling не участвуют в изготовлении matcap. Это фиксированный asset конкретного run; переносимость `pow` на последний byte не предполагается — verifier читает фактические bytes и manifest hash.

## Source checks, владение и guard

Один `run_guarded_bench` охватывает подготовку fixture, единственный BAKE/readback,32probes, все745472selected-node checks,1024independent-double checks, certify, pack, построение камеры/matcap, полный frame transport и запись payloads. BAKE и frame получают один `BenchGpuBudget&`; повторного BAKE после certify, second-view cache, process splitting или вложенного guard нет.

Readback sizes проверяются до source checks; helper также проверяет их самостоятельно. Certificate должен принадлежать prepared scene, иметь0unused nodes и совпадать raw-wise с BAKE. `PackedCameraScene` копирует этот certificate. Transport сравнивает полный GPU readback raw перед первым render dispatch; bench дополнительно сравнивает возвращённый raw с certificate. Даже при одинаковых dimensions чужой snapshot не подставляется через независимый аргумент.

run выполняет один выбранный вид, поэтому ortho и perspective должны быть вызваны двумя отдельными полными ordinary runs. Thresholds и hardware lock находятся в прежнем guard; BENCH_LIMIT возвращается/завершает process без успешного status. Source review не утверждает, что полный workload уложится в разрешённое время.

## JSON, дампы и фактическая статистика

- `scene.json` содержит schema1, fixture_id, spacing_bits, first/grid/atlas, integer lower/upper, jobs, lookup и отдельную summaries table. Bounds читаются из фактического metadata prefix; job и summary поля — из одного packed snapshot. Keys соответствуют verifier. Вторая копия metadata в JSON сама по себе не является proof; verifier сверяет её с `render-input.bin`, BAKE job records и raw atlas.
- `camera.json` содержит schema/name/construction/display_words, размеры/tau, aspect, pixel convention, span либо FOV и clip. `rays.u32` пишет именно использованный vector; `render-input.bin` — именно bytes transport. DXBC dump происходит из того же embedded shader span, который передан PSO.
- Сохраняются captured `atlas.i16`, certificate `certified-atlas.i16`, GPU raw readback `uploaded-atlas.i16`, actual frame96words/pixel, matcap, BAKE bytes, render bytes, shader, scene/camera/timing и fixture atlas/program metadata. Название uploaded-atlas означает именно возвращённую transport копию GPU resource, а не ещё один host input.
- `RunSummary` начинается с false/0; sourcechecks_count копируется из validation после реально завершённых loops. При исключении фаза фиксирует sourcechecks_failed=1, не выдумывает количество прошедших узлов. Probes учитываются отдельным count; sourcechecks_count — selected+double. ray_count берётся из фактического vector. raw_upload_equal становится true лишь после transport return и дополнительного полного сравнения с certificate.
- `complete` требует exit0, true raw equality и sourcechecks_failed0. По control flow этот путь возможен только после всех source checks, полных packets и payload dump. Status временный файл закрывается перед rename и публикуется после возврата guard. Fresh-output rule отвергает непустой каталог, поэтому завершённый статус прошлого запуска не может стать результатом нового. Hard watchdog может оставить отсутствующий status; это failed/incomplete input для companion.
- Timing fields происходят от steady_clock/transport timestamps и validation maxima; средние, количества Hit или FPS не подставляются. Source_count/max_errors отражают исполненный run. GPU upload/readback scopes и setup overhead имеют ограничения, уже перечисленные в transport review. Timing не равен итоговой production frame rate.

## Граница companion и финальной приёмки

Native bench не создаёт source manifest: это делает companion после успешного status и наличия actual payloads. `finalize` не является Fraction acceptance; она создаёт identity artifact. Report перед заявлением2304/2304 вызывает `verify_dump` на actual frame; statuses берутся из packets, Unresolved/Invalid остаются в denominator и выводятся отдельно.

Замечание по исходному companion закрыто по source: `finalize` теперь отдельно читает captured/certified/uploaded files, проверяет их попарное равенство, считает отдельный certificate digest и записывает captured_raw tag. `certified-atlas.i16` включён в обязательный manifest inventory. Это проверка actual artifacts; source flag сам по себе не подменяет равенство файлов.

CTest hookup и `tests/run_camera_frame.cmake` также просмотрены: два именованных hardware tests, absolute program path, отдельный config dump root, timestamp+random suffix на каждый run, native fresh-directory refusal, RESOURCE_LOCK sdf_gpu и внешний TIMEOUT20. На этом срезе wrapper проверяет native exit; запланированный finalize→verify после него ещё не реализован и в pass не включён. Внешний timeout45 для native+offline допустим лишь как CPU-inclusive лимит: собственные hardware watchdog15s/budget/fence/duty должны остаться прежними. Каждый offline код возврата и тот же fresh dump должны проверяться отдельно.

Оставшиеся gates: native build/tests; два ordinary full64×36 runs без BENCH_LIMIT; manifest equality/binding; independent all-pixel first-root/position/witness/status и display checks; PNG/HTML из проверенных actual packets. Здесь не заявляются G1, production FP32 или производительность viewport.

## SHA-256 рассмотренного состояния

| Файл | SHA-256 |
| --- | --- |
| `engine/bench/render_bench.cpp` | `34fefd34f1e7b956847f2f35ff8982c8104134216e748dd68f18edd33cda6eae` |
| `engine/bench/offline/verify_camera_frame.py` | `33dbdd9c8350d8c42b7e3bdfac9bc635b7e04c67d1e01dfb801638a98429072f` |
| `engine/bench/offline/report_camera_frame.py` | `221cfce724b05627e3d52448a9f9496af450fa065b694c1254f043f14c17a56c` |
| `engine/tests/run_camera_frame.cmake` | `9d7b69b6df743e9fd7cf2f1c4bfb57af7769f69daeff2adf2050cea78a822ee7` |
| `engine/CMakeLists.txt` | `3a1cc444ba168c0d18d40e763a12a08dfc171c9af117882872d95257abdb2aa7` |
