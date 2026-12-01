# S5 camera DDA — независимое ревью исходников

Дата: 24.11.2026. Ревьюер: `camera_dda_review`.

**Вердикт: LGTM по исходникам для exact brick/cell iterator. Блокирующих дефектов в проверенном состоянии не найдено. Можно подключать CPU/Fraction corpus и GPU parity стенд. Это не численная или аппаратная приёмка DDA и не завершение S5.**

## Область проверки

Прочитаны `engine/shaders/camera_dda.hlsli`, frozen `camera_event.hlsli`, `s5_camera_ray_spec.md`, его принятое ревью с закрытыми R1/R2, прежнее ревью event foundation и `.work/s5-camera-dda-api.md`. Проверен контракт §1/3 camera-ray spec: raw binary32 input, exact clipping/ownership/events/masks, checked int32-grid traversal и отдельные терминальные результаты.

Вне этого gate остаются quotient enclosures, field loads, residency/missing, controls/search, earliest-root integration, shading и производительность. Заголовки, CMake, тесты, ядро и реестр не изменялись. Сборки, native C++ header и GPU не запускались. Исполнен только независимый Python Fraction-перебор AABB, описанный ниже; он создаёт ожидаемые ответы, а не свидетельствует об исполнении production DDA.

## Проверка инвариантов исходников

| Участок `camera_dda.hlsli` | Вывод |
| --- | --- |
| `begin`, строки 209–274 | Все raw компоненты и near/far декодируются с finite validation; вектор из любых signed zero отвергается. Subnormal D сохраняется foundation decoder. Slab строится точным max/min face/parameter events; stationary axes сравнивают точно представимые binary32 O и int32 bounds. Miss и zero-slab Grazing разделены. |
| `position_order`, 109–127 | `sign(P(t)-face)=sign(D)*sign(t-crossing)`: отрицательное направление обращает order. Нет вычисления приближённой точки для moving координаты. |
| `initial_index`, 129–158 | Binary search ищет первую верхнюю грань строго выше точки для D≥0; при D<0 допускает равенство. Поэтому точный старт на внутренней грани выбирает правильную сторону. Stationary outer max выбирает последнюю cell отдельной веткой. Для count≤UINT_MAX 32 итерации достаточны: исходный диапазон имеет не более 2^32 вариантов позиции, каждый шаг сокращает его как минимум вдвое. |
| `face` и validation, 75–81, 229–246 | При lower<upper unsigned difference совпадает с математическим extent от 1 до UINT_MAX. Pitch 1/7 и делимость проверяются. Все используемые face_index≤count; значит умножение не превышает extent. Unsigned addition с bitcast корректно пересекает signed zero, не вызывает signed overflow. `index+1` не превышает count, включая count=UINT_MAX. |
| `mask`, 160–175 | Обе грани каждой оси проверяются exact predicate. Маски содержат все совпадения, в том числе stationary face/edge и near/far, равные face events. Membership доказан для обоих концов; линейность координат переносит его на весь сегмент. |
| `segment_state`, 183–207 | Exit выбирается среди domain_exit и исходных face events. Требуется строго положительный exact interval. Ни epsilon, ни rounded floor, ни накопление tDelta отсутствуют. |
| `advance`, 287–327 | Сначала caller уже получил закрытый сегмент. Domain exit завершается до перехода в следующую cell. Каждый следующий кандидат снова вычисляется от исходных O,D. Все exact ties продвигаются, а unequal events остаются различимыми даже при одинаковых double quotients. Изменение index предыдущей оси не влияет на вычисление следующей оси. |
| Bound, 232–246, 296–298, 325 | `1+Σ(count−1)` не теряет допустимые UINT_MAX−1/UINT_MAX из-за промежуточной суммы counts. Каждый переход расходует хотя бы одну из Σ(count−1) внутренних граней; bound=Nx+Ny+Nz−2. Guard стоит перед increment segments, а Done раньше guard: последний допустимый сегмент не превращается в ложный Budget. |
| Terminal handling, 83–107, 288 | Поля инициализированы; invalid arithmetic/ownership/nonprogress отделены от Miss и от SegmentBudget. Повторный advance на terminal state возвращает его без изменения. Cell data разрешены только при Active. |

В этом API `Grazing/ZeroSlab` — отдельный терминальный исход, соответствующий `UnresolvedGrazing` документа. Будущий renderer обязан сохранить его как неразрешённое касание, не отображать в Miss. `Invalid/ArithmeticContract` — нарушение exact arithmetic contract, а не нормальная неопределённость quotient helper. Для корректного неповреждённого state достижение геометрического SegmentBudget не ожидается: bound доказан. Проверка самого refusal branch требует отдельного controlled state injection, а не «сложного луча».

Публичные helpers `face/initial_index/segment_state` опираются на validated grid и state из begin/advance. Данный вывод не утверждает безопасность произвольно вручную подделанных внутренних полей state или CameraEvent; это согласовано с factory contract event foundation.

## Независимые численные ожидания

`python -X utf8 .work/s5_dda_review_fixtures.py` дал **PASS: 12 fixtures**, плюс сравнение четырёх parent bricks с 28 child cells. Raw32 decode сделан через Python `struct.unpack('<f')` и `Fraction.from_float`; заголовок decoder не переносился. Oracle перебирает все закрытые AABB, вычисляет rational slab, удаляет point-only intersections, разрешает stationary duplicates по rational midpoint и mathematical floor. Next-boundary DDA/binary search в нём отсутствуют. Покрытие проверяется без щелей и положительных перекрытий. Сохранены rawbits, rational endpoints, cell/index и обе маски: `.work/s5_dda_review_fixtures.json`.

Конкретные fixtures для следующих native/GPU тестов:

| Случай | Вход и точное ожидание |
| --- | --- |
| Directional internal face | Grid [0,2]^3, O=(1,1,1), D=(±1,+0,−0), near=0, far=1. D>0: cell (1,1,1), маски 21→22; D<0: (0,1,1), 22→21. Один положительный сегмент, затем Done. |
| Stationary outer max | Grid [0,2]^3, O=(0,2,2), D=(1,+0,−0), t∈[0,2]. Cells (0,1,1),(1,1,1); маски каждого 41→42. Stationary max принадлежит последней cell. |
| Тройной tie | Grid [0,3]^3, O=(0,0,0), D=(1,1,1), t∈[0,3]. Только три cells (0,0,0),(1,1,1),(2,2,2), маски 21→42. Point-only соседние cells отсутствуют. |
| Различные exact events при одинаковых quotients | Grid [0,3]×[0,2]×[0,1], O=(−2^100,−2^99,1/2), D=(2^100,2^99,0), near=0, far=2. Пусть e=2^-100. Trace: (0,0,0) на [1,1+e], (1,0,0) на [1+e,1+2e], (2,1,0) на [1+2e,1+3e]. Маски 5→2, 1→10, 5→2. Все endpoints округляются binary64 в 1; exact tie есть только у x=2,y=1. |
| Минимальный положительный subnormal | Unit grid, O_x raw `80000001`, D_x raw `00000001`, остальные O=1/2, D=(+0,−0), near=0, far=2. Domain [1,2], единственная cell, маски 1→0. Tiny D не stationary. |
| Минимальный отрицательный subnormal | Unit grid, O_x raw `00000001`, D_x raw `80000001`, остальные как выше. Domain [0,1], маски 0→1. |
| Grazing против Miss | Unit grid, O=(−1,0,1/2),D=(1,1,0),t∈[0,2] даёт единственную точку t=1: Grazing без Active. O=(−1,2,1/2),D=(1,0,0) даёт Miss. |
| Near/far внутри cell | Grid [−2,2]^3, O=(0,1/2,1/2),D=(1,0,0),near=1/4,far=3/4. Cell (0,0,0), interval [1/4,3/4], маски 0→0. |
| Pitch7 → pitch1 | Parent grid [−14,14]×[−7,7]×[−7,7], pitch7; O=(−14,0,7),D=(1,0,−0),t∈[0,28]. Четыре bricks с масками 37→38. Их pitch1 child traversals с исходными near/far совпадают с whole-grid pitch1 trace из 28 cells, включая stationary outer max z=7→cell lower z=6. |

Следующие extreme-grid ожидания выведены непосредственно из integer bounds; миллиардные grids не перечислялись, native заголовок не запускался:

- Grid x=[INT_MIN,INT_MAX], y=z=[0,1], pitch1: count_x=UINT_MAX и segment_bound=UINT_MAX допустимы. O=(0,1/2,1/2), D=(1,0,0), t∈[0,2] выдаёт x cell_lower 0,1 и local indices 2147483648,2147483649. Reverse D_x=−1 выдаёт lower −1,−2 и indices 2147483647,2147483646.
- Тот же grid; O_x=2147483648 (raw `4f000000`), D_x=−1, near=1,far=3. Первый segment x=[2147483646,2147483647], index=4294967294, t∈[1,2]; второй lower=2147483645, t∈[2,3]. Проверяется крайняя допустимая upper face без попытки представить INT_MAX как raw32 origin.
- Тот же count_x=UINT_MAX, но y=[0,2]: математический bound=UINT_MAX+1, обязательный результат Invalid/InvalidGrid до traversal.
- NaN/Inf в каждой из восьми raw компонент, near>far, near<0 и all-signed-zero D должны дать InvalidRay. Неподдерживаемый pitch, неделимый extent, равные/обратные bounds — InvalidGrid. Unchanged advance(terminal), final-segment-before-Done и controlled budget refusal проверить отдельными packet assertions.

## Готовность и оставшийся gate

Обязательных правок исходников по этому ревью нет. Далее нужны компиляция общего C++/HLSL header, сверка production trace с независимым Fraction corpus (включая приведённые extreme-grid fixtures), CPU/GPU packet parity и проверка guard. Успех одного backend не заменяет сравнение с независимыми expected данными. Реальная интеграция missing/closed-endpoint Hit и renderer будет отдельной проверкой.

## SHA-256 проверенного состояния

| Файл | SHA-256 |
| --- | --- |
| `engine/shaders/camera_dda.hlsli` | `b586e8788ccef522183294afa14f058bfc6add148a76e8d7869c02662784673c` |
| `engine/shaders/camera_event.hlsli` | `539a9e0da5c6d1d651dd4aba6914b0585c17e3109d2dd90e4a3a75634756230b` |
| `engine/docs/designs/reviews/s5_camera_ray_spec.md` | `e70f672dfcbee6becace3d566018ec1a840aef8dc25b6ab1c83b45a1cde0a792` |
| `engine/docs/designs/reviews/s5_camera_ray_spec_review.md` | `966beb28c158cef6c80502f86b7fc8fc641f83e4e2e69e4a35456709b595860e` |
| `.work/s5-camera-dda-api.md` | `888aacb8727d962fe2dd8f3b54855f17c865bef8d772f1a05d4ad06729acf4ca` |
| `.work/s5_dda_review_fixtures.py` | `71d752b11435d98b6d4d75fe4b49d0d71ba1eb4a1a5de91640be82945707c914` |
| `.work/s5_dda_review_fixtures.json` | `8038ce9ff6d8990d75d84a8a7632bd80cb673430caaaae85dd752501ccbd79c0` |
