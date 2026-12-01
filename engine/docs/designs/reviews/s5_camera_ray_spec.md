# S5: исходный camera ray → resident cell → первый корень

2026-11-24. **Draft для отдельного review.** Минимальный event foundation заморожен отдельно в `s5_camera_event_spec.md`; его реализация не ждёт настоящего документа. Здесь определяется следующий законченный срез: shared C++/HLSL general DDA и interval cell adapter, независимые Fraction cases и небольшой matcap/depth кадр реального S4 атласа. Дальнейший production FP32 path использует тот же вход и отдельный whole-ray FP64 fallback.

## 1. Ray и область

Вход `CameraRayBits`:8 uint32 — O[3],D[3],near,far. Это **фактические raw binary32 параметры луча в lattice coordinates**, включая subnormal, а не результат повторного float преобразования на CPU. Все конечны; D≠(±0,±0,±0);0≤near≤far. Направление не обязано быть нормировано, компоненты произвольны. NaN/Inf/неверный interval/нулевое направление → InvalidRay. Tiny D сохраняется decoder из event foundation, не превращается в parallel. Геометрический луч ровно P(t)=O+D*t на заданном interval.

Metadata — проверенные `ResidentRenderScene`/`CertifiedRenderScene`: int32 lattice bounds, lookup, jobs,8³ nodes/7³ cells, exact sign summaries того же снимка. Первый real fixture:1456 bricks, lattice bbox[−91,91]×[−49,49]×[−14,14], spacing1. Это test scene, не ограничение допустимых направлений/координат API. World→lattice camera generation объявляет записанные O,D авторитетными; погрешность этого преобразования не прячется внутри cell solver. h=1 первого кадра не создаёт такой дополнительной ошибки.

Все геометрические события представлены exact `CameraEvent`, а не double t. Parameter events — near/far. Face events — integer boundary и исходные raw O_i,D_i. Exact compare из frozen foundation задаёт order/equality. Численные отказы отделены от Miss.

## 2. Quotient enclosure — отдельный маленький reviewed helper

Нужен `event_interval(event)`, возвращающий verified double[lo,hi] либо UnresolvedArithmetic. Parameter event уже точечный. Для face numerator=(Nhi+Nlo), denominator D>0. Native double division используется **только для предложения q**, без предположения о её lowering/точности.

Ненулевое точное событие этого домена имеет 2^-277<|t|<2^278. Кандидат q допускается только finite, q=0 либо2^-280≤|q|≤2^280; иначе отказ. Для такого q точный знак N−qD вычисляется expansion из Nhi,Nlo и TwoProduct(q,D): products имеют quantum≥2^-481 и модуль≤2^408, поэтому FMA residual и TwoSum снова безопасны. Это отдельный proof, не автоматическое расширение raw32 event comparator. q=0 и N≠0 сразу дают отказ; q=0,N=0 дают[0,0].

При нулевом residual q — точное время. Иначе двигать соответствующую сторону через nextUp/nextDown, каждый раз проверяя **точный** residual. Максимум4 соседних кандидата; guard domain применять к каждому. Вернуть bracket только после доказательства `lo*D≤N≤hi*D`. Не найдено — UnresolvedArithmetic. Это бюджет уточнения, не epsilon и не изменение mathematical ray domain. Специально плохой division candidate обязан честно отказать. Положение и order событий не вычисляются по этим brackets.

## 3. Общий DDA

Slab bbox: для D_i=±0 сравнить точное O_i с integer bounds; иначе построить обе face events. Entry=max(near,axis lower events), exit=min(far,axis upper events), используя exact compare. Entry>exit→Miss; Entry==exit→UnresolvedGrazing, не cell с нулевой длиной.

Начальный integer cell/brick определить exact membership. При необходимости binary search integer faces с тем же event comparator; нельзя взять floor приближённого P(entry). На точной внутренней грани направление<0 выбирает нижнюю ячейку,>0 верхнюю; stationary coordinate выбирает floor, а stationary outer max — последнюю. Все equality axes сохраняются как face-mask. При переходе вычислять очередные грани **от исходных O,D**, выбирать minimum и обновлять все доказанно равные axes. Overlap double brackets не является tie. Искусственный epsilon shift запрещён.

Brick traversal использует certified StrictPositive/StrictNegative для пропуска целого закрытого brick. MayContainRoot запускает cell traversal. Missing/invalid/bad generation останавливает луч до Load; missing не означает пустоту. Каждый положительный cell segment обрабатывается на закрытом true interval. Right-endpoint Hit resident cell возвращается до lookup следующей missing. Старт в отрицательном поле не Hit сам по себе.

Loop bound следует из grid: positive cell segments≤Nx+Ny+Nz−2, для182×98×28 это306; brick segments≤42. Числа вычисляются checked из metadata, а не наследуют synthetic cap64. Неувеличивающееся exact event — InvalidContract; исчерпание явного бюджета — UnresolvedBudget. Эти bounds не меняют аппаратный bench_guard.

## 4. Controls исходного луча без endpoint snapping

Cell segment хранит **символические exact Entry,Exit** и их verified enclosures. Истинные A=P(Entry)−cellBase, B=P(Exit)−cellBase определяют P(u)=(1−u)A+uB,u∈[0,1]. Это тот же исходный ray. Строить интервальные A_j/B_j посредством outward операций над исходными O,D и event brackets. Опорные координаты доказанных crossing/tie faces устанавливать ровно0/1; stationary face также точна. Остальные coordinate intervals пересечь с[0,1] **только после exact DDA membership proof**. Это сужение огибающей известной точки, не clamp округлённой точки. Пустая огибающая означает ошибку контракта.

Не сокращать сегмент до[entry_hi,exit_lo] и не решать продолжение полинома вне true segment. Не подавать rounded float A/B нынешнему `cell_first_hit`. Новый adapter строит controls непосредственно из интервальных A/B, но прежний raw-endpoint API сохраняется для regression. True Entry<Exit и D≠0 доказывают невырожденность; равенство midpoint/interval endpoints не заменяет этот тест.

По тем же integer polynomial coefficients:

`B0=3F(Ax,Ay,Az)`; `B3=3F(Bx,By,Bz)`;
`B1=F(Bx,Ay,Az)+F(Ax,By,Az)+F(Ax,Ay,Bz)`;
`B2=F(Bx,By,Az)+F(Bx,Ay,Bz)+F(Ax,By,Bz)`.

Все F вычисляются с coordinate intervals; потеря корреляции только расширяет enclosure. Интервалы содержат controls **конкретного true ray**, поэтому ordered Bernstein search сохраняет first-root proof. u endpoints/subdivision dyadic точны. tau_power12..24, default20; прежние depth48/visited1024 и honest Unresolved сохраняются.

**Zero-face certificate обязателен для обычных плоскостей mechanic:** по8 integer nodes получить6бит, face bit=1 только если все4nodes этой грани точно0. Если interval point имеет соответствующую coordinate точно0/1, F возвращает exact[0,0] независимо от неопределённости остальных координат. Применять к A/B и mixed-coordinate evaluations. Это не epsilon. B0 zero даёт entry Hit; B3 zero принимается только после исключения ранних корней прежним ordered search.

**Underflow-aware multiplication:** произвольные ray endpoint intervals расширяют численный домен прежнего core. Для двух ненулевых double a,b разрешён старый FMA residual certificate только если `lsbExp(a)+lsbExp(b)≥−1074`; conservative lsbExp для normal=biasedExponent−1075, для subnormal=−1074. Иначе product округлённо вычисляется, но enclosure берётся `[nextDown(product),nextUp(product)]`, даже при product==0. Точный zero operand и ±1 identities допустимы отдельно. Применять этот guarded primitive **также в search mids**, иначе underflow позже может создать ложный Coincident. Normal прежнего домена сохраняет прежние bits. Finite inputs/coordinates≤1 ограничивают controls; nonfinite intermediate — явный отказ.

## 5. Ответ, кадр и production seam

Ответ содержит status/reason, winning cell, число cells/visited, local[u_lo,u_hi], outward global[t_lo,t_hi] и огибающую hit position. Global interval вычисляется из **exact event enclosures**: Entry+(Exit−Entry)*U, true positive delta позволяет пересечь её enclosure с[0,+∞). Нельзя объявлять global endpoint точным из одного rounded t.

ExactBoundary исходного cell solver означает доказанный точечный корень в **dyadic u**, включая внутренний subdivision endpoint (например, u=1/2 для F=x−1/2). Хранить symbolic composite `{Entry, Exit, exact_dyadic_u}`, обозначающий точное Entry+(Exit−Entry)*u. Только u=0 или u=1 непосредственно ссылается на Entry либо Exit. Для внутреннего корня нельзя фабриковать `parameter_event` из округлённого raw32 t: такой event описывал бы другое число. Его global double bracket строится наружным отображением composite, а не объявляется точечным. Coincident означает первый ноль при true Entry и возвращает enclosure Entry.

Hit u-width≤2^-tau; global uncertainty включает event enclosure и outward mapping, отдельно сохраняется и проверяется, а не маскируется малым |F|. Для неразрешённого участка возвращается его область и причина; следующий простой корень не заменяет ранний отказ.

Минимальный кадр64×36: actual mechanic scene, произвольные ортографическая и перспективная камеры, FP64 reference adapter допустим. Camera input и ray bits сохраняются. По Hit — analytic trilinear gradient из победивших nodes, view-space normal, matcap texture, depth; singular normal имеет diagnostic flag. Miss — background, Unresolved — явно отмеченные pixels; они не исключаются из статистики и не принимаются как обычный разрешённый кадр. Никаких новых G1/G2 thresholds.

API сразу допускает fast shader и очередь `{rayIndex,reason}`. FP32 path доказывает решения собственными bounds; иначе очередь. FP64 fallback **повторяет весь исходный ray** по той же immutable scene, а не продолжает неподтверждённый prefix или округлённый polynomial. Capacity/overflow явны; сумма fast+fallback+shade входит в frame timing. Prefix-resume — только будущая оптимизация с отдельным certificate. На этом этапе production FP32 не реализуется подменой double→float.

## 6. Реализация и независимая проверка

Последовательность: event header/tests → reviewed quotient helper → shared general brick/cell iterator + interval-control adapter → small camera shader/bench и реальные изображения. Каждый подшаг входит в один путь к кадру; predicate bench сам по себе не завершает S5. Предлагаемые новые файлы: `shaders/camera_events.hlsli`, `shaders/camera_ray.hlsli`, `shaders/render.hlsl`, target `render_bench`; engine ownership использует уже готовый `render.h/.cpp`.

Offline generator строит Fraction O,D/near/far из raw32. Перебирает все brick AABBs независимо от DDA, затем343cell AABBs каждого пересечённого brick; exact rational slab/order/closed endpoints. **Перебор закрытых AABBs может дать дубликаты для stationary face/edge.** Для каждого положительного пересечения [t0,t1] вычислить exact rational midpoint P((t0+t1)/2) и оставить только cell, которой принадлежит эта точка: по каждой координате математический floor, в том числе для отрицательных координат; stationary integer coordinate принадлежит floor-cell, stationary outer max — последней ячейке. Для brick ownership применяется та же проверка на сетке pitch7. Это независимый midpoint-фильтр, не копия next-boundary DDA.

Пересечения с t0==t1 **не добавлять в cell segments**; нулевой slab всего domain остаётся отдельным Grazing. После фильтрации сортировать положительные интервалы, проверить полное покрытие domain slab без щелей и положительных перекрытий. Closed right endpoint уже выбранной resident cell сохраняется: его root принимается до проверки следующего missing brick. Геометрические roots совпадающих incident cells можно объединять отдельно от ownership trace только при доказанном seam agreement; это не даёт права читать missing cell или менять выбранный префикс.

Далее подставить true rational A/B выбранного сегмента в integer trilinear polynomial и использовать независимый square-free/Sturm. Сохранить geometry trace, earliest root, multiplicities, true symbolic event rationals и first brackets. Подготовка вне hardware wall budget; реальный raw atlas связывается с oracle отдельным certificate. Прежние161/1178 fixtures сохраняются.

Обязательные новые случаи: произвольные знаки/модули D, near/far внутри cell, tiny±D до rawbits1, negative zero parallel, точные corner/edge ties разных axes, соседние unequal events с перекрывающимися double enclosures, bbox grazing/inside/negative, reverse paths, missing до/после boundary root. Для всех6 zero faces — ordinary hit, ray along face, positive/reverse endpoints; near/far строго около face. Проверить stationary face/edge с несколькими закрытыми AABB-кандидатами, outer max и исключение point-only касаний cell.

Для provenance ExactBoundary: в cell[0,1]³ поле F=2x−1, O=(0,1/4,1/4),D=(3,0,0),near=0,far=1. True Entry=0,Exit=1/3, корень u=1/2 и t=1/6: dyadic subdivision root не является raw32 parameter или integer-face event. Fraction fixture требует symbolic composite и enclosing global doubles. Отдельно rounded endpoint дал бы другой root; adapter обязан совпасть с исходным Fraction ray. Подмена division candidate (0,Inf,огромный,несколькоULP неверный), controlled product underflow и budget exhaustion должны дать правильный refusal/enclosure, не false Hit/Miss.

GPU сравнивает exact event order/trace и first brackets; CPU/HLSL parity дополнительна. Small images проверяются полностью Fraction oracle, сохраняются color/depth/status, normal/cell views и timestamps. Затем этот же renderer развивается к agreed1440p/4K FP32+queue; текущий h=1 singlelevel не объявляется screen G1/LOD/G2 готовым. bench_guard, duty, wall/fence/GPU limits неизменны.
