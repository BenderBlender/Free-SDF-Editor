# S5: review передачи DDA cursor между GPU-проходами

Астра 6.0, 26.11.2026. Прочитан `s5_camera_cursor_transport_spec.md`, сверены ранее изученные `camera_dda.hlsli`, `camera_event.hlsli` и CPU cursor review. Код probe и GPU этим review не проверены; GPU не запускался.

**Вердикт: условный GO для одного малого аппаратного transport probe после конкретизации пунктов ниже. Production fast/fallback — НЕ ДОПУЩЕН этим срезом.** Описанный probe проверяет происхождение, передачу и восстановление активных cursors; он не проверяет возобновление первого неизвестного события, конечную картинку или ускорение.

## Действительная граница доверия

Native GPU writer получает доверенные immutable raw ray/grid и сам выполняет begin/advance. Только этот writer имеет право создать Ready-record; consumer запускается после публикации UAV и перехода SRV, без параллельной записи и повторного использования input. При этих условиях переданные entry words происходят из штатных constructors. Это обоснование позволяет consumer не воспроизводить префикс.

Frame/tile/generation/pixel/ordinal и Ready — **проверки привязки, не доказательство математического происхождения произвольных double**. Происхождение обеспечивается единственным проверенным writer и владением ресурсами. CPU сравнение после readback обнаруживает несоответствие, но не делает ранее исполненный недоверенный event допустимым задним числом. Следовательно, scope probe — корректность этой закрытой цепочки при её выполненных предусловиях, не устойчивость к произвольной порче event payload с сохранёнными метаданными. Если такая защита потребуется, нужен иной fail-closed путь, например checked replay. Контрпример midpoint-entry из CPU review остаётся действительным.

Доверие действительно только для конкретной scene/ray revision, версии ABI, native producer и compiler flags. Простое наличие record с совпавшими ID в произвольном буфере не разрешает trusted restore.

## Что закрепить до первого запуска

1. **Точный ABI и независимое ожидание.** Описать offsets/stride/endianness, low/high порядок шести entry words, schema, Ready/Failed/Empty и output status. Задать immutable request descriptor, содержащий ожидаемые frame/tile/generation/pixel, request ordinal и номера parent/child segments. Consumer сравнивает record именно с descriptor, а не с полями того же record. Grid/ray binding выводится из этого descriptor и неизменной scene, не из записанных произвольных адресов. Если несколько corpus requests относятся к одному pixel, первый probe запускает их раздельно либо явно использует отдельный request-slot: правило «один pixel — один slot» не допускает молчаливой коллизии.

2. **Producer и полнота записи.** Writer проверяет request bounds и выполняет ровно запрошенный native префикс. Ранний terminal, invalid input либо недопустимый segment ordinal → Failed, не частично заполненный Ready. Parent и child обязаны быть active; child grid строится из штатного parent и проверенного job lookup. После записи всех payload words writer публикует Ready. Отдельные dispatch, UAV ordering и UAV→SRV transition должны покрывать именно record resource. Никакой consumer не читает event до schema/binding/Ready/range validation.

3. **Consumer bounds и восстановление.** Сначала shader bounds и checked offset/stride/capacity, затем привязка; после восстановления invariant fields через begin проверить active, `index < counts`, `1 <= segments <= segment_bound` и только затем вычислять cell_lower. Parent restore обязан завершиться active до child-grid/job derivation. Lookup должен подтвердить spatial job mapping/revision; копия job ID в record не заменяет lookup. Любой отказ → отдельный output failure без successful Written. Эти проверки нужны для безопасного доступа, но сами по себе не заменяют producer provenance.

4. **Дублирование ответа сейчас недоопределено.** Два consumer invocation могут записать одинаковые words в один output slot, и readback не отличит их от одного ответа. Проверка «есть один конечный пакет» недостаточна для обещания «получен ровно один ответ». Конкретное исправление: независимый per-request atomic claim/count в output metadata. Consumer после проверки ожидаемого slot выполняет InterlockedCompareExchange Empty→Claimed; при занятом слоте фиксирует duplicate fault и не пишет payload. Единственный владелец завершает запись и публикует Done/Written; итоговый fault делает весь probe failed даже при корректном первом пакете. Тест duplicate запускает две invocation для одного request. Альтернатива — до dispatch доказательно отклонять дублирующий schedule, но тогда нельзя заявлять GPU detection дублированного ответа. Выбрать один контракт явно.

5. **Ограничения первой работы.** Для первого probe только фиксированный малый набор, заведомо помещающийся целиком в заранее вычисленные buffers, без внутреннего range-splitting. Считать размеры checked size_t/uint64 до сужения; неподходящий размер отклоняется. Описанный общий механизм splitting большой плитки отложить: он добавляет lifetime/ordinal/reuse случаи и не нужен для проверки80-байтовой пары. Пределы guard, fence, duty и количество групп не повышать; каждую отправку/copy учитывать прежним helper.

Пункты1–4 — обязательные уточнения контракта, а не новые требования к G2. До выполнения их нельзя заявлять fail-closed binding и обнаружение всех перечисленных ошибок.

## Минимальная приёмка малого probe

- Зафиксировать raw rays, scene/request descriptors и их hashes, snapshot sources, compiler flags, DXIL hashes, размеры buffers/strides и точную команду. CPU строит ожидаемые native states независимо от GPU record; GPU words не используются для формирования ожидаемого ответа.
- Положительные случаи: initial и поздний active cursor, parent/child, оба направления, stationary оси, ties двух/трёх осей, near на грани, ±0/subnormal и переход active→done следующим advance. Подбирать bounded segment ordinals, а не случайно огромные префиксы. Каждый запрос должен содержать конкретные покрываемые случаи; один успешный обычный луч недостаточен.
- Сравнить весь published record и все именованные поля restored state и next advance с CPU native replay по битам, без memcmp padding. Сохранить исходное entry representation при ties. Повторить те же requests с прямым и обратным порядком чтения; перестановка должна менять только порядок обработки, не привязку slots/ответы.
- Отрицательные cases: stale generation, чужие frame/tile/pixel, невыданный ordinal, Empty/Failed record, неверная длина/schema/index/segments, дублированный consumer. Каждый обязан дать заявленный failure/fault и не successful Written. Deliberate duplicate проверяется выбранным механизмом, не только конечными bytes. Sentinel guards входных/выходных буферов остаются целыми.
- Проверить reset/reuse отдельным маленьким проходом: свежая generation, предварительно poisoned slots/output, старые headers не создают новый ответ. Fence предшествует reuse. Для неизменного immutable input сырой ray payload до/после совпадает.
- Любой mismatch, unexpected Ready/Done, missing response, duplicate fault, sentinel damage или BENCH_LIMIT → FAIL/incomplete. Guard exit не является производительным результатом. CPU/GPU event equality на этом корпусе не превращать в доказательство для всех допустимых rays.

Время producer replay, consumer restore, копирований и CPU проверки показывать раздельно. Producer здесь намеренно повторяет префикс для получения доказанного cursor: его стоимость не является ценой будущего fast pass; consumer timing не является временем полного кадра. Ни40/80-байтовые оценки, ни успешный transport сами по себе не доказывают выгоду continuation.

## Отдельный статус production

Production fast/fallback остаётся открытым. Следующий самостоятельный срез после PASS transport: законченный bounded first-unknown→solver→resume на исходных nodes/segment с прежними prefix counters. Нужны closed-right Hit перед Missing, ранний Unknown перед поздним Hit/Invalid, переход после solver Miss без пропуска части луча, queue overflow/stale/completion и отсутствие двойного учёта counters. Затем проверка полного кадра и суммарного GPU времени fast+fallback+resume+shade под исходным guard. Transport review не позволяет преждевременно заменить canonical renderer.
