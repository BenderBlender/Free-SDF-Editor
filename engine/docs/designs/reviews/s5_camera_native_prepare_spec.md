# S5: подготовка ячейки из неизменённого состояния native DDA

24.11.2026. Дополнение к reviewed camera-frame contract. Статус: **на ревью до изменения кода**.

## Основание и выбранный вариант

Текущий frame DXBC 603420 байт отказывает в CreateComputePipelineState с 0x8007000E до dispatch. Тот же отказ при TEMP/TMP проекта; debug layer не добавил сообщений. Existing camera-cell DXBC 380788 байт работает, 101 запись CPU/GPU совпадает. O1/O2 и два варианта `[loop]` увеличили размер/alloca; на GPU их не пробовали. Факты сохранены в `.work/current-session-camera-frame/PSO_OPTIONS.md`, optimizer-comparison.json и loop-experiment/comparison.json. Размер не доказывает причину отказа; этот шаг проверяет одну гипотезу об избыточной работе компилятора.

Выбран узкий внутренний путь: использовать уже доказанные native DDA membership/factory invariants при подготовке endpoint intervals. Общедоступный checked adapter и его реакции на повреждённые структуры сохраняются. Разделение geometry/shade на passes пока не вводится.

## Контракт и граница доверия

Добавляется внутренний `camera_cell_prepare_native(CameraDdaState state)` для **неизменённого** результата `camera_dda_begin` или `camera_dda_advance` по pitch1. Эти state создаются в том же вызове renderer, не загружаются из metadata, packet или пользовательского файла. Между native DDA и helper запрещены изменения ray/grid/index/counts/origin/direction/events/masks/segments. Helper проверяет active/segment reason и pitch1; остальное — precondition конкретного внутреннего call site, а не доказательство от произвольной структуры с выставленным флагом.

`camera_cell_prepare(state)` остаётся checked входом для произвольного state и сохраняет все существующие проверки, их порядок и причины отказа. Public `camera_cell_first_hit` по-прежнему использует этот checked вход. Existing CPU/HLSL standalone camera-cell corpus остаётся на checked входе.

Не вводится serialized trusted bit, generation или право применять native helper к внешнему state. Все функции внутри hlsli технически видимы C++, поэтому имя/комментарий и source-review call sites фиксируют предусловие, как у уже принятого prepared helper. Production API и формат кадра не меняются.

## Обоснование инвариантов

| Повторная проверка checked prepare | Где это установлено для разрешённого native state |
| --- | --- |
| Finite raw O/D/near/far, 0≤near≤far, nonzero D; decoded O/D совпадают с raw | `camera_dda_begin` декодирует и проверяет raw; advance не меняет ray/O/D |
| Pitch1, положительные extent, checked count/bound, index в диапазоне, cellLower=face(index) | begin проверяет grid/counts/bound и initial index; advance проверяет границы перед ±1, пересчитывает cellLower, проверяет segment budget до увеличения |
| Factory representation событий | begin создаёт events только через parameter/face; advance переносит прежний exit в entry; segment_state выбирает exit среди domain_exit и outgoing factory face events |
| Near≤Entry<Exit≤Far | begin пересекает domain с near/far exact comparisons; segment_state проверяет положительный прогресс, выбирая min(domain_exit,outgoing); advance сохраняет старый exit как новый entry и проверяет отношение к domain_exit |
| Closed membership и masks | `camera_dda_segment_state` вызывает `camera_dda_mask` для обоих endpoints и только после успеха ставит active; advance возвращает active только через segment_state |

Для renderer child DDA создаётся по рамке проверенного job с pitch1. Parent/child Entry и Exit по-прежнему сравниваются exact comparator. Native helper не меняет закрытость сегментов, directional ownership/ties, Missing precedence и first unknown.

## Минимальный refactor

1. Вынести существующий хвост checked prepare, начиная с вычисления `camera_event_interval(entry/exit)`, в один общий helper `camera_cell_prepare_endpoints(state)`. Предусловия хвоста — validated raw/grid/factory/progress/membership/masks. Использовать `state.entry_faces/exit_faces`, которые checked wrapper перед вызовом сверил с вновь вычисленными masks. Порядок арифметики, причины 120–124, начальные нули, clamp к [0,1] **после membership**, endpoint provenance и counters не менять.
2. Checked prepare выполняет прежние строки проверки и передаёт state общему хвосту. Native prepare после active/segment/pitch1 проверок передаёт тот же неизменённый state этому хвосту.
3. Только в renderer inner child loop: после проверенной загрузки 8 nodes вызвать native prepare и existing first_hit_prepared. Общий trace уже проверил tau, node Load проверил диапазон; prepared helper вновь проверяет nodes/tau и сохраняет controls/search/mapping. Witness Entry/Exit и cellLower renderer сохраняет как раньше.
4. Никаких изменений DDA, quotient, interval arithmetic, polynomial/search, metadata reader, limits/caps или packet layout.

## Проверки и критерий перехода

- До hardware: независимый source review инвариантов и реализации; build обеих конфигураций; прежние corruption/priority tests checked prepare неизменны.
- Для каждого reachable pitch1 state корпуса camera-cell и DDA сравнить checked/native prepared все поля побитово (через явную сериализацию, без padding), и результаты first_hit_prepared с public first_hit. Включить последовательные advance, stationary face/edge/max, ties, близкие события, отказ quotient и subnormal/extreme raw. Отдельно отказ native для non-active/pitch7. Native helper не обязан распознавать произвольно подделанные active states: они запрещены его контрактом и остаются тестами checked helper.
- Проверить renderer metadata/firstunknown/seam tests и сравнить его результат с прежним checked вызовом на фиксированных rays/fixtures.
- Offline DXC -Ges -Gis -O3: сохранить source hashes, DXBC bytes/hash/IR statistics. Если нет существенного уменьшения, не делать неизменный/заведомо неулучшившийся GPU повтор.
- Если bytecode существенно сократился: один обычный guarded GPU F2 diagnostic. Затем полные ortho/perspective64×36, raw equality, all-pixel Fraction и display verification, Release/Debug regression. Shared checked GPU camera-cell corpus остаётся независимым контрольным путём. BENCH_LIMIT либо PSO failure остаются failed run; лимиты не повышать.

Успешный source refactor сам по себе не закрывает camera-frame gate и не устанавливает причину прежнего 0x8007000E. При повторном отказе сохранить точный outcome, затем пересмотреть вариант split passes по отдельному дизайну.
