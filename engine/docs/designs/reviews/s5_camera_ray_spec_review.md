# S5 camera-ray adapter: независимое review Astra 6.0

## Закрытие R1/R2 — 24.11.2026

**PASS: оба замечания закрыты чтением обновлённых §5–6; контракт quotient/DDA/true-ray adapter можно реализовывать.** Это review документа, не приёмка будущего кода или GPU результата.

R1: ExactBoundary хранит composite `{Entry, Exit, exact_dyadic_u}`; только u=0/1 ссылаются непосредственно на исходные события. Запрещён parameter_event из округлённого t. Focused fixture F=2x−1, O=(0,1/4,1/4), D=(3,0,0), Entry=0, Exit=1/3 даёт exact u=1/2 и t=1/6 и проверяет именно ранее отсутствующий случай.

R2: closed-AABB oracle фильтрует каждый положительный интервал по exact rational midpoint, использует mathematical floor и stationary outer-max ownership, распространяет правило на pitch7 bricks. Point-only пересечения исключены из cell trace, domain Grazing остаётся отдельным результатом. Проверка отсутствия щелей/положительных перекрытий и сохранение closed right endpoint до next missing сформулированы явно. Есть focused stationary face/edge и point-only fixtures.

Замечаний к этим исправлениям нет. Scope frozen event foundation не расширен; следующим остаётся quotient helper с Fraction-проверкой, затем iterator и controls/search adapter.

24.11.2026. Прочитаны `s5_camera_event_spec.md`, `s5_camera_ray_spec.md` и существующие `cell_search`/interval primitives в `engine/shaders/cell_intersection.hlsli`. Scope: quotient, DDA, controls и earliest-hit contract; core не изменялся, сборки/GPU не запускались.

**Вердикт: можно реализовывать quotient helper. До заморозки контракта результата и oracle исправить два небольших пункта ниже. Математического блокера в предложенном построении true-ray controls не найдено; production renderer для этого среза не требуется.**

## Замечания

**R1 — symbolic ExactBoundary недостаточно определён (§5).** Текущий `cell_search` выдаёт reason ExactBoundary не только для входа/выхода cell, но и для точного нуля на внутренней dyadic границе subdivision. Пример: F=2x−1 (integer nodes −1/+1), A.x=0, B.x=1; корень u=1/2. Для произвольных исходных O,D соответствующее t не обязано быть raw32 parameter_event и не обязано совпадать с integer-face event. Поэтому нельзя безусловно сохранять «соответствующий CameraEvent» для каждого такого Hit.

Исправление: различить геометрическое событие u=0/1 и subdivision boundary 0<u<1. Для второго сохранять пару exact Entry/Exit и exact dyadic u либо только certified global enclosure с явным типом provenance. Не создавать CameraEvent из округлённого t. Обычное преобразование `Entry+(Exit−Entry)*U` остаётся корректным. Добавить Fraction fixture внутреннего точного dyadic root при t, не представимом raw32.

**R2 — независимый oracle должен разрешать закрытые AABB-дубликаты (§6).** Перебор closed cell AABBs даёт несколько ненулевых интервалов для луча, лежащего на общей грани/ребре, а также нулевые интервалы в точках касания. Это не тот ownership trace, который задан DDA. Без явного правила oracle может объявить корректный trace ошибочным либо выбрать root из ячейки, которой renderer не владеет.

Исправление: в oracle независимо собрать exact event intervals, затем для каждого положительного интервала выбирать cell по exact rational midpoint и stationary-coordinate ownership; целочисленная stationary координата принадлежит floor-cell, outer max — последней. Нулевые интервалы не добавлять как cell segments. Closed right endpoint уже выбранной ячейки сохранить, чтобы boundary Hit возвращался до проверки следующего missing brick. При сравнении геометрического earliest root отдельно от trace можно рассматривать все совпадающие incident cells только при доказанном seam agreement. Это уточнение тестового контракта, не требование нового алгоритма DDA.

## Проверка запрошенных доказательств

| Узел | Оценка |
| --- | --- |
| q guard и residual | Bounds согласованы: ненулевой face numerator кратен 2^-149 и меньше 2^129; event имеет 2^-277<abs(t)<2^278. Для guarded normal q quantum не мельче 2^-332, значит qD не мельче 2^-481 и меньше 2^408. Exact residual допустим, включая cancellation. Каждого nextUp/Down кандидата снова проверять guard; четыре шага — work limit, не обещание успеха native divide. |
| Sliver coverage | Символический Entry<Exit сохраняется даже при перекрывающихся enclosures. Запрет сокращать до [entry_hi,exit_lo] закрывает потерю узкого сегмента. Нельзя вводить поздний reject «rounded A==B». |
| Initial ownership/ties | Exact face compare + direction-dependent ownership корректны. В реализации binary search знак event comparison для D<0 обращается: сравнение t с face time само по себе не равно сравнению координаты с face. Все exact equal axes продвигаются вместе; overlap enclosures tie не создаёт. |
| Endpoint correlation | Независимые интервалы A/B содержат одну фиксированную истинную пару. Подстановка смешанных координат расширяет controls, но сохраняет каждый истинный Bernstein coefficient. Для proof не нужна независимость физических endpoints. Корреляционные потери дают Unresolved, а не право использовать midpoint. |
| Zero-face | Четыре exact integer нуля + singleton координата грани дают строго F=0 независимо от остальных координат, включая mixed evaluations. Маска относится к тем же проверенным восьми узлам. B3 zero нельзя вернуть раньше исключения левой части. |
| Underflow multiplication/search | Условие conservative lsbExp(a)+lsbExp(b)>=−1074 достаточно для representable residual. Вне него nextDown/Up(product), включая ±0, даёт enclosure. Guard обязан использоваться и в cell_mid/de Casteljau; существующий raw-only `cell_bound_mul` без этого для нового adapter непригоден. Shared replacement допустим с прежними regression fixtures. |
| Global bracket/earliest | `Entry+(Exit−Entry)*U` через outward интервалы содержит истинный t; пересечение delta с [0,+∞) оправдано exact Entry<Exit. Корреляция лишь расширяет bracket. Ordered search должен останавливаться на первом Unresolved и не пропускать его ради позднего Hit; draft это сохраняет. ExactBoundary provenance требует R1. |

Earliest proof здесь означает: предыдущие положительные сегменты и предыдущие search intervals доказанно без корней; возвращаемый Hit bracket содержит первый корень. Он не означает единственность всех корней внутри bracket и не обещает разрешить каждое касание за depth48/visited1024. Existing search возвращает Crossing лишь при строгих противоположных endpoint signs, а неопределённость честно оставляет Unresolved — это следует сохранить.

## Следующий шаг

Реализовать и независимо проверить quotient helper по Fraction, включая injected плохие candidates. После R1/R2 переходить к exact brick/cell iterator и interval-control adapter с underflow-aware primitive во всём search. Затем ограниченный camera bench на resident atlas. Повторно проектировать frozen event foundation, FP32 queue или полный renderer ради этого review не требуется.
