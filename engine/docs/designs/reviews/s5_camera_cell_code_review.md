# S5 camera cell adapter — независимое ревью кандидата

24.11.2026. Ревьюер: `camera_dda_review`.

**LGTM по исходникам кандидата вместе с обязательным общим mul patch. Блокирующих дефектов не найдено.** Можно переходить к интеграции и независимым CPU/Fraction/GPU проверкам. Подключать adapter без `.work/camera-cell-core-mul.patch` нельзя: прежний multiplication certificate не покрывает новый численный домен внутри search. Это source review reference adapter, не численная приёмка и не завершение camera renderer/S5.

## Scope

Прочитаны `.work/camera_cell_candidate.hlsli`, `.work/camera-cell-core-mul.patch`, API документация кандидата, действующие `cell_intersection.hlsli`, `camera_dda.hlsli`, `camera_quotient.hlsli`, `camera_event.hlsli`, §§4–5 `s5_camera_ray_spec.md` и его принятое ревью. Рассмотрены true-ray enclosures/controls, zero faces, underflow, search/global mapping, symbolic provenance и отказы. Ревьюер не изменял кандидат/ядро и не применял patch, не запускал сборки или GPU. API принимает Active pitch1 state от DDA и восемь проверенных resident nodes; lookup/generation/seam agreement остаются обязанностью caller.

Перед завершением root интегрировал кандидат в `engine/shaders/camera_cell.hlsli` и применил общий guard. Дополнительное чтение/diff подтвердили: adapter отличается двумя строками opening comment и эквивалентной HLSL portability заменой struct ternary на инициализацию `time=entry_time` с `if (endpoint!=0) time=exit_time`. Оба endpoint выбираются без изменения значений или порядка arithmetic; вердикт сохраняется. Интегрированный `cell_lsb_exponent/cell_bound_mul` соответствует рассмотренному patch. Вердикт распространяется на эти integrated hashes ниже. Harness/tests/CMake и runtime результаты в этот gate не входят.

## Результаты проверки

| Узел | Вывод |
| --- | --- |
| Validation до exact arithmetic | Проверяются finite raw32 и совпадение cached O,D, nonzero direction, near/far, pitch1, counts/index/base и checked bound. Entry/Exit допускаются только при численном совпадении representation с исходными parameter либо текущими face factories. Поэтому произвольные finite doubles не попадают в EFT comparator вне его доказанного quantum domain. Различие signed zero здесь не меняет математическое событие. |
| True segment/masks | Exact Entry<Exit, near≤Entry, Exit≤far и membership обоих endpoints проверяются до интервального clipping. Все шесть bits масок заново вычисляются и сравниваются с DDA. Точные crossing/stationary грани дают singleton0/1; остальные координаты строятся через outward O+D*T−cellBase. Пересечение с[0,1] сохраняет конкретную истинную точку, поскольку её принадлежность уже доказана. Пустое пересечение возвращает Invalid, а не snapped point. |
| Узкие сегменты | Ни сравнения rounded A==B, ни уменьшения domain до[entry_hi,exit_lo] нет. Exact положительная длина и D≠0 доказывают невырожденность даже при одинаковых/перекрывающихся quotient brackets. Независимые endpoint intervals могут быть широкими; это допустимая потеря точности, не изменение луча. |
| Zero-face certificate | Bit выставляется только если все четыре соответствующих integer nodes равны нулю. Corner indexing совпадает с x/y/z bits existing polynomial. Exact F=0 возвращается лишь при singleton координате сертифицированной грани. Это корректно для A/B и всех шести mixed points; неопределённость остальных координат значения на тождественно нулевой грани не меняет. |
| Bernstein controls | Формулы 3F(A), сумма трёх one-B mixed evaluations, сумма трёх two-B evaluations, 3F(B) соответствуют полиному именно исходного affine ray. Интервальная потеря корреляции расширяет controls, но не исключает истинные коэффициенты. Zero-face сокращение сохраняет тот же полином. |
| Strict node sign | Все восемь строго положительных/отрицательных nodes дают Miss только после prepare/membership. Трилинейные веса в закрытой cell неотрицательны и суммируются в1. Отрицательное поле в начале не объявляется Hit. |
| Shared underflow patch | Для normal `biasedExponent−1075` и для subnormal−1074 — консервативные нижние границы quantum. Их сумма≥−1074 позволяет точный FMA residual; иначе `[nextDown(product),nextUp(product)]` покрывает exact product, в том числе при rounded±0 или потерянном остатке ненулевого product. Zero/±1 identities точны; nonfinite product проверяется раньше shortcuts. |
| Guard внутри search | Заменяется общий `cell_bound_mul`, поэтому protection действует и в `cell_mid`/de Casteljau. Только локальный guard adapter этого бы не обеспечил. TwoSum addition не получает аналогичной проблемы: точная сумма конечных binary64 кратна2^-1074, а в данном конечном диапазоне overflow отсутствует. Старые raw32-domain вычисления сохраняют прежние bounds. |
| Ordered first root | Прежний search получает enclosing controls. B3 exact zero не обходит ранний unresolved endpoint; ранний Unresolved не заменяется поздним Hit. All-zero controls на положительном subdivision доказывают, что фиксированный polynomial равен нулю на интервале, следовательно тождественно нулю на целом ray segment. Поэтому Coincident с global Entry корректен даже если обнаружен не в root search node. |
| Global time/position | Outward Entry+(Exit−Entry)*U содержит true t. `delta.lo=max(delta.lo,0)` допустим только благодаря проверенному exact Entry<Exit. U=0/1 использует исходный verified endpoint bracket. Position строится из A+(B−A)*U, затем пересекается с convex unit cube и переносится в lattice. Корреляции расширяют bounds; global width нигде не приравнивается local u-width. |
| Provenance | ExactBoundary хранит оба factory events и exact dyadic u. Внутренний u не преобразуется в raw32 t; entry/exit kinds используются только при u=0/1. Crossing не получает exact provenance. Coincident указывает первый ноль на Entry. |
| Отказы/инициализация | Все публичные выходы инициализированы. Invalid state/ray/grid/event/membership/mask отделены от quotient/coordinate/mapping Unresolved и от Miss. Quotient reason сохраняется в detail. При failed mapping enclosure_valid остаётся0, numerical outputs обнуляются, local region/visited/depth сохраняются. Factory/helper preconditions явно задокументированы; произвольная подмена state/history не входит в контракт. |

В валидном домене raw |D|<2^128 и factory |t|<2^278 дают endpoint products<2^406; после safe clipping координаты≤1, polynomial coefficients ограничены integer node range. Обычный overflow не требуется для работоспособности этого reference пути. Предохранители nonfinite остаются явными отказами; они не дают дополнительного сертификата для произвольных внешних interval inputs.

## Независимые численные проверки доказательства

Выполнены небольшие Python Fraction вычисления, без переноса всего adapter/search и без запуска кандидата:

- **Internal symbolic root:** F=2x−1, O=(0,1/4,1/4),D=(3,0,0), unit cell. Истинные Entry=0,Exit=1/3; scaled controls=[−3,−1,1,3], de Casteljau midpoint точно0. Значит u=1/2 и composite даёт **t=1/6**. В коде это kind=`dyadic`, исходные Entry/Exit и outward time bracket; fabricated raw32 parameter отсутствует.
- **Product underflow:** a=b=2^-600, exact product=2^-1200, rounded product=0. Оба соседних double ограничивают exact product; interval не exact zero.
- **Residual underflow при ненулевом product:** a=1/2+2^-53, b=2^-1022+2^-1074. Rounded product=`0x0.8000000000001p-1022`, точный остаток=2^-1127, который сам округляется в0. Новый guard отвергает старый false exact certificate и расширяет bounds на соседние числа.
- **Search midpoint:** 2^-1074×1/2=2^-1075 округляется в0; общий guarded primitive даёт ненулевую ширину. Этот пример непосредственно относится к `cell_mid` и защищает от ложного Coincident при subdivision.
- Для каждого axis/side построены nodes F=coordinate−side: алгоритм четырёх node equality устанавливает ровно требуемый один из **шести** zero-face bits. Все проверки прошли.

Эти расчёты подтверждают выбранные fixtures и математические аргументы. Они не заменяют проверку фактических C++/HLSL controls, output enclosures и статусов.

## Следующий gate

Adapter и общий guard уже интегрированы root как единое изменение. Далее проверить legacy161/1178 fixtures, actual Fraction controls/earliest-root brackets для исходного ray, все six-face и mixed-point certificates, identical endpoint enclosures, tiny/reverse/stationary cases, symbolic1/6, прямые underflow primitive/search fixtures и refusal packets. CPU/GPU parity дополняет независимую проверку bounds, а не заменяет её. Resident missing/closed-right-endpoint поведение и реальный кадр проверяются последующей интеграцией caller.

## Проверенное состояние

| Файл | SHA-256 |
| --- | --- |
| `engine/shaders/camera_cell.hlsli` | `0b960359f02cbdb52911b838c8b143c5e03a0aa95c54eaad819b426c5c15cfa9` |
| `engine/shaders/cell_intersection.hlsli` | `57e96f54edb8ee9039931803a8e9face3c4ff063813d8d8cdc76ee4454bdd546` |
| `.work/camera_cell_candidate.hlsli` | `9b79a25fb8d449ea8020dd1b76c7dd89f14819de0a2189473090d0513ff3cb8a` |
| `.work/camera-cell-core-mul.patch` | `887caf0277d72b446a978b8ce4f9e73bcf68f3e71c04d5b916cc7f70da7d2770` |
| `.work/camera-cell-adapter-api.md` | `d30da1dcab1caf81ede3f5dbbd50d547c09d724197b8e42deed2d1a8a0c02045` |
| `engine/shaders/camera_dda.hlsli` | `b586e8788ccef522183294afa14f058bfc6add148a76e8d7869c02662784673c` |
| `engine/shaders/camera_quotient.hlsli` | `08c6788fbe6f1a911478a1339ebe50c5b1d529deaebb85401858f79df3ff2087` |
| `engine/docs/designs/reviews/s5_camera_ray_spec.md` | `e70f672dfcbee6becace3d566018ec1a840aef8dc25b6ab1c83b45a1cde0a792` |

