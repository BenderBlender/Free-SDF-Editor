# S5: проверяемый CPU cursor DDA

Астра 6.0, 26.11.2026. Проверены текущие `camera_dda.hlsli` и `camera_event.hlsli`. GPU не запускался.

**Решение: PASS для ограниченного CPU-прототипа с checked replay decoder.** Это не разрешение trusted production restore и не доказательство ускорения. Generation/provenance реальной GPU-очереди, continuation всей трассировки и сохранение first-unknown в общем pipeline остаются отдельными gates.

## Формат и обязательная проверка

Cursor содержит `uint index[3]`, `uint segments` и шесть uint слов точных битов `entry.{numerator_hi,numerator_lo,denominator}`: всего40 байт, parent+child80 байт без envelope/counters/job. Формат задаётся явными словами и порядком low/high, не native struct layout. Snapshot/pixel/ordinal binding определяет исходные immutable ray/grid; child grid должен соответствовать проверенному parent.

Checked decoder проверяет длину/schema, binding, index bounds и `1 <= segments <= segment_bound`; затем выполняет `camera_dda_begin` и ровно `segments−1` штатных `camera_dda_advance`. Каждое промежуточное и итоговое состояние должно быть active. Декодер сравнивает index и все шесть entry words с воспроизведённым состоянием **до интерпретации прочитанных doubles**. Несовпадение, ранний terminal или исчерпание самостоятельного бюджета проверки означает отказ, никогда успешное усечённое восстановление.

Результат checked decoder уже является доказанным native состоянием. Отдельная экспериментальная функция trusted restore на этом доказанном входе вызывает begin для неизменных полей, переносит index/segments/entry, пересчитывает cell_lower и вызывает `camera_dda_segment_state`. Проверяется полная эквивалентность результата и следующего advance штатному состоянию. Эта функция не получает права самостоятельно принимать недоверенный wire.

## Почему одной active-проверки недостаточно

Контрпример: `O=(0,0.5,0.5)`, `D=(1,0,0)`, near0/far3; grid `[0,3]×[0,1]²`, pitch1. Cursor index `(1,0,0)`, segments2 имеет штатный entry1. Подмена на настоящий constructor event `camera_event_parameter(1.5)` проходит membership/progress в `camera_dda_segment_state` и возвращает active `[1.5,2]`, потеряв `[1,1.5]`. Range-проверка segments также не доказывает его фактический номер.

`camera_event_compare` принимает только constructor-origin events. `valid=1`, конечные компоненты и положительный denominator не устанавливают этот контракт для произвольных битов. Даже численно равное альтернативное представление entry нельзя принимать вместо точных штатных слов: требуется сохранить исходный выбор события при ties.

## CPU gate

- Сериализовать каждое active состояние полных штатных DDA-трасс, включая parent/child. Сверять checked decode, trusted restore на доказанном входе и последующий advance по всем полям; doubles сравнивать по битам. Не сравнивать padding через memcmp структуры.
- Покрыть initial/last active, ties двух/трёх осей, near на грани, отрицательные и нулевые направления, ±0/subnormal, extreme допустимые grids и terminal next advance.
- Отрицательные fixtures: midpoint-entry из контрпримера, другое равное численно представление entry, изменённые segments/index/revision/pixel/grid, NaN/Inf/нулевой denominator, усечённый wire. Никакой malformed event не должен попасть в event arithmetic до сравнения с native replay.
- Зафиксировать исходники/компилятор/strict FP flags и corpus hashes. CPU побитовое равенство не является доказательством CPU/GPU parity. Replay time показывать как стоимость проверки, не как производительность будущего renderer.

С указанным gate40-байтовая форма пригодна для CPU-проверки достаточности cursor. Допуск GPU transport и удаление replay требуют нового доказательства provenance, lifetime/revision binding и completion, а затем отдельного аппаратного опыта под прежним guard.
