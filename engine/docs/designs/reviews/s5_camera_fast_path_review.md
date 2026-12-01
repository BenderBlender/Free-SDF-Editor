# Астра 6.0 — первый production шаг после эталонных кадров

26.11.2026. Read-only review по `ENGINE_DESIGN.md` (Goals G1/G2, S5/S7), `s5_renderer_next_plan.md`, `s5_camera_frame_spec.md`, nodal-rejection plan/review и текущим `camera_cell.hlsli`/`camera_ray.hlsli`. Код и GPU не запускались. Два полных actual кадра64×36 и4608 Fraction PASS сообщены основной сессией.

**Рекомендация: сначала закончить сопоставимый batching baseline; затем убрать ненужное построение controls на строго одноимённых camera cells. Первый собственно FP32 срез — только доказательный NoRoot-фильтр, сомнение всегда возвращается в прежний FP64 solver из исходных данных.** Не начинать с приближённого Hit/Newton, смены DDA ownership или ослабления error tolerances.

## 1. Уже доступный точный выигрыш

В legacy `cell_first_hit` ранний integer nodal reject реализован. Но текущий HLSL `camera_cell_first_hit_prepared` сначала строит `camera_cell_controls(...)` и только затем проверяет `input.strict_sign`. Причина — его публичный `out controls`, используемый trace bench. Это кандидат на исключение восьми interval field evaluations при известном отсутствии нуля во всём закрытом кубе. В renderer out controls не читается, и DXC потенциально способен сам выполнить DCE/sinking: фактический лишний GPU расход надо подтвердить emitted IR или A/B timing. Один порядок исходных строк не доказывает выигрыш.

Узкий production/native entry без обещания выдать trace controls может при strict sign пропустить именно controls/search. Сохранить nodes/tau/segment validation, прежний Miss tuple, visited1/depth0, mapping/enclosure и frame counters. Публичный prepared helper, возвращающий controls для trace, оставить прежним. Общую логику не дублировать целиком: review должен показать, что отличен только запрос controls на strict-sign ветке.

Это integer/exact оптимизация, ещё не FP32. При восьми strictly positive или strictly negative raw codes convex trilinear field не имеет нуля в закрытой cell. Zero в любом узле, mixed signs или malformed code запрещают shortcut. Не пропускать membership/prepare раньше времени под видом той же правки: это другой контракт с потенциальной сменой refusal semantics.

Старые7493/9985=75.04% signed cells относятся к corpus1178, не к новым camera frames. Фактический выигрыш предсказывать по ним нельзя.

## 2. Первый собственно FP32 kernel

Начать с **one-sided NoRoot filter на смешанной cell**, при сохранении текущего exact DDA/closed segment. Для минимального среза брать уже проверенный prepared segment; его double endpoint intervals переводить наружу в FP32 и вычислять интервальные Bernstein controls с доказанными rounding bounds. Если все четыре interval controls строго >0 либо строго <0 — закрытый segment не содержит корня. Во всех остальных случаях исполнять исходный `camera_cell_first_hit_prepared` на original integer nodes и original exact segment.

Такой шаг не ускоряет exact DDA/quotient preparation и не обещает достичь G2; зато он отдельно проверяет FP32 арифметику и rejection efficacy, не вводя одновременно новый ray contract. Условия допуска FP32 должны учитывать overflow, underflow/FTZ, conversion и каждую арифметическую операцию. Если bound доказать нельзя — fallback. Простая замена double→float, `mad` вместо double FMA или произвольный epsilon запрещены.

На первом шаге FP32 **не выдаёт Hit/Coincident**, не обрезает uncertain segment и не запускает lookup следующей cell, пока не разрешён этот segment. Newton/extrema могут позже предлагать кандидата, но не являются доказательством отсутствия более раннего корня. Zero endpoint/tangency, несколько roots, almost-tie и near/far clipping остаются в regression.

## 3. Fallback и ресурсы

Первую арифметическую проверку можно сделать с inline FP64 fallback: проще получить parity и измерить пользу фильтра. Но даже редкая динамическая FP64 ветвь может оставить большой register/private-memory footprint всего shader. Поэтому inline вариант — контролируемый промежуточный срез, не доказательство production архитектуры.

Если fallback fraction и стоимость показывают пользу, следующий срез соответствует утверждённому renderer-next plan: отдельные fast/fallback/shade dispatch. Передавать original ray bits, current exact cell events/segment, nodes/revision, counters и первый ещё не разрешённый prefix. FP64 пересчитывает из original данных, никогда из округлённого FP32 polynomial. При FP64 Miss traversal возобновляется после этого segment; при Hit/Unknown фиксируется прежний first-root/first-unknown порядок. Closed-right root должен вернуться до Missing соседней cell.

Queue overflow, missing/stale record, неисполненный fallback и превышение guard означают незавершённый run, не Miss. Все завершения связаны с исходным rayIndex; final Written выставляется после полного результата. Необходимы bounded scratch, generation/completion markers, UAV ordering и проверка памяти. Процент fallback нельзя уменьшать снижением точности или исключением сложных pixels.

## 4. Что измерить без смешения эффектов

| Срез | Основное сравнение | Что считать отдельно |
|---|---|---|
| Batch1→batch8 | Тот же shader, rays, atlas, output packets | GPU sum, submits288→36, max batch, wall/PSO/upload/readback/rest |
| Early camera nodal reject | Одинаковый batch и все96 packet words/полный Fraction | Cells reached, strict-sign cells, реально исключённые controls; GPU trace sum |
| FP32 NoRoot filter | Тот же exact baseline, полный oracle | FP32 attempted/rejected/uncertain cells, fallback rays/cells, причины fallback, max per-ray search depth/visited |
| Separate fallback | То же разрешение и все pixels | fast+fallback+resume+shade GPU сумма, queue high-water/bytes, spills/registers при доступном profiler, PSO время отдельно |

Counters удобнее сначала получить offline из actual raw scene/rays либо отдельным диагностическим shader run. Не включать тяжёлую instrumentation в основной timing и не выдавать instrumented timing за улучшение. Все comparison изображения — полный color/status/depth и разность root/position enclosures; unresolved не прятать.

Низкий fallback fraction сам по себе не доказывает выигрыш: обычные lanes могут сохранять static FP64 footprint, а маленькие fallback queues — иметь плохую occupancy и высокую dispatch цену. При измерении учитывать both fraction и абсолютную стоимость, включая повторное traversal/resume. Прошедшие текущие479.78/304.76ms — затраты маленького reference frame, не projection G2 на большой экран.

## 5. Gate и граница P-004/S5

Первый nodal срез принимается по unchanged public contracts, packet parity на обоих actual кадрах/targeted cases, полному Fraction и измерению без новых порогов. FP32 срез требует самостоятельного numerical spec/review error bounds, adversarial cases и zero false-NoRoot относительно независимого oracle; при неопределённости exact fallback обязателен.

**G2 остаётся ≤4ms при2560×1440 и ≤8ms при3840×2160 для primary rays+matcap**, суммарно fast/fallback/shade. Batching/PSO startup следует показывать отдельно; проверенный малый кадр не закрывает G2. G1 также не закрыт oracle decoded-cache: точность относительно full CSG, screen-space/LOD и нормы имеют свои gates.

Для реальных1440p/4K нельзя масштабировать диагностический packet384B на каждый pixel в нынешнем2MiB output cap. Понадобятся persistent production color/depth/status ресурсы и отдельный bounded diagnostic gather; full workload остаётся одним guarded run. Это отдельный ресурсный шаг, не повод поднять cap так, чтобы сломать доказанный max_pixels/size invariant, или обойти guard разбиением по процессам.

Итог выбора: ранний strict nodal reject — ближайшая конкретная и проверяемая оптимизация текущего renderer; FP32 только доказательный Miss-фильтр — первый безопасный численный production шаг; отдельный FP64 fallback — следующий этап, когда measured efficacy оправдает transport и continuation.
