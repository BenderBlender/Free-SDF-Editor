# Астра 6.0 — FP32 dyadic-box NoRoot filter

26.11.2026. Независимое review предложенного алгоритма и текущих camera-cell/result interfaces. Реализация и GPU из этой консультации не запускались.

## Вердикт

**Математическая схема PASS.** Это удачный первый узкий FP32 фильтр: он не требует error epsilon, FP32 FMA residual или приближённого Hit. При указанных bounds вся вычислительная цепочка integer-exact в FP32. Допуск к actual GPU — после CPU witness coverage и явно зафиксированной семантики counters/trace-controls.

Фильтр возвращает только `CertifiedNoRoot` либо `Inconclusive`. Во втором случае прежний FP64 получает те же original nodes и exact prepared segment. Изменения DDA, raw rays, root tolerance, membership/ownership, caps и normal/shading не нужны.

## 1. Предусловия и bbox

Вход — **доверенный** результат действующего native/checked prepare, связанный с текущей DDA cell, а не произвольная структура с выставленным valid. Все8 nodes заранее проверены в[-32767,32767]; tau и прежние input/segment отказы выполнены в исходном порядке. Для каждой оси a/b intervals finite, ordered и находятся в[0,1]. Неподходящий фильтру interval даёт Inconclusive с прежним обработчиком, не clamp-to-valid.

Истинные концы локального отрезка содержатся в a/b boxes. Все точки прямого отрезка имеют каждую координату между координатами концов, значит содержатся в axis-aligned bbox с нижней границей min(a.lo,b.lo) и верхней max(a.hi,b.hi).

Масштабирование каждой границы на8 — точное binary64 в диапазоне[0,8]. Для неотрицательного значения integer conversion с truncation даёт floor. Для верхней границы `t=int(scaled); high=t+(double(t)<scaled)` даёт ceil. Получаем целые0<=low<=high<=8 и закрытую коробку `[low/8,high/8]`, содержащую истинный segment.

Нельзя сначала округлять границы в FP32 и нельзя вычислять ceil через `1-x`: при tiny positive x выражение1−x может округлиться до1 и неверно дать верхнюю границу0. Например x=2^-60 требует ceil(8x)=1. Direct double comparison с integer0 это сохраняет. ±0 корректно даёт0. Для upper=1 получается8; для ближайшего double ниже1 также ceil8. Нулевые размеры одной/нескольких осей допустимы, corners просто повторяются.

## 2. Точные corner values в FP32

В каждом corner qx/qy/qz — целые0..8. На каждой оси применять именно ненормированную операцию

`Lq(u,v) = (8-q)*u + q*v`.

Сначала x по4 парам исходных nodes, затем y по2 парам, затем z. Конечный результат — **512·F(qx/8,qy/8,qz/8)**, поэтому его знак совпадает с полем.

Индукция для уровня k=0..3: все результаты целые, их абсолютная величина не больше32767·8^k. Это следует из неотрицательных weights с суммой8. Каждый отдельный weighted product также не превосходит этого bound; сумма двух terms укладывается в тот же bound даже при разных знаках.

| Уровень | Максимальный модуль |
|---|---:|
| nodes | 32767 |
| после x | 262136 |
| после y | 2097088 |
| после z | 16776704 |

Последнее число меньше2^24=16777216. Все integer operands, products и sums представимы в binary32 точно. Поэтому исходная последовательность отдельных multiply/add точна. Direct fused multiply-add этой же схемы также точна: exact итог representable, второй product уже exact. Ненулевой промежуточный результат имеет модуль>=1; subnormal/FTZ отсутствуют. ±0 принимаются как zero и не проходят строгую sign проверку.

**Compiler precondition:** сохранить -Gis и precise/контролируемую ассоциативность. Доказательство относится к данной weighted форме, не к произвольному algebraic rewrite. Вариант `8*u + q*(v-u)` может создать промежуточные величины за2^24; обычный normalized `lerp` тоже имеет другой rounding contract. В emitted DXIL проверить форму operations/precise metadata и отсутствие недоказанного reassociation. Direct FMA запрещать ради этого proof не требуется.

Доказательство одинаково допускает integer implementation, но выбор FP32 может быть полезен по throughput. Сам по себе тип FP32 ещё не означает ускорение.

## 3. Почему strict corner sign достаточен

Трилинейное поле отдельно аффинно по каждой координате. На любой закрытой axis-aligned subbox его значения — convex комбинации восьми значений в corners этой subbox. Следовательно, восемь strictly positive corner values доказывают F>0 во всей коробке; strictly negative — F<0. Коробка содержит весь закрытый ray segment, поэтому roots, включая оба endpoints, отсутствуют.

Если хотя бы один corner value равен0 либо знаки смешаны, **только Inconclusive**. Нельзя использовать majority sign, sign endpoints луча, abs-value threshold или считать zero касанием за пределами segment. Консервативность bbox может снизить coverage, но не создаёт false NoRoot.

Сначала применять уже существующий integer nodal reject. Для оставшейся mixed/zero cell полный dyadic box `[0,8]^3` не способен дать новый успех: его corners — исходные nodes, умноженные512. Такой box можно сразу считать Inconclusive и не вычислять56 weighted lerps. Это отдельный простой shortcut с тем же доказательством.

## 4. Counters, controls и first-unknown

Новый сертификат для mixed cell — не bitwise-neutral замена старого solver. Прежний solver мог потратить visited>1/depth>0 либо вернуть conservative Unresolved в фактически пустом segment. Новый exact NoRoot вправе это разрешить; нельзя копировать неисполненные visited/depth или обещать одинаковые96words.

Предлагаемый явный production contract: filter-certified cell возвращает local `(Miss,reason0,visited1,depth0,u=[0,1])`, где visited1 — одна завершённая корневая проверка-сертификат, как для существующего nodal reject. Отдельно считать filter_attempted/filter_rejected/filter_inconclusive и фактические FP64 visited. В frame diagnostic counters будут законные отличия; зафиксировать их смысл в short spec. Reference/trace API и его реальные Bernstein controls не менять.

Фильтр применим только когда `emit_controls=false` в renderer path либо отдельном internal helper. При `emit_controls=true` оставить прежний расчёт controls/search; иначе нулевые фиктивные controls будут выглядеть как Coincident в trace. Общая post-search mapping/enclosure часть остаётся той же: local [0,1] mapping, validation, cells1, cellLower и provenance-none. Не перескакивать через её refusal только потому, что filter доказал sign.

При Inconclusive FP64 работает на исходном prepared segment и nodes, не на quantized box. Пока segment не разрешён, нельзя advance к следующему. При CertifiedNoRoot uncertainty действительно снята доказательством, поэтому разрешено продолжение; это не пропуск первого неизвестного. Ранний FP64 Unresolved, для которого filter Inconclusive, по-прежнему останавливает луч раньше позднего Hit. Missing, malformed metadata/nodes, counter overflow сохраняют свои приоритеты.

Если новый filter разрешил старый Unresolved и привёл к более позднему Hit/Miss, acceptance идёт по independent Fraction first-root/coverage, а не по требованию прежнего terminal status. На случаях, где оба алгоритма дают Hit, earliest root и его enclosure проверяются независимо.

## 5. CPU witness gate

До GPU собрать все **реально достигнутые** segments обоих сохранённых frame runs с actual raw nodes и original prepared a/b boxes. Frozen rays/atlas/scene revision, без отбора удобных pixels. Для каждого получить grid-box,8 scaled corner values, result и generic solver status/visited/depth.

1. Сверить каждый FP32 corner побитово с независимым int64 weighted evaluation. Int64 oracle не должен вызывать тот же FP32 helper.
2. Проверить quantized box containment исходных double bounds через exact rational/bit representation; сравнение исключительно FP32 здесь недостаточно.
3. Для каждого filter reject независимый polynomial/Fraction oracle подтверждает отсутствие нуля на исходном закрытом segment. Generic solver comparison полезен, но его Unresolved не является доказательством неверности stronger certificate.
4. Посчитать attempts после nodal reject, full-box early inconclusive, certified rejects, fallback calls и суммарные saved generic visited/controls. Отдельно сколько generic Unresolved стало certified empty. Старый75% nodal corpus не является coverage этого нового filter.

Обязательные целевые тесты:

- ±32767 и сильная cancellation; q=0/8 и внутренние q1..7; итоговые значения−1,0,+1; sign inversion узлов;
- exact k/8 и ближайшие double с обеих сторон каждого grid plane; tiny positive2^-60 и положительные subnormal, ±0,1/nextdown1;
- zero-thickness boxes, reverse segment, seam/edge/face ownership;
- mixed nodes, но строго одноимённая малая subbox; root вне box; root на box/segment boundary; double tangency и три roots;
- sentinel−32768/32768, NaN/Inf/inverted/out-of-domain endpoint intervals, invalid tau/segment — без нового successful result;
- early Inconclusive→FP64 Unresolved перед поздним Hit; early certified-empty→later Hit; closed-right root перед Missing.

Tiny double cases проверяют bbox construction, а не FTZ внутри FP32 field evaluation. Если существующий подготовленный path не порождает некоторый synthetic input, отметить это как helper-boundary regression.

## 6. Cost gate и actual GPU

Наивный расчёт8 corners требует56 weighted lerps (до168 scalar multiply/add operations), плюс6 double границ/int conversion и sign tests. Он существенно проще FP64 interval controls, но при низком coverage добавляет эту цену почти каждому mixed cell перед прежним solver. Можно совместно переиспользовать intermediate values и снизить число lerps до24, однако это отдельный кодовый вариант; сначала измерить понятный baseline и не менять арифметический порядок без review.

CPU coverage позволяет оценить пригодность, но не предсказывает GPU speed: register/private footprint FP64 fallback может сохраняться даже у rejected lane. Для положительного practical signal нужны заметное число действительно исключённых controls/search и отсутствие огромного extra cost на fallback-only cells. Не вводить произвольный обязательный процент как замену замеру. При нулевом/ничтожном coverage зафиксировать no-benefit и не запускать hardware ради формального шага.

При достаточном witness signal один controlled actual A/B: одинаковые rays/atlas/batching/strict flags/guard, сравнить GPU trace sums и max batch, весь кадр/Fraction и counters согласно новому контракту. Первая цель — measurable useful rejection без false NoRoot, а не G2. Отдельные fallback queues/FP32 traversal не добавлять в тот же срез. При отсутствии GPU выигрыша оставить честный результат; фильтр можно использовать позже внутри отдельного fast pass, но текущий production ускоритель не объявлять готовым.
