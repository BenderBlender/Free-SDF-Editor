# S5 camera quotient — независимое ревью реализации

2026-11-24. Reviewer: `/root/s5_cell_solver`.

**LGTM по исходникам. Блокирующих дефектов не найдено.** Реализация соответствует принятому §2 `s5_camera_ray_spec.md` и использует frozen event foundation без расширения его factory-контракта. Это допуск к сборке, независимому Fraction corpus и CPU/HLSL проверке, не заявление об уже проверенном GPU pipeline или готовом camera renderer.

Reviewer прочитал `camera_quotient.hlsli`, `.work/s5-camera-quotient-implementation.md`, §2 ray spec и EFT/constructors из `camera_event.hlsli`. Исходники не менял, сборку, численный corpus и GPU не запускал.

## Зафиксированный снимок

| Файл | SHA-256 |
|---|---|
| `engine/shaders/camera_quotient.hlsli` | `08c6788fbe6f1a911478a1339ebe50c5b1d529deaebb85401858f79df3ff2087` |
| `engine/shaders/camera_event.hlsli` | `539a9e0da5c6d1d651dd4aba6914b0585c17e3109d2dd90e4a3a75634756230b` |
| `.work/s5-camera-quotient-implementation.md` | `2e18d6ad93034fc0e76b5adb6ddbb5e2389ac01f96e1535be83326868d53bb8f` |
| `engine/docs/designs/reviews/s5_camera_ray_spec.md` | `e70f672dfcbee6becace3d566018ec1a840aef8dc25b6ab1c83b45a1cde0a792` |

## Численное основание

Factory event имеет точный numerator `Nhi+Nlo`: сумма int32 face и decoded raw binary32 origin через полную TwoSum, с точной сменой знака при отрицательном D. Parameter event хранит decoded raw32 и D=1. Все компоненты числителя кратны `2^-149`, D положителен, `2^-149≤D<2^128`. Ненулевое событие лежит строго между `2^-277` и `2^278` по модулю.

Guard в строках 60–67 допускает конечный ноль либо `2^-280≤|q|≤2^280`. Константы собраны точными bits: biased exponents 743 и 1303. Ненулевой binary64 q в этом диапазоне кратен `2^-332`; поэтому qD кратен `2^-481`, а `|qD|<2^408`. Числитель и его EFT-компоненты гораздо меньше верхней границы product. Промежуточные суммы/разности expansion имеют лишь постоянный дополнительный запас по показателю, далеко от binary64 overflow.

На этой общей двоичной решётке ненулевой остаток не может уйти к binary64 underflow: при ULP мельче решётки значение уже представимо, при более крупном ULP округлённое значение остаётся кратным решётке. Поэтому `camera_event_two_product(q,D)` с отдельным rounded multiply и fused residual возвращает точную пару. Здесь нет переноса более узкого proof event×event без проверки нового q-домена.

`camera_quotient_residual` добавляет Nlo, Nhi, −product.low, −product.high через frozen grow-expansion с полной TwoSum. Начиная с пустого expansion, каждое grow сохраняет упорядоченное неперекрывающееся представление точной суммы; zero elimination исключает фиктивный старший ноль. Знак последней компоненты действительно равен знаку N−qD. Четыре входных scalar требуют не более четырёх компонент, capacity=8 достаточен. Обработчик всё равно проверяет `expansion.valid` до использования знака.

## Bracket и пограничные пути

- D>0, поэтому знак N−qD однозначно задаёт сторону следующего кандидата. После каждого неуспешного шага `previous` сохраняет исходный знак residual. Первый противоположный знак доказывает bracket из соседних representable doubles; residual=0 доказывает точечный результат. При отрицательном времени порядок lo/hi остаётся правильным.
- Guard проверяется у seed и у каждого следующего candidate до TwoProduct. Любой отказ имеет `valid=0`; нули failure packet не являются временем. Цикл проверяет ровно до четырёх соседей. `steps` считает предложенных соседей, включая сосед с failed guard; исходная residual-проверка имеет steps=0.
- `camera_quotient_next` использует только uint32 carry/borrow. Для положительного значения nextUp увеличивает bits, nextDown уменьшает; для отрицательного — наоборот. Перенос через low word 0/0xffffffff корректен. Нулевая ветка возвращает ±minsubnormal по направлению; штатный ненулевой event от zero seed отказывает раньше этой ветки.
- Точный ноль от любого знака canonicalized в +0 в обоих endpoint fields. Failure fields lo/hi тоже +0; valid, reason и steps назначены во всех return paths. `CameraEventOrder.valid` проверяется до order, поэтому invalid residual не превращается в доказанное равенство.
- Seeded API не использует zero/parameter shortcut. NaN, Inf и значения вне guard отвергаются даже у point event; seed=±0 при N≠0 даёт ZeroSeed. Exact zero seed при N=0 даёт canonical point. Специально плохой finite seed может исчерпать бюджет или выйти за guard, но не получить ложную огибающую.
- В штатном API zero shortcut и D=1/Nlo=0 shortcut точны для разрешённых factory events. Остальные случаи используют native divide только как предложение seed, затем проходят тот же residual certificate. Корректно округлённое деление не является предпосылкой результата.
- Invalid constructor events и malformed basic finite/positive-D fields отвергаются до arithmetic. Произвольные вручную сконструированные triples, нарушающие factory quantum/range, не входят в контракт; этот review не требует их доказательной поддержки. Дополнительные finite checks не объявлены валидатором такого расширенного домена.

C++ переиспользует `std::fma`/bit_cast, HLSL — double `fma`/asuint/asdouble. EFT-инструкции сохраняют принятые precise/FP-contract ограничения; actual strict compilation и FP64 device support остаются обязательными при подключении target. Бюджет соседних кандидатов — численный отказ, не геометрический Miss, epsilon или сужение исходного луча. Event ordering по-прежнему выполняет exact event comparator.

## Граница проверки и следующие доказательства

Независимый Fraction corpus готовит другой reviewer непосредственно из raw O/D/parameter bits и int32 face. Требуются exact enclosure/adjacency, signed/subnormal raw inputs, int32 extrema, cancellation, ±0 и переносы low-word. Seeded offsets 1–5 ULP должны проверить границу четырёх шагов, wrong sign/NaN/Inf/out-of-domain — initialized refusal.

Особенно полезный CandidateDomain case: положительное ненулевое событие и seed=−2^-280, либо зеркальные знаки. Следующий сосед в сторону нуля уже вне guard: reason=22, steps=1, valid=0. Точный target ±1 с seed на четыре ULP допускает point на шаге 4; пять ULP должны закончиться StepBudget. Inexact ±1/3 проверяют возврат соседней огибающей, а не точечного приблизительного quotient. Эти случаи переданы автору corpus и не запускались reviewer.

После corpus/root integration нужны CPU/HLSL tuple parity и проверка полного failure packet. Само LGTM не заменяет этих проверок и не расширяет принятую область на DDA, interval cell controls или first-hit renderer.
