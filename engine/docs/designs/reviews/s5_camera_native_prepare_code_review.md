# S5 native camera-cell prepare — независимое code review

2026-11-24. Ревьюер: Астра 6.0. Основание — `s5_camera_native_prepare_spec.md`, SHA256 `61bc122667bb4af39bc7147818935f37fd2261d908103dc5ad0094e696dc6845`, и одобренный design review `.work/current-session-camera-frame/native-prepare-spec-review.md`.

**LGTM по исходникам. Blocking findings нет.** Реализация соответствует узкому reviewed контракту. Она удаляет повтор proof только в renderer с неизменённой native DDA цепочкой; public checked поведение и endpoint/search/map арифметика сохраняются. Runtime parity, offline DXIL уменьшение и успешный PSO этим review не утверждаются.

Reviewer не изменял core/source и не запускал build/GPU. Выполнены read-only сравнение с immutable `.work/current-session-camera-frame/pre-native-prepare/{camera_cell,camera_ray}.hlsli`, проверка call sites и hash. Текстовые сравнения нормализуют только CRLF/LF; raw SHA ниже учитывает исходные bytes.

## Проверки точного сохранения

| Сравнение с immutable before-state | Результат |
|---|---|
| Prefix всех прежних checked checks от signature до endpoint interval tail | Дословно равен после нормализации line endings |
| Endpoint tail от `camera_event_interval(entry)` до final return | Дословно равен после единственной замены `entry_mask.mask/exit_mask.mask` на `state.entry_faces/state.exit_faces` |
| Helpers перед prepare | Дословно равны |
| Весь код от zero_faces до конца header | Дословно равен; единственное отличие — комментарий prepared helper теперь разрешает checked/native prepare |
| Полный camera_ray.hlsli | Дословно восстанавливается baseline при замене одного нового native→prepared callsite на прежний public first_hit |
| DDA/event/quotient/cell_intersection исходники | Raw SHA остались прежними |

Эти пять текстовых сравнений выполнены программно, все вернули true. Это source evidence, не замена CPU/GPU execution tests.

## Общий endpoint tail и частичные результаты

`camera_cell.hlsli:140`–190 выделяет `camera_cell_prepare_endpoints`. Он создаёт прежний empty segment и ставит reason=`camera_cell_invalid_mask` до старых quotient операций. В baseline перед этим местом все fields оставались empty, кроме reason105: valid0/status4/detail0, нулевые bounds/cell/events. Поэтому новый initialization восстанавливает то же исходное состояние tail побитово.

- Quotient entry/exit вычисляются в прежнем порядке; status3 присваивается в том же месте.
- При отказе quotient120/121 сохраняются тот же выбранный detail и нулевые поля, поскольку интервалы ещё не копировались.
- После успешных quotient копируются те же intervals. При invalid interval/arithmetic122 сохраняются те же уже заполненные поля и нули в остальных.
- Endpoint/axis loops, nested `cell_add/cell_mul`, выбор pinned0/1, проверка interval до clamp и clamp к `[0,1]` не изменены.
- Invalid empty coordinate106, partial endpoint coordinates, delayed cellLower/entry/exit assignment и final status/reason/detail0 не изменены.
- State masks эквивалентны прежним local masks: checked wrapper сначала проверяет их равенство; native wrapper принимает только state, для которого DDA уже вычислил и сохранил их. Tail не принимает внешний state через новый renderer путь.

## Checked и native границы

`camera_cell_prepare:204`–257 сохраняет дословно все прежние active/raw/grid/count/bound/index/factory/progress/membership/mask checks, порядок и refusal reason. До tail ни один старый отказ не удалён. Public `camera_cell_first_hit` остался checked; прежний порядок nodes/tau validation до prepare сохранён.

`camera_cell_prepare_native:194`–202 явно требует Active/segment reason и pitch1. Non-active или неверный reason возвращает полностью initialized InvalidState100; pitch7 — initialized InvalidGrid102. Комментарий требует неизменённую цепочку `camera_dda_begin → camera_dda_advance`; manufactured Active flag прямо не считается доказательством.

Native helper не пытается повторно валидировать запрещённые мутированные структуры; это соответствует reviewed precondition. Public checked путь по-прежнему предназначен для них. Prepared helper теперь корректно документирует оба допустимых происхождения segment.

## Renderer call chain

Единственный production-call `camera_cell_prepare_native` находится в `camera_ray.hlsli:407` внутри child Active loop. Child создаётся настоящим `camera_dda_begin(ray, child_grid)` с pitch1 и далее меняется только присваиванием результата `camera_dda_advance(child)`.

Между begin/advance и native helper нет записи в child; node/metadata проверки и exact parent Entry comparison читают state по значению. Eight-node load уже проверил range и complete node validity; tau был проверен до traversal. `camera_cell_first_hit_prepared` вновь выполняет nodes/tau validation и не меняет controls/search/mapping/counters semantics. Поэтому перенос prepare перед этой повторной дешёвой validation не меняет renderer refusal priority на допустимом входе.

Witness Entry/Exit/cellLower и partial refusal serialization сохраняются прежним окружающим кодом. Immediate non-Miss return, parent/child exit seam, ClosedRightRoot-before-Missing и cleanup не изменены. Проверенный design factory-proof относится именно к этой unchanged chain.

По поиску production shader источников общий tail вызывается только checked/native wrappers, native helper — только указанным renderer callsite. Standalone camera-cell public route не переключён на native.

## Оставшийся gate

До hardware нужны предусмотренные spec full-field prepared/native/public parity, baseline renderer packets, corruption/refusal tests и build обеих конфигураций. Сравнение должно охватывать частичные поля отказов, последовательные advance и symbolic provenance, а не только resolved outputs. Затем offline DXBC/IR measurement; changed-code guarded run оправдан только при существенном уменьшении кандидата. Ни source LGTM, ни меньшее число bytes не доказывают устранение прежнего PSO E_OUTOFMEMORY.

## SHA256 reviewed snapshot

| Файл | SHA256 |
|---|---|
| engine/docs/designs/reviews/s5_camera_native_prepare_spec.md | 61bc122667bb4af39bc7147818935f37fd2261d908103dc5ad0094e696dc6845 |
| pre-native-prepare/camera_cell.hlsli | b0b61af787341255fb77223c0d322c911ad17df24d6aee719088db0f6d946735 |
| pre-native-prepare/camera_ray.hlsli | 4959282abe73adc54ac5361c4bfe01b519a1d2e04a599906768e64db1f33e22b |
| engine/shaders/camera_cell.hlsli | 9caf273f445d58fd728815f4eb1cd80e4107993df57922828365888574d316df |
| engine/shaders/camera_ray.hlsli | f6f11d90141cb78d7d7da28a7e4cb4165dc40df83cc2b6cebd4096ae4f91aed3 |
| engine/shaders/camera_dda.hlsli | b586e8788ccef522183294afa14f058bfc6add148a76e8d7869c02662784673c |
| engine/shaders/camera_event.hlsli | 539a9e0da5c6d1d651dd4aba6914b0585c17e3109d2dd90e4a3a75634756230b |
| engine/shaders/camera_quotient.hlsli | 08c6788fbe6f1a911478a1339ebe50c5b1d529deaebb85401858f79df3ff2087 |
| engine/shaders/cell_intersection.hlsli | 57e96f54edb8ee9039931803a8e9face3c4ff063813d8d8cdc76ee4454bdd546 |
