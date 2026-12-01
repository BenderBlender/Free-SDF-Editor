# Астра 6.0 — эквивалентность ограничения размеров кадра

26.11.2026. Независимая source-рецензия текущего `engine/shaders/camera_ray.hlsli::camera_render_frame_valid` и `engine/tests/test_camera_ray.cpp`. GPU и C++ сборка из этой консультации не запускались. Дополнительно выполнен собственный Python uint32 predicate check; прочитаны уже полученные основной сессией actual logs.

## Вердикт

**PASS. Замена `width > UINT_MAX / height` на ограничения обеих сторон через max_pixels сохраняет множество принимаемых inputs целого predicate.** Она не сужает допустимые кадры, не ограничивает raw32 rays и не меняет арифметику событий/геометрии. Требование `max_pixels <= 65535` должно оставаться compile-time invariant.

Новая A/B локализация сильнее прежней гипотезы общего shader size: по сообщению основной сессии 5188B read-ray PSO воспроизводил отказ, Load4 отдельно его не убирал, удаление именно dynamic division убирало. Это основание считать division выражение практическим триггером текущего driver/compiler failure; внутреннюю причину HRESULT без driver diagnostics утверждать нельзя.

Предыдущий proposed certified-origin specialization теперь отложить: данная правка решает более узкую причину и сохраняет полный исходный домен rays. Wavefront/noinline также не требуются, пока actual проверки этого исправления проходят.

## Доказательство эквивалентности

Обозначим M=(camera_render_output_cap/4)/camera_frame_words. Сейчас M=5461. В обоих вариантах остаются width!=0, height!=0, ray_count==width*height, ray_count<=M и все остальные bounds.

**Старый predicate принимает => новый принимает.** Старый division guard обеспечивает отсутствие uint32 overflow произведения. При положительных width и height и точном product=ray_count<=M каждая сторона не больше product, следовательно width<=M и height<=M. Новые проверки проходят; остальные прежние проверки идентичны.

**Новый predicate принимает => старый принимает.** Обе стороны не больше M<=65535. Поэтому product<=65535²=4294836225<2³² и умножение не переполняется. Это означает width<=UINT_MAX/height при height>=1. Старый guard проходит. Equality ray_count и остальные проверки дают тот же результат.

При текущем M=5461 максимальное промежуточное product=29822521. Окончательный ray_count дополнительно ограничен5461. Ограничение сторон не заменяет проверку общего pixel count: последняя остаётся в исходнике.

HLSL может вычислить unsigned multiplication и для отвергаемого размера, независимо от short-circuit lowering. Это безвредно: unsigned wrap сам по себе определён, и хотя бы side-bound отвергнет такой input. Новая версия не зависит от безопасного short-circuit dynamic division при height=0.

Все эти отказы возвращают единый false из frame_valid, поэтому изменение очередности dimension rejection не меняет публичный error reason. `camera_render_read_ray` всё так же обнуляет ray до проверки и не выполняет buffer Load после false. Никакие offsets/raw bytes/provenance не меняются.

## Независимая числовая проверка predicate

`size-check-parity.json`: seed261126, **500690 комбинаций, 0 расхождений**. Смоделированы uint32 wrapping multiply, старый division guard, новые side bounds, equality count и общий count cap. Набор включает декартово произведение границ и 100000 псевдослучайных пар uint32 размеров; для каждой проверены counts0,1,M,M+1,wrapped product. Это вспомогательная Python проверка доказательства, не замена C++/HLSL tests.

| Размеры/count | Ожидается | Причина |
|---|---|---|
| 1×1, count1 | принять при остальных корректных bytes | Минимальный кадр |
| 5461×1 и 1×5461, count5461 | принять при достаточном input buffer | Обе предельные ориентации; output2097024B<=cap2097152B |
| 5462×1 или 1×5462 | отвергнуть | Прежний общий cap тоже запрещал |
| 73×74, count5402 | принять при остальных корректных bytes | Неравный прямоугольник внутри cap |
| 74×74, count5476 | отвергнуть | Стороны проходят, общий cap отвергает |
| 5461×5461 | отвергнуть | Произведение representable, но общий cap превышен |
| width0 или height0 | отвергнуть | Не требуется division |
| UINT_MAX×UINT_MAX, count1 | отвергнуть | Wrap даёт1, но side bounds запрещают |
| UINT_MAX×2 | отвергнуть | Wrap/overflow input |
| допустимые размеры с неверным count/output_words/first_ray | отвергнуть | Остальные проверки сохранены |

Прочитанный test добавляет важный wrapped MAX×MAX mutation. Желательно иметь обе положительные границы5461×1/1×5461 с реально выделенными bytes, zero height, side max+1 и случай product>M при sides<=M; одно только malformed input с недостаточным buffer может пройти negative test по другой причине и не проверить нужный dimension guard.

## Compile-time invariant

Сейчас static_assert M<=65535 находится в `test_camera_ray.cpp`. Он защищает тестовую сборку. Рекомендация: добавить такой же invariant в production shared layout под `#ifdef __cplusplus` после объявления frame_words (или в производственный C++ translation unit, который всегда собирается с renderer). Тогда изменение output cap/frame packet size не сможет незаметно сделать proof неверным при сборке только benchmark/renderer без tests. Assert не должен превращаться в проверку, требующую dynamic division в HLSL.

## Прочитанные actual результаты основной сессии

- `engine/bench/results/s5-camera-frame/frame-dimensions/cpu-Release.txt`:181 test cases,685676 assertions, all passed.
- `.../display-Release.txt`:pipeline_ready4993.547ms,frame_complete5070.718ms,CAMERA_DISPLAY_OK,raw_upload_equal1,render_gpu0.116736ms.
- `.../ortho-Release.txt`:pipeline_ready5021.116ms,frame_complete8081.142ms,2304 rays,1456 jobs,raw_upload_equal1,frame_dispatch_gpu479.782912ms.

Эти логи уже показывают устранение PSO blocker для actual renderer и завершённый readback. Они сами по себе не подменяют отдельную allpixels/Fraction oracle проверку и perspective result; основная сессия выполняет их далее. Наблюдаемый PSO успех получен без certified-origin ограничения и без перехода к multipass.
